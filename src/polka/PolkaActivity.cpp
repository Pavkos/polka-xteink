/**
 * @file PolkaActivity.cpp
 * @brief Definitions for PolkaActivity.
 */

#include "PolkaActivity.h"

#include <GfxRenderer.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <qrcode.h>

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "PolkaEnd.h"
#include "PolkaKeyboardActivity.h"
#include "activity/network/WifiSelectionActivity.h"
#include "activity/page/SubPage.h"
#include "activity/page/components/global/Button.h"
#include "state/SystemSetting.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"

namespace {
constexpr uint32_t kWorkerStack = 16384;
constexpr int kMargin = 24;
constexpr int kQrVersion = 6;  // up to 134 bytes at ECC_LOW: the pairing link is about 60

std::string clockLine(const uint32_t unixTime) {
  const time_t local = static_cast<time_t>(unixTime) + static_cast<time_t>(SETTINGS.getTimeZoneOffsetMinutes()) * 60;
  struct tm parts {};
  gmtime_r(&local, &parts);
  char buf[32];
  strftime(buf, sizeof(buf), "%d.%m в %H:%M", &parts);
  return buf;
}

std::string spacedCode(const std::string& code) {
  return code.size() == 6 ? code.substr(0, 3) + " " + code.substr(3) : code;
}
}  // namespace

// --- Life cycle -----------------------------------------------------------------------

void PolkaActivity::onEnter() {
  ActivityWithSubactivity::onEnter();
  mutex_ = xSemaphoreCreateMutex();
  refreshStatus();
  selected_ = status_.paired ? RowSync : RowPair;
  dirty_ = true;
  if (syncOnEnter_ && status_.paired) start(Job::Sync);
  else if (libraryOnEnter_ && status_.paired) start(Job::Library);
}

void PolkaActivity::onExit() {
  // A request in flight cannot be dropped half-way: ask the worker to stop and wait for it.
  // The worker uses this object: it must be gone before the activity is. Every request has a
  // timeout and a download stops at the next block, so the wait is short.
  cancel_ = true;
  polka::cancelWork();
  while (busy_.load()) delay(50);
  ActivityWithSubactivity::onExit();
  WiFi.disconnect(false);
  delay(100);
  WiFi.mode(WIFI_OFF);
  if (mutex_) {
    vSemaphoreDelete(mutex_);
    mutex_ = nullptr;
  }
}

void PolkaActivity::refreshStatus() {
  const polka::Status status = polka::status();
  xSemaphoreTake(mutex_, portMAX_DELAY);
  status_ = status;
  xSemaphoreGive(mutex_);
}

void PolkaActivity::show(const Screen screen, const std::string& line, const std::string& detail) {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  screen_ = screen;
  line_ = line;
  detail_ = detail;
  xSemaphoreGive(mutex_);
  dirty_ = true;
}

// --- Work -------------------------------------------------------------------------------

void PolkaActivity::start(const Job job) {
  if (busy_.load()) return;
  job_ = job;
  cancel_ = false;
  wifiResult_ = 0;
  if (WiFi.status() == WL_CONNECTED) {
    runJob();
    return;
  }
  WiFi.mode(WIFI_STA);
  enterNewActivity(new WifiSelectionActivity(renderer, mappedInput, [this](const bool connected) {
    // The Wi-Fi screen is still on the stack here: it is closed from loop().
    wifiResult_ = connected ? 1 : 2;
  }));
}

void PolkaActivity::runJob() {
  busy_ = true;
  const char* label = "Соединяюсь с сайтом…";
  if (job_ == Job::Pair) label = "Прошу код у сайта…";
  if (job_ == Job::Unlink) label = "Отключаю…";
  if (job_ == Job::Library || job_ == Job::LibraryMore) label = "Загружаю список книг…";
  if (job_ == Job::LibraryGet) label = "Скачиваю…";
  show(Screen::Working, label);
  if (xTaskCreateWithCaps(&PolkaActivity::workerTrampoline, "PolkaTask", kWorkerStack, this, 1, nullptr,
                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
    busy_ = false;
    show(Screen::Message, "Не хватило памяти. Попробуйте ещё раз.");
  }
}

void PolkaActivity::workerTrampoline(void* param) {
  auto* self = static_cast<PolkaActivity*>(param);
  self->work();
  self->busy_ = false;
  vTaskDeleteWithCaps(nullptr);
}

void PolkaActivity::work() {
  const Job job = job_;
  if (job == Job::Unlink) {
    polka::unlink(true);
    refreshStatus();
    show(Screen::Message, "Читалка отключена от билета.", "Книги и ваша статистика на сайте остались.");
    return;
  }

  if (job == Job::Library || job == Job::LibraryMore) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const std::string after = job == Job::LibraryMore ? libraryNext_ : "";
    xSemaphoreGive(mutex_);
    polka::LibraryPage page;
    std::string error;
    if (polka::libraryPage(after, page, error) != polka::Result::Ok) {
      xSemaphoreTake(mutex_, portMAX_DELAY);
      afterMessage_ = job == Job::LibraryMore ? Screen::Library : Screen::Home;
      xSemaphoreGive(mutex_);
      show(Screen::Message, "Не получилось.", error);
      return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (job == Job::Library) library_.clear();
    library_.insert(library_.end(), page.books.begin(), page.books.end());
    libraryNext_ = page.next;
    xSemaphoreGive(mutex_);
    show(Screen::Library, "");
    return;
  }

  if (job == Job::LibraryGet) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool valid = libraryPick_ >= 0 && libraryPick_ < static_cast<int>(library_.size());
    const polka::LibraryBook book = valid ? library_[static_cast<size_t>(libraryPick_)] : polka::LibraryBook{};
    afterMessage_ = Screen::Library;
    xSemaphoreGive(mutex_);
    show(Screen::Working, "Скачиваю…", book.title);
    std::string path;
    std::string error;
    if (!valid || polka::libraryFetch(book, path, error) != polka::Result::Ok) {
      show(Screen::Message, "Не получилось.", valid ? error : "");
      return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    for (size_t i = 0; i < library_.size(); ++i) {
      if (library_[i].id == book.id) {
        library_.erase(library_.begin() + static_cast<long>(i));
        break;
      }
    }
    xSemaphoreGive(mutex_);
    show(Screen::Message, "Книга на читалке.", path);
    return;
  }

  if (job == Job::Pair) {
    polka::PairTicket ticket;
    std::string error;
    if (polka::pairStart(ticket, error) != polka::Result::Ok) {
      show(Screen::Message, "Не получилось.", error);
      return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    ticket_ = ticket;
    xSemaphoreGive(mutex_);
    show(Screen::Pairing, "");
    polka::Result result = polka::Result::Pending;
    while (!cancel_.load() && result == polka::Result::Pending) {
      for (int i = 0; i < 30 && !cancel_.load(); ++i) vTaskDelay(pdMS_TO_TICKS(100));
      if (cancel_.load()) break;
      if (static_cast<uint32_t>(time(nullptr)) > ticket.expires) {
        result = polka::Result::Expired;
        break;
      }
      result = polka::pairPoll(ticket, error);
    }
    if (cancel_.load()) {
      show(Screen::Home, "");
      return;
    }
    if (result != polka::Result::Ok) {
      show(Screen::Message, result == polka::Result::Expired ? "Код устарел." : "Не получилось.",
           result == polka::Result::Expired ? "Нажмите «Подключить» ещё раз." : error);
      return;
    }
    show(Screen::Working, "Подключено. Первая синхронизация…");
  }

  polka::SyncReport report;
  const polka::Result result = polka::sync([this](const char* text) { show(Screen::Working, text); }, report);
  refreshStatus();
  if (result == polka::Result::Ok) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const std::string summary = status_.lastResult;
    xSemaphoreGive(mutex_);
    show(Screen::Message, job == Job::Pair ? "Читалка подключена к билету." : "Готово.", summary);
  } else {
    show(Screen::Message, "Не получилось.", report.error);
  }
}

// --- Input ------------------------------------------------------------------------------

bool PolkaActivity::rowVisible(const int row) const {
  if (row == RowPair) return !status_.paired;
  return status_.paired;
}

void PolkaActivity::activate(const int row) {
  if (!rowVisible(row)) return;
  if (row != RowUnlink) confirmUnlink_ = false;
  switch (row) {
    case RowPair:
      start(Job::Pair);
      break;
    case RowSync:
      start(Job::Sync);
      break;
    case RowLibrary:
      libraryTop_ = 0;
      librarySelected_ = 0;
      start(Job::Library);
      break;
    case RowBooks:
      openBooks();
      break;
    case RowAuto:
      polka::setAutoSync(!status_.autoSync);
      refreshStatus();
      break;
    case RowQuote:
      polka::setSleepQuote(!status_.sleepQuote);
      refreshStatus();
      break;
    case RowUnlink:
      if (!confirmUnlink_) {
        confirmUnlink_ = true;  // the second tap does it
      } else {
        confirmUnlink_ = false;
        start(Job::Unlink);
      }
      break;
    default:
      break;
  }
  dirty_ = true;
}

void PolkaActivity::loop() {
  if (subActivity) {
    subActivity->loop();
    // The Wi-Fi screen reported back: close it, then go on (or say it failed).
    const int wifi = wifiResult_.exchange(0);
    if (wifi != 0) {
      exitActivity();
      if (wifi == 1 && WiFi.status() == WL_CONNECTED) {
        runJob();
      } else {
        job_ = Job::None;
        afterMessage_ = Screen::Home;
        show(Screen::Message, "Нет Wi-Fi.", "Подключитесь к сети и попробуйте ещё раз.");
      }
    }
    return;
  }

  xSemaphoreTake(mutex_, portMAX_DELAY);
  const Screen screen = screen_;
  xSemaphoreGive(mutex_);

  if (screen == Screen::Pairing) {
    // any way out cancels the pairing; the worker returns to the home screen
    bool out = SubPage::closeInput(renderer, mappedInput, [] {});
    float nx = 0.0f;
    float ny = 0.0f;
    if (!out && mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      out = ny * renderer.getScreenHeight() >= renderer.getScreenHeight() - 110;
    }
    if (out || mappedInput.wasPressed(MappedInputManager::Button::Confirm)) cancel_ = true;
  } else if (screen == Screen::Message) {
    float nx = 0.0f;
    float ny = 0.0f;
    const bool tapped = mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny);
    if (tapped || mappedInput.wasPressed(MappedInputManager::Button::Back) ||
        mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      if (syncOnEnter_ || (libraryOnEnter_ && job_==Job::Library)) { onClose_(); return; }
      job_ = Job::None;
      xSemaphoreTake(mutex_, portMAX_DELAY);
      const Screen next = afterMessage_;
      afterMessage_ = Screen::Home;
      const int books = static_cast<int>(library_.size());
      xSemaphoreGive(mutex_);
      if (next == Screen::Library) {
        if (libraryTop_ >= books) libraryTop_ = std::max(0, ((books - 1) / kLibraryRows) * kLibraryRows);
        librarySelected_ = std::min(std::max(librarySelected_, libraryTop_), std::max(0, books - 1));
        show(Screen::Library, "");
      } else {
        refreshStatus();
        selected_ = status_.paired ? RowSync : RowPair;
        show(Screen::Home, "");
      }
    }
  } else if (screen == Screen::Library && !busy_.load()) {
    loopLibrary();
  } else if (screen == Screen::Books) {
    loopBooks();
  } else if (screen == Screen::Rate) {
    loopRate();
  } else if (screen == Screen::Home && !busy_.load()) {
    if (SubPage::closeInput(renderer, mappedInput, onClose_)) return;
    float nx = 0.0f;
    float ny = 0.0f;
    if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
      const int y = static_cast<int>(ny * renderer.getScreenHeight());
      for (int row = 0; row < RowCount; ++row) {
        if (rowVisible(row) && rowHeight_ > 0 && y >= rowY_[row] && y < rowY_[row] + rowHeight_) {
          selected_ = row;
          activate(row);
          break;
        }
      }
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Up) ||
               mappedInput.wasPressed(MappedInputManager::Button::Down)) {
      const int step = mappedInput.wasPressed(MappedInputManager::Button::Up) ? RowCount - 1 : 1;
      for (int i = 0; i < RowCount; ++i) {
        selected_ = (selected_ + step) % RowCount;
        if (rowVisible(selected_)) break;
      }
      confirmUnlink_ = false;
      dirty_ = true;
    } else if (mappedInput.wasPressed(MappedInputManager::Button::Confirm)) {
      activate(selected_);
    }
  }

  if (dirty_.exchange(false)) render();
}

// --- Drawing ----------------------------------------------------------------------------

void PolkaActivity::render() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const Screen screen = screen_;
  xSemaphoreGive(mutex_);
  renderer.clearScreen();
  switch (screen) {
    case Screen::Home:
      renderHome();
      break;
    case Screen::Pairing:
      renderPairing();
      break;
    case Screen::Working:
      renderMessage(true);
      break;
    case Screen::Message:
      renderMessage(false);
      break;
    case Screen::Library:
      renderLibrary();
      break;
    case Screen::Books:
      renderBooks();
      break;
    case Screen::Rate:
      renderRate();
      break;
  }
  renderer.displayBuffer();
}

void PolkaActivity::renderHome() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const polka::Status status = status_;
  xSemaphoreGive(mutex_);

  const int width = renderer.getScreenWidth();
  const int textWidth = width - 2 * kMargin;
  const int titleFont = systemFontIdForPointSize(14);
  const int bodyFont = systemFontId();
  const int smallFont = systemFontIdForPointSize(8);
  const int bodyLine = renderer.text.getLineHeight(bodyFont) + 6;
  const int smallLine = renderer.text.getLineHeight(smallFont) + 5;
  int y = SubPage::header(renderer, "Читательский билет");

  if (!status.paired) {
    polka::wrapText(renderer, bodyFont,
                    "Подключите читалку к читательскому билету: место в книге, время чтения и цитаты станут общими "
                    "с Kindle и iPhone, а книги с сайта будут приходить сюда.",
                    textWidth, 6, [&](const std::string& line) {
                      renderer.text.renderUntranslated(bodyFont, kMargin, y, line.c_str());
                      y += bodyLine;
                    });
    y += 16;
  } else {
    char buf[64];
    snprintf(buf, sizeof(buf), "Билет %d", status.card);
    renderer.text.renderUntranslated(titleFont, kMargin, y, buf, true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(titleFont) + 8;

    std::string when = status.lastSync ? "Последний обмен: " + clockLine(status.lastSync) : "Обмена ещё не было";
    renderer.text.renderUntranslated(smallFont, kMargin, y, when.c_str());
    y += smallLine;
    if (!status.lastResult.empty()) {
      const std::string result = renderer.text.truncate(smallFont, status.lastResult.c_str(), textWidth);
      renderer.text.renderUntranslated(smallFont, kMargin, y, result.c_str());
      y += smallLine;
    }
    if (status.pendingSessions > 0) {
      snprintf(buf, sizeof(buf), "Ждёт отправки: %d", status.pendingSessions);
      renderer.text.renderUntranslated(smallFont, kMargin, y, buf);
      y += smallLine;
    }
    y += 10;


  }

  const std::string labels[RowCount] = {
      "Подключить",
      "Синхронизировать",
      "Библиотека билета",
      "Оценить книгу",
      std::string("Обмен перед сном: ") + (status.autoSync ? "да" : "нет"),
      std::string("Цитата на экране сна: ") + (status.sleepQuote ? "да" : "нет"),
      confirmUnlink_ ? "Точно отключить? Нажмите ещё раз" : "Отключить читалку",
  };
  rowHeight_ = status.paired ? 56 : Button::height;  // with a card there are six rows
  for (int row = 0; row < RowCount; ++row) {
    rowY_[row] = -1000;
    if (!rowVisible(row)) continue;
    rowY_[row] = y;
    const bool primary = row == RowPair || row == RowSync;
    Button::render(renderer, ButtonBounds{kMargin, y, textWidth, rowHeight_}, labels[row].c_str(),
                   primary || row == selected_, bodyFont);
    y += rowHeight_ + 8;
  }
  mappedInput.mapLabels("\xC2\xAB Back", "Open", "Up", "Down");
}

void PolkaActivity::renderPairing() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const polka::PairTicket ticket = ticket_;
  xSemaphoreGive(mutex_);

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int bodyFont = systemFontId();
  const int codeFont = systemFontIdForPointSize(18);
  const int smallFont = systemFontIdForPointSize(8);
  const int bodyLine = renderer.text.getLineHeight(bodyFont) + 6;
  int y = SubPage::header(renderer, "Подключение");

  polka::wrapText(renderer, bodyFont, "Наведите камеру телефона на код или откройте сайт Полки и введите число.",
                  width - 2 * kMargin, 4, [&](const std::string& line) {
                    renderer.text.renderUntranslated(bodyFont, kMargin, y, line.c_str());
                    y += bodyLine;
                  });
  y += 14;
  if (!ticket.url.empty() && ticket.url.size() <= 130) {
    const int modules = 4 * kQrVersion + 17;
    const int pixel = std::max(3, std::min(7, (width - 2 * kMargin) / (modules + 2)));
    drawQr((width - modules * pixel) / 2, y, pixel, ticket.url);
    y += modules * pixel + 24;
  }
  const std::string code = spacedCode(ticket.code);
  const int codeWidth = renderer.text.getUntranslatedWidth(codeFont, code.c_str(), EpdFontFamily::BOLD);
  renderer.text.renderUntranslated(codeFont, (width - codeWidth) / 2, y, code.c_str(), true, EpdFontFamily::BOLD);
  y += renderer.text.getLineHeight(codeFont) + 12;
  const char* hint = "Сайт покажет это же число: сверьте его.";
  const int hintWidth = renderer.text.getUntranslatedWidth(smallFont, hint);
  renderer.text.renderUntranslated(smallFont, (width - hintWidth) / 2, y, hint);

  Button::render(renderer, ButtonBounds{kMargin, height - 100, width - 2 * kMargin, Button::height}, "Отмена", false,
                 bodyFont);
  mappedInput.mapLabels("\xC2\xAB Back", "", "", "");
}

void PolkaActivity::renderMessage(const bool working) {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const std::string line = line_;
  const std::string detail = detail_;
  xSemaphoreGive(mutex_);

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int bodyFont = systemFontId();
  const int smallFont = systemFontIdForPointSize(8);
  SubPage::header(renderer, "Читательский билет");
  int y = height / 2 - 60;
  polka::wrapText(renderer, bodyFont, line, width - 2 * kMargin, 4, [&](const std::string& text) {
    const int w = renderer.text.getUntranslatedWidth(bodyFont, text.c_str(), EpdFontFamily::BOLD);
    renderer.text.renderUntranslated(bodyFont, (width - w) / 2, y, text.c_str(), true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(bodyFont) + 6;
  });
  y += 10;
  polka::wrapText(renderer, smallFont, detail, width - 2 * kMargin, 5, [&](const std::string& text) {
    const int w = renderer.text.getUntranslatedWidth(smallFont, text.c_str());
    renderer.text.renderUntranslated(smallFont, (width - w) / 2, y, text.c_str());
    y += renderer.text.getLineHeight(smallFont) + 5;
  });
  if (!working) {
    Button::render(renderer, ButtonBounds{kMargin, height - 100, width - 2 * kMargin, Button::height}, "Хорошо", true,
                   bodyFont);
    mappedInput.mapLabels("", "OK", "", "");
  }
}

// --- The card's library ------------------------------------------------------------------

void PolkaActivity::libraryDownload(const int index) {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const bool valid = index >= 0 && index < static_cast<int>(library_.size());
  xSemaphoreGive(mutex_);
  if (!valid) return;
  libraryPick_ = index;
  librarySelected_ = index;
  start(Job::LibraryGet);
}

void PolkaActivity::libraryNextScreen() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const int books = static_cast<int>(library_.size());
  const bool more = !libraryNext_.empty();
  xSemaphoreGive(mutex_);
  if (libraryTop_ + kLibraryRows < books) {
    libraryTop_ += kLibraryRows;
    librarySelected_ = libraryTop_;
    dirty_ = true;
  } else if (more) {
    libraryAdvance_ = books > 0;
    start(Job::LibraryMore);
  }
}

void PolkaActivity::loopLibrary() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const int books = static_cast<int>(library_.size());
  const bool more = !libraryNext_.empty();
  xSemaphoreGive(mutex_);
  if (libraryAdvance_) {  // the next page of the list has just come
    libraryAdvance_ = false;
    if (libraryTop_ + kLibraryRows < books) {
      libraryTop_ += kLibraryRows;
      librarySelected_ = libraryTop_;
      dirty_ = true;
    }
  }

  bool leave = SubPage::closeInput(renderer, mappedInput, [] {});
  float nx = 0.0f;
  float ny = 0.0f;
  if (!leave && mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * static_cast<float>(renderer.getScreenWidth()));
    const int y = static_cast<int>(ny * static_cast<float>(renderer.getScreenHeight()));
    if (y >= libraryBarY_) {
      if (x < renderer.getScreenWidth() / 2) {
        if (libraryTop_ > 0) {
          libraryTop_ = std::max(0, libraryTop_ - kLibraryRows);
          librarySelected_ = libraryTop_;
          dirty_ = true;
        } else {
          leave = true;  // «К Полке»
        }
      } else {
        libraryNextScreen();
      }
    } else if (libraryRowHeight_ > 0 && y >= libraryListY_) {
      const int index = libraryTop_ + (y - libraryListY_) / libraryRowHeight_;
      if (index < std::min(books, libraryTop_ + kLibraryRows)) libraryDownload(index);
    }
  } else if (!leave) {
    using Button = MappedInputManager::Button;
    if (mappedInput.wasPressed(Button::Down) && librarySelected_ + 1 < books) {
      ++librarySelected_;
      if (librarySelected_ >= libraryTop_ + kLibraryRows) libraryTop_ += kLibraryRows;
      dirty_ = true;
    } else if (mappedInput.wasPressed(Button::Down) && more) {
      libraryNextScreen();
    } else if (mappedInput.wasPressed(Button::Up) && librarySelected_ > 0) {
      --librarySelected_;
      if (librarySelected_ < libraryTop_) libraryTop_ = std::max(0, libraryTop_ - kLibraryRows);
      dirty_ = true;
    } else if (mappedInput.wasPressed(Button::Confirm)) {
      libraryDownload(librarySelected_);
    }
  }
  if (leave) {
    if (libraryOnEnter_) { onClose_(); return; }
    refreshStatus();
    selected_ = RowLibrary;
    show(Screen::Home, "");
  }
}

void PolkaActivity::renderLibrary() {
  xSemaphoreTake(mutex_, portMAX_DELAY);
  const std::vector<polka::LibraryBook> books = library_;
  const bool more = !libraryNext_.empty();
  xSemaphoreGive(mutex_);

  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int textWidth = width - 2 * kMargin;
  const int titleFont = systemFontId();
  const int smallFont = systemFontIdForPointSize(8);
  const int count = static_cast<int>(books.size());
  int y = SubPage::header(renderer, "Библиотека билета");
  libraryBarY_ = height - Button::height - 12;
  libraryListY_ = y;
  libraryRowHeight_ = std::max(60, (libraryBarY_ - 8 - y) / kLibraryRows);

  if (count == 0) {
    int textY = y + 60;
    const char* text = more ? "На этой странице книг больше нет." : "Все книги с сайта уже на читалке.";
    renderer.text.renderUntranslated(titleFont, (width - renderer.text.getUntranslatedWidth(titleFont, text)) / 2, textY,
                                     text);
    textY += renderer.text.getLineHeight(titleFont) + 14;
    polka::wrapText(renderer, smallFont, "Загрузите книгу на сайте Полки — она появится в этом списке.", textWidth, 3,
                    [&](const std::string& line) {
                      renderer.text.renderUntranslated(
                          smallFont, (width - renderer.text.getUntranslatedWidth(smallFont, line.c_str())) / 2, textY,
                          line.c_str());
                      textY += renderer.text.getLineHeight(smallFont) + 5;
                    });
  }

  const int last = std::min(count, libraryTop_ + kLibraryRows);
  for (int i = libraryTop_; i < last; ++i) {
    const polka::LibraryBook& book = books[static_cast<size_t>(i)];
    const int top = y + (i - libraryTop_) * libraryRowHeight_;
    if (i == librarySelected_) renderer.rectangle.fill(kMargin - 12, top + 8, 4, libraryRowHeight_ - 18, true);
    const std::string title = renderer.text.truncate(titleFont, book.title.c_str(), textWidth, EpdFontFamily::BOLD);
    renderer.text.renderUntranslated(titleFont, kMargin, top + 8, title.c_str(), true, EpdFontFamily::BOLD);
    char size[24];
    if (book.size >= 1024 * 1024) {
      snprintf(size, sizeof(size), "%u,%u МБ", static_cast<unsigned>(book.size / (1024 * 1024)),
               static_cast<unsigned>((book.size % (1024 * 1024)) * 10 / (1024 * 1024)));
    } else {
      snprintf(size, sizeof(size), "%u КБ", static_cast<unsigned>((book.size + 1023) / 1024));
    }
    std::string second = book.authors;
    if (!book.shelf.empty()) second += (second.empty() ? "" : " Â· ") + book.shelf;
    second += (second.empty() ? "" : " Â· ") + std::string(size);
    second = renderer.text.truncate(smallFont, second.c_str(), textWidth);
    renderer.text.renderUntranslated(smallFont, kMargin, top + 10 + renderer.text.getLineHeight(titleFont),
                                     second.c_str());
    renderer.line.render(kMargin, top + libraryRowHeight_ - 1, width - kMargin, top + libraryRowHeight_ - 1, true);
  }

  // the bar: back, where we are, forward
  const int half = (textWidth - 12) / 2;
  Button::render(renderer, ButtonBounds{kMargin, libraryBarY_, half, Button::height},
                 libraryTop_ > 0 ? "Назад" : "К Полке", false, titleFont);
  if (last < count || more) {
    Button::render(renderer, ButtonBounds{kMargin + half + 12, libraryBarY_, half, Button::height}, "Дальше", false,
                   titleFont);
  } else if (count > 0) {
    char where[32];
    snprintf(where, sizeof(where), "%dâ%d из %d", libraryTop_ + 1, last, count);
    renderer.text.renderUntranslated(
        smallFont, kMargin + half + 12 + (half - renderer.text.getUntranslatedWidth(smallFont, where)) / 2,
        libraryBarY_ + (Button::height - renderer.text.getLineHeight(smallFont)) / 2, where);
  }
  mappedInput.mapLabels("\xC2\xAB Back", "Open", "Up", "Down");
}

// --- «Оценить книгу»: a rating and a line for any book read here --------------------------

void PolkaActivity::openBooks() {
  books_ = polka::readBooks(70);
  booksTop_ = 0;
  booksSelected_ = 0;
  show(Screen::Books, "");
}

void PolkaActivity::loopBooks() {
  const int count = static_cast<int>(books_.size());
  bool leave = SubPage::closeInput(renderer, mappedInput, [] {});
  float nx = 0.0f;
  float ny = 0.0f;
  int open = -1;
  if (!leave && mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * static_cast<float>(renderer.getScreenWidth()));
    const int y = static_cast<int>(ny * static_cast<float>(renderer.getScreenHeight()));
    if (y >= libraryBarY_) {
      if (x < renderer.getScreenWidth() / 2) {
        if (booksTop_ > 0) {
          booksTop_ = std::max(0, booksTop_ - kLibraryRows);
          booksSelected_ = booksTop_;
          dirty_ = true;
        } else {
          leave = true;
        }
      } else if (booksTop_ + kLibraryRows < count) {
        booksTop_ += kLibraryRows;
        booksSelected_ = booksTop_;
        dirty_ = true;
      }
    } else if (libraryRowHeight_ > 0 && y >= libraryListY_) {
      const int index = booksTop_ + (y - libraryListY_) / libraryRowHeight_;
      if (index < std::min(count, booksTop_ + kLibraryRows)) open = index;
    }
  } else if (!leave) {
    using Button = MappedInputManager::Button;
    if (mappedInput.wasPressed(Button::Down) && booksSelected_ + 1 < count) {
      ++booksSelected_;
      if (booksSelected_ >= booksTop_ + kLibraryRows) booksTop_ += kLibraryRows;
      dirty_ = true;
    } else if (mappedInput.wasPressed(Button::Up) && booksSelected_ > 0) {
      --booksSelected_;
      if (booksSelected_ < booksTop_) booksTop_ = std::max(0, booksTop_ - kLibraryRows);
      dirty_ = true;
    } else if (mappedInput.wasPressed(Button::Confirm) && count > 0) {
      open = booksSelected_;
    }
  }
  if (open >= 0) {
    rateIndex_ = open;
    booksSelected_ = open;
    show(Screen::Rate, "");
  } else if (leave) {
    refreshStatus();
    selected_ = RowBooks;
    show(Screen::Home, "");
  }
}

void PolkaActivity::renderBooks() {
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int textWidth = width - 2 * kMargin;
  const int titleFont = systemFontId();
  const int smallFont = systemFontIdForPointSize(8);
  const int count = static_cast<int>(books_.size());
  const int y = SubPage::header(renderer, "Оценить книгу");
  libraryBarY_ = height - Button::height - 12;
  libraryListY_ = y;
  libraryRowHeight_ = std::max(60, (libraryBarY_ - 8 - y) / kLibraryRows);

  if (count == 0) {
    int textY = y + 60;
    polka::wrapText(renderer, titleFont, "Здесь появятся книги, которые вы читали на этой читалке с билетом.",
                    textWidth, 4, [&](const std::string& line) {
                      renderer.text.renderUntranslated(
                          titleFont, (width - renderer.text.getUntranslatedWidth(titleFont, line.c_str())) / 2, textY,
                          line.c_str());
                      textY += renderer.text.getLineHeight(titleFont) + 6;
                    });
  }

  constexpr int kSmallStar = 14;
  constexpr int kSmallGap = 3;
  const int starsWidth = 5 * kSmallStar + 4 * kSmallGap;
  const int last = std::min(count, booksTop_ + kLibraryRows);
  for (int i = booksTop_; i < last; ++i) {
    const polka::ReadBook& book = books_[static_cast<size_t>(i)];
    const int top = y + (i - booksTop_) * libraryRowHeight_;
    if (i == booksSelected_) renderer.rectangle.fill(kMargin - 12, top + 8, 4, libraryRowHeight_ - 18, true);
    const std::string title = renderer.text.truncate(titleFont, book.title.c_str(), textWidth, EpdFontFamily::BOLD);
    renderer.text.renderUntranslated(titleFont, kMargin, top + 8, title.c_str(), true, EpdFontFamily::BOLD);
    const int secondY = top + 10 + renderer.text.getLineHeight(titleFont);
    std::string second = book.author;
    second += (second.empty() ? "" : " \xC2\xB7 ") + std::to_string(book.percent) + "%";
    second = renderer.text.truncate(smallFont, second.c_str(), textWidth - starsWidth - 16);
    renderer.text.renderUntranslated(smallFont, kMargin, secondY, second.c_str());
    if (book.rating > 0) {
      polka_end::drawStars(renderer, width - kMargin - starsWidth, secondY, kSmallStar, kSmallGap, book.rating);
    } else {
      const char* none = "без оценки";
      renderer.text.renderUntranslated(smallFont, width - kMargin - renderer.text.getUntranslatedWidth(smallFont, none),
                                       secondY, none);
    }
    renderer.line.render(kMargin, top + libraryRowHeight_ - 1, width - kMargin, top + libraryRowHeight_ - 1, true);
  }

  const int half = (textWidth - 12) / 2;
  Button::render(renderer, ButtonBounds{kMargin, libraryBarY_, half, Button::height}, booksTop_ > 0 ? "Назад" : "К Полке",
                 false, titleFont);
  if (last < count) {
    Button::render(renderer, ButtonBounds{kMargin + half + 12, libraryBarY_, half, Button::height}, "Дальше", false,
                   titleFont);
  }
  mappedInput.mapLabels("\xC2\xAB Back", "Open", "Up", "Down");
}

void PolkaActivity::rate(const int rating) {
  if (rateIndex_ < 0 || rateIndex_ >= static_cast<int>(books_.size())) return;
  polka::ReadBook& book = books_[static_cast<size_t>(rateIndex_)];
  book.rating = std::max(0, std::min(5, rating));
  polka::setRating(book.path, book.title, book.author, book.rating);
  dirty_ = true;
}

void PolkaActivity::editLine() {
  if (rateIndex_ < 0 || rateIndex_ >= static_cast<int>(books_.size())) return;
  const int index = rateIndex_;
  enterNewActivity(new PolkaKeyboardActivity(
      renderer, mappedInput, "Строчка себе", books_[static_cast<size_t>(index)].line, 280,
      [this, index](const std::string& text) {
        polka::ReadBook& book = books_[static_cast<size_t>(index)];
        book.line = text;
        polka::setLine(book.path, book.title, book.author, text);
        exitActivity();
        dirty_ = true;
      },
      [this]() {
        exitActivity();
        dirty_ = true;
      }));
}

void PolkaActivity::loopRate() {
  constexpr int kStar = 56;
  constexpr int kGap = 18;
  const bool valid = rateIndex_ >= 0 && rateIndex_ < static_cast<int>(books_.size());
  bool leave = !valid || SubPage::closeInput(renderer, mappedInput, [] {});
  float nx = 0.0f;
  float ny = 0.0f;
  if (!leave && mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int width = renderer.getScreenWidth();
    const int x = static_cast<int>(nx * static_cast<float>(width));
    const int y = static_cast<int>(ny * static_cast<float>(renderer.getScreenHeight()));
    const int left = (width - (5 * kStar + 4 * kGap)) / 2 - kGap / 2;
    if (y >= rateStarsY_ - 12 && y < rateStarsY_ + kStar + 12 && x >= left && x < left + 5 * (kStar + kGap)) {
      const int rating = (x - left) / (kStar + kGap) + 1;
      rate(books_[static_cast<size_t>(rateIndex_)].rating == rating ? 0 : rating);  // the same star takes it away
    } else if (y >= rateLineY_ && y < rateLineY_ + Button::height) {
      editLine();
      return;
    } else if (y >= renderer.getScreenHeight() - 100) {
      leave = true;  // «Готово»
    }
  } else if (!leave) {
    using Button = MappedInputManager::Button;
    const int rating = books_[static_cast<size_t>(rateIndex_)].rating;
    if (mappedInput.wasPressed(Button::Right) && rating < 5) {
      rate(rating + 1);
    } else if (mappedInput.wasPressed(Button::Left) && rating > 0) {
      rate(rating - 1);
    } else if (mappedInput.wasPressed(Button::Confirm)) {
      leave = true;
    }
  }
  if (leave) {
    rateIndex_ = -1;
    show(Screen::Books, "");
  }
}

void PolkaActivity::renderRate() {
  if (rateIndex_ < 0 || rateIndex_ >= static_cast<int>(books_.size())) return;
  const polka::ReadBook& book = books_[static_cast<size_t>(rateIndex_)];
  constexpr int kStar = 56;
  constexpr int kGap = 18;
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int textWidth = width - 2 * kMargin;
  const int titleFont = systemFontIdForPointSize(14);
  const int bodyFont = systemFontId();
  const int smallFont = systemFontIdForPointSize(8);
  int y = SubPage::header(renderer, "Оценка") + 8;

  polka::wrapText(renderer, titleFont, book.title, textWidth, 2, [&](const std::string& line) {
    renderer.text.renderUntranslated(titleFont, kMargin, y, line.c_str(), true, EpdFontFamily::BOLD);
    y += renderer.text.getLineHeight(titleFont) + 4;
  });
  if (!book.author.empty()) {
    const std::string author = renderer.text.truncate(bodyFont, book.author.c_str(), textWidth);
    renderer.text.renderUntranslated(bodyFont, kMargin, y + 4, author.c_str());
    y += renderer.text.getLineHeight(bodyFont) + 8;
  }
  y += 36;

  rateStarsY_ = y;
  polka_end::drawStars(renderer, (width - (5 * kStar + 4 * kGap)) / 2, y, kStar, kGap, book.rating);
  y += kStar + 16;
  const char* hint = book.rating > 0 ? "Нажмите на ту же звезду, чтобы снять оценку" : "Нажмите на звезду";
  renderer.text.renderUntranslated(smallFont, (width - renderer.text.getUntranslatedWidth(smallFont, hint)) / 2, y, hint);
  y += renderer.text.getLineHeight(smallFont) + 34;

  rateLineY_ = y;
  if (book.line.empty()) {
    Button::render(renderer, ButtonBounds{kMargin, y, textWidth, Button::height}, "Строчка себе на потом", false,
                   bodyFont);
    y += Button::height + 14;
  } else {
    // the line itself, in a frame that grows with it; a tap anywhere on its first rows edits it
    int lines = 0;
    polka::wrapText(renderer, bodyFont, book.line, textWidth - 28, 6, [&lines](const std::string&) { ++lines; });
    const int lineHeight = renderer.text.getLineHeight(bodyFont) + 6;
    const int boxHeight = std::max<int>(Button::height, lines * lineHeight + 22);
    renderer.rectangle.render(kMargin, y, textWidth, boxHeight, true, true);
    int textY = y + 12;
    polka::wrapText(renderer, bodyFont, book.line, textWidth - 28, 6, [&](const std::string& line) {
      renderer.text.renderUntranslated(bodyFont, kMargin + 14, textY, line.c_str());
      textY += lineHeight;
    });
    y += boxHeight + 14;
  }
  polka::wrapText(renderer, smallFont, "Оценка и строчка попадут на сайт при следующем обновлении.", textWidth, 2,
                  [&](const std::string& line) {
                    renderer.text.renderUntranslated(
                        smallFont, (width - renderer.text.getUntranslatedWidth(smallFont, line.c_str())) / 2, y,
                        line.c_str());
                    y += renderer.text.getLineHeight(smallFont) + 5;
                  });

  Button::render(renderer, ButtonBounds{kMargin, height - 100, textWidth, Button::height}, "Готово", true, bodyFont);
  mappedInput.mapLabels("\xC2\xAB Back", "OK", "-", "+");
}

void PolkaActivity::drawQr(const int x, const int y, const int pixel, const std::string& data) const {
  QRCode qrcode;
  uint8_t bytes[qrcode_getBufferSize(kQrVersion)];
  if (qrcode_initText(&qrcode, bytes, kQrVersion, ECC_LOW, data.c_str()) != 0) return;
  for (uint8_t cy = 0; cy < qrcode.size; ++cy) {
    for (uint8_t cx = 0; cx < qrcode.size; ++cx) {
      if (qrcode_getModule(&qrcode, cx, cy)) renderer.rectangle.fill(x + pixel * cx, y + pixel * cy, pixel, pixel, true);
    }
  }
}
