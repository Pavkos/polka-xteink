#pragma once

/**
 * @file PolkaKeyboardActivity.h
 * @brief A touch keyboard with Russian letters, for the line to oneself.
 *
 * Inx Pro's own keyboard holds one byte per key, so it cannot type Cyrillic. This one is
 * small and separate: letters, a page of digits and punctuation, a space and an eraser.
 * Back cancels, «Готово» (or Confirm) returns the text.
 */

#include <functional>
#include <string>
#include <vector>

#include "activity/Activity.h"

class PolkaKeyboardActivity final : public Activity {
 public:
  using Done = std::function<void(const std::string&)>;
  using Cancel = std::function<void()>;

  /** @param maxChars the longest text, in characters (not bytes). */
  PolkaKeyboardActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, std::string title, std::string text,
                        const size_t maxChars, Done onDone, Cancel onCancel)
      : Activity("PolkaKeyboard", renderer, mappedInput),
        title_(std::move(title)),
        text_(std::move(text)),
        maxChars_(maxChars),
        onDone_(std::move(onDone)),
        onCancel_(std::move(onCancel)) {}

  void onEnter() override;
  void loop() override;

 private:
  enum class Action { None, Insert, Erase, Space, Capitals, Page, Cancel, Done };
  struct Key {
    int x, y, w, h;
    Action action;
    std::string label;  ///< what is drawn; for Insert also what is typed
  };

  std::string title_;
  std::string text_;
  size_t maxChars_;
  Done onDone_;
  Cancel onCancel_;
  bool capitals_ = false;
  bool symbols_ = false;
  bool dirty_ = true;
  std::vector<Key> keys_;

  void layout();
  void render();
  void press(const Key& key);
  size_t length() const;
};
