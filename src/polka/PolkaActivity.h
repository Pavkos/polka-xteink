#pragma once

/**
 * @file PolkaActivity.h
 * @brief The «Полка» screen: the card this reader belongs to, syncing with it, and its options.
 */

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "Polka.h"
#include "activity/ActivityWithSubactivity.h"

class PolkaActivity final : public ActivityWithSubactivity {
 public:
  PolkaActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::function<void()> onClose, bool syncOnEnter = false, bool libraryOnEnter = false)
      : ActivityWithSubactivity("Polka", renderer, mappedInput), onClose_(std::move(onClose)), syncOnEnter_(syncOnEnter), libraryOnEnter_(libraryOnEnter) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  bool preventAutoSleep() override { return busy_.load() || ActivityWithSubactivity::preventAutoSleep(); }

 private:
  enum class Screen { Home, Working, Pairing, Message, Library, Books, Rate };
  enum class Job { None, Pair, Sync, Unlink, Library, LibraryMore, LibraryGet };
  /** The tappable rows of the home screen, top to bottom. */
  enum Row { RowPair = 0, RowSync, RowLibrary, RowBooks, RowAuto, RowQuote, RowUnlink, RowCount };
  static constexpr int kLibraryRows = 7;  ///< books on one screen of the library

  std::function<void()> onClose_;
  bool syncOnEnter_, libraryOnEnter_;
  SemaphoreHandle_t mutex_ = nullptr;
  std::atomic<bool> busy_{false};
  std::atomic<bool> cancel_{false};
  std::atomic<bool> dirty_{true};
  std::atomic<int> wifiResult_{0};  ///< what the Wi-Fi screen reported: 0 nothing yet, 1 connected, 2 not

  // Guarded by mutex_: written by the worker task, read by the screen.
  Screen screen_ = Screen::Home;
  std::string line_;          ///< what is happening, or the result
  std::string detail_;        ///< a second, quieter line
  polka::PairTicket ticket_;
  polka::Status status_;
  std::vector<polka::LibraryBook> library_;  ///< the books of the card that are not on this reader
  std::string libraryNext_;                  ///< the cursor of the next page; empty at the end
  Screen afterMessage_ = Screen::Home;       ///< where «Хорошо» leads

  Job job_ = Job::None;
  int selected_ = 0;
  int rowY_[RowCount] = {};
  int rowHeight_ = 0;
  bool confirmUnlink_ = false;
  int libraryTop_ = 0;       ///< the first book on the screen
  int librarySelected_ = 0;  ///< for the buttons; an index into library_
  int libraryPick_ = -1;     ///< the book being downloaded
  bool libraryAdvance_ = false;  ///< show the next screen once more books are loaded
  int libraryListY_ = 0;
  int libraryRowHeight_ = 0;
  int libraryBarY_ = 0;
  // «Оценить книгу»: the books read here. Only the main loop touches these.
  std::vector<polka::ReadBook> books_;
  int booksTop_ = 0;
  int booksSelected_ = 0;
  int rateIndex_ = -1;  ///< the book on the rating screen
  int rateStarsY_ = 0;
  int rateLineY_ = 0;

  void start(Job job);
  void runJob();
  void work();
  static void workerTrampoline(void* param);
  void show(Screen screen, const std::string& line, const std::string& detail = "");
  void refreshStatus();
  bool rowVisible(int row) const;
  void activate(int row);

  void render();
  void renderHome();
  void renderPairing();
  void renderMessage(bool working);
  void renderLibrary();
  void loopLibrary();
  void libraryNextScreen();
  void libraryDownload(int index);
  void openBooks();
  void renderBooks();
  void loopBooks();
  void renderRate();
  void loopRate();
  void rate(int rating);
  void editLine();
  void drawQr(int x, int y, int pixel, const std::string& data) const;
};
