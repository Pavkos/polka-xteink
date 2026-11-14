/**
 * @file PolkaKeyboardActivity.cpp
 * @brief Definitions for PolkaKeyboardActivity.
 */

#include "PolkaKeyboardActivity.h"

#include <GfxRenderer.h>

#include <cstdio>

#include "Polka.h"
#include "activity/page/SubPage.h"
#include "system/Fonts.h"
#include "system/MappedInputManager.h"

namespace {
constexpr int kMargin = 24;
constexpr int kKeyHeight = 58;
constexpr int kKeyGap = 4;
constexpr int kColumns = 12;  // the longest row; every letter key has this width

// One string per row; a key is one UTF-8 character.
const char* const kLetters[3] = {"йцукенгшщзхъ", "фывапролджэ", "ячсмитьбюё"};
const char* const kCapitals[3] = {"ЙЦУКЕНГШЩЗХЪ", "ФЫВАПРОЛДЖЭ", "ЯЧСМИТЬБЮЁ"};
const char* const kSymbols[3] = {"1234567890", ".,!?:;-\xE2\x80\x94()", "\xC2\xAB\xC2\xBB\"'\xE2\x80\xA6/+="};

/** Splits UTF-8 text into characters. */
std::vector<std::string> characters(const char* text) {
  std::vector<std::string> out;
  for (const char* p = text; *p;) {
    const auto lead = static_cast<unsigned char>(*p);
    const int bytes = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
    out.emplace_back(p, static_cast<size_t>(bytes));
    p += bytes;
  }
  return out;
}
}  // namespace

void PolkaKeyboardActivity::onEnter() {
  Activity::onEnter();
  layout();
  dirty_ = true;
}

size_t PolkaKeyboardActivity::length() const {
  size_t n = 0;
  for (const char c : text_) {
    if ((static_cast<unsigned char>(c) & 0xC0) != 0x80) ++n;
  }
  return n;
}

void PolkaKeyboardActivity::layout() {
  keys_.clear();
  const int width = renderer.getScreenWidth();
  const int height = renderer.getScreenHeight();
  const int keyWidth = width / kColumns;
  // five rows from the bottom: three of characters, one of controls, one of «Отмена»/«Готово»
  const int top = height - 5 * (kKeyHeight + kKeyGap) - 8;
  const char* const* rows = symbols_ ? kSymbols : capitals_ ? kCapitals : kLetters;
  for (int row = 0; row < 3; ++row) {
    const std::vector<std::string> chars = characters(rows[row]);
    const int left = (width - static_cast<int>(chars.size()) * keyWidth) / 2;
    for (size_t i = 0; i < chars.size(); ++i) {
      keys_.push_back(Key{left + static_cast<int>(i) * keyWidth, top + row * (kKeyHeight + kKeyGap), keyWidth,
                          kKeyHeight, Action::Insert, chars[i]});
    }
  }
  const int y4 = top + 3 * (kKeyHeight + kKeyGap);
  const int unit = width / 12;
  keys_.push_back(Key{0, y4, unit * 2, kKeyHeight, Action::Capitals, capitals_ ? "абв" : "АБВ"});
  keys_.push_back(Key{unit * 2, y4, unit * 2, kKeyHeight, Action::Page, symbols_ ? "абв" : "123"});
  keys_.push_back(Key{unit * 4, y4, unit * 5, kKeyHeight, Action::Space, "пробел"});
  keys_.push_back(Key{unit * 9, y4, width - unit * 9, kKeyHeight, Action::Erase, "стереть"});
  const int y5 = y4 + kKeyHeight + kKeyGap;
  keys_.push_back(Key{0, y5, width / 2, kKeyHeight, Action::Cancel, "Отмена"});
  keys_.push_back(Key{width / 2, y5, width - width / 2, kKeyHeight, Action::Done, "Готово"});
}

void PolkaKeyboardActivity::press(const Key& key) {
  switch (key.action) {
    case Action::Insert:
      if (length() < maxChars_) text_ += key.label;
      if (capitals_ && !symbols_) {  // one capital letter, then small ones again
        capitals_ = false;
        layout();
      }
      break;
    case Action::Space:
      if (length() < maxChars_ && !text_.empty() && text_.back() != ' ') text_ += ' ';
      break;
    case Action::Erase:
      while (!text_.empty()) {
        const auto last = static_cast<unsigned char>(text_.back());
        text_.pop_back();
        if ((last & 0xC0) != 0x80) break;  // the first byte of the character is gone too
      }
      break;
    case Action::Capitals:
      capitals_ = !capitals_;
      symbols_ = false;
      layout();
      break;
    case Action::Page:
      symbols_ = !symbols_;
      layout();
      break;
    default:
      break;
  }
  dirty_ = true;
}

void PolkaKeyboardActivity::loop() {
  // The callbacks may delete this activity: each is the last thing done here.
  if (mappedInput.wasReleased(MappedInputManager::Button::Back)) {
    if (onCancel_) onCancel_();
    return;
  }
  if (mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
    while (!text_.empty() && text_.back() == ' ') text_.pop_back();
    if (onDone_) onDone_(text_);
    return;
  }
  float nx = 0.0f;
  float ny = 0.0f;
  if (mappedInput.hasTouch() && mappedInput.wasTouchTapInScreen(renderer, nx, ny)) {
    const int x = static_cast<int>(nx * static_cast<float>(renderer.getScreenWidth()));
    const int y = static_cast<int>(ny * static_cast<float>(renderer.getScreenHeight()));
    for (const Key& key : keys_) {
      if (x < key.x || x >= key.x + key.w || y < key.y || y >= key.y + key.h + kKeyGap) continue;
      if (key.action == Action::Cancel) {
        if (onCancel_) onCancel_();
        return;
      }
      if (key.action == Action::Done) {
        while (!text_.empty() && text_.back() == ' ') text_.pop_back();
        if (onDone_) onDone_(text_);
        return;
      }
      const Key pressed = key;  // press() may rebuild keys_
      press(pressed);
      break;
    }
  }
  if (dirty_) {
    dirty_ = false;
    render();
  }
}

void PolkaKeyboardActivity::render() {
  renderer.clearScreen();
  const int width = renderer.getScreenWidth();
  const int textFont = systemFontIdForPointSize(12);
  const int keyFont = systemFontIdForPointSize(14);
  const int smallFont = systemFontIdForPointSize(8);
  int y = SubPage::header(renderer, title_.c_str());

  // the text so far, with a cursor
  const int lineHeight = renderer.text.getLineHeight(textFont) + 6;
  const int textBottom = keys_.empty() ? renderer.getScreenHeight() : keys_.front().y - 44;
  const size_t maxLines = static_cast<size_t>(std::max(1, (textBottom - y) / lineHeight));
  std::vector<std::string> lines;
  polka::wrapText(renderer, textFont, text_ + "|", width - 2 * kMargin, 40,
                  [&lines](const std::string& line) { lines.push_back(line); });
  // a long text shows its end, where the typing happens
  const size_t first = lines.size() > maxLines ? lines.size() - maxLines : 0;
  for (size_t i = first; i < lines.size(); ++i) {
    renderer.text.renderUntranslated(textFont, kMargin, y, lines[i].c_str());
    y += lineHeight;
  }
  char counter[32];
  snprintf(counter, sizeof(counter), "%u / %u", static_cast<unsigned>(length()), static_cast<unsigned>(maxChars_));
  renderer.text.renderUntranslated(smallFont, width - kMargin - renderer.text.getUntranslatedWidth(smallFont, counter),
                                   textBottom + 10, counter);

  for (const Key& key : keys_) {
    const bool control = key.action != Action::Insert;
    const bool strong = key.action == Action::Done || (key.action == Action::Capitals && capitals_ && !symbols_);
    const int font = control ? smallFont : keyFont;
    if (strong) {
      renderer.rectangle.fill(key.x + 2, key.y, key.w - 4, key.h, true, true);
    } else {
      renderer.rectangle.render(key.x + 2, key.y, key.w - 4, key.h, true, true);
    }
    const int labelWidth = renderer.text.getUntranslatedWidth(font, key.label.c_str());
    renderer.text.renderUntranslated(font, key.x + (key.w - labelWidth) / 2,
                                     key.y + (key.h - renderer.text.getLineHeight(font)) / 2, key.label.c_str(),
                                     !strong);
  }
  renderer.displayBuffer();
}
