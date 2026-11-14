/**
 * @file PolkaEnd.cpp
 * @brief Definitions for PolkaEnd.
 */

#include "PolkaEnd.h"

#include <GfxRenderer.h>

#include <algorithm>
#include <cmath>

#include "Polka.h"
#include "activity/page/components/global/Button.h"
#include "system/Fonts.h"

namespace polka_end {
namespace {

constexpr int kMinHeight = 700;  // below this the statistics leave no room
constexpr int kLabelY = 14;
constexpr int kStarsY = 44;
constexpr int kStar = 44;
constexpr int kStarGap = 16;
constexpr int kLineY = 100;
constexpr int kLineHeight = 46;
constexpr int kMargin = 24;

int starsLeft(const GfxRenderer& renderer) {
  return (renderer.getScreenWidth() - (5 * kStar + 4 * kStarGap)) / 2;
}

/** A five-pointed star in a box of `size`, filled or as an outline. */
void drawStar(const GfxRenderer& renderer, const int left, const int top, const int size, const bool filled) {
  constexpr float kPi = 3.14159265f;
  const float outer = static_cast<float>(size) / 2.0f;
  const float inner = outer * 0.42f;
  const float cx = static_cast<float>(left) + outer;
  const float cy = static_cast<float>(top) + outer + 1.0f;
  float px[10];
  float py[10];
  for (int i = 0; i < 10; ++i) {
    const float radius = i % 2 == 0 ? outer : inner;
    const float angle = -kPi / 2.0f + static_cast<float>(i) * kPi / 5.0f;
    px[i] = cx + radius * std::cos(angle);
    py[i] = cy + radius * std::sin(angle);
  }
  if (filled) {
    // even-odd scanline fill
    for (int y = top; y <= top + size + 1; ++y) {
      const float line = static_cast<float>(y) + 0.5f;
      float cuts[10];
      int count = 0;
      for (int i = 0; i < 10; ++i) {
        const int j = (i + 1) % 10;
        if ((py[i] <= line) != (py[j] <= line)) {
          cuts[count++] = px[i] + (line - py[i]) * (px[j] - px[i]) / (py[j] - py[i]);
        }
      }
      std::sort(cuts, cuts + count);
      for (int i = 0; i + 1 < count; i += 2) {
        const int from = static_cast<int>(std::lround(cuts[i]));
        const int to = static_cast<int>(std::lround(cuts[i + 1]));
        if (to >= from) renderer.rectangle.fill(from, y, to - from + 1, 1, true);
      }
    }
    return;
  }
  for (int i = 0; i < 10; ++i) {
    const int j = (i + 1) % 10;
    const int x1 = static_cast<int>(std::lround(px[i]));
    const int y1 = static_cast<int>(std::lround(py[i]));
    const int x2 = static_cast<int>(std::lround(px[j]));
    const int y2 = static_cast<int>(std::lround(py[j]));
    renderer.line.render(x1, y1, x2, y2, true);
    renderer.line.render(x1, y1 + 1, x2, y2 + 1, true);  // two pixels: one is too faint on e-ink
  }
}

bool shown(const GfxRenderer& renderer) {
  return renderer.getScreenHeight() >= kMinHeight && polka::paired();
}

}  // namespace

void drawStars(const GfxRenderer& renderer, const int left, const int top, const int size, const int gap,
               const int rating) {
  for (int i = 0; i < 5; ++i) drawStar(renderer, left + i * (size + gap), top, size, i < rating);
}

bool render(const GfxRenderer& renderer, const std::string& bookPath) {
  if (!shown(renderer)) return false;
  const polka::Mark mark = polka::mark(bookPath);
  const int width = renderer.getScreenWidth();
  const int labelFont = systemFontIdForPointSize(10);
  const int lineFont = systemFontIdForPointSize(10);

  const char* label = mark.rating > 0 ? "Ваша оценка" : "Оцените книгу";
  renderer.text.renderUntranslated(labelFont, (width - renderer.text.getUntranslatedWidth(labelFont, label)) / 2, kLabelY,
                                   label);
  const int left = starsLeft(renderer);
  for (int i = 0; i < 5; ++i) drawStar(renderer, left + i * (kStar + kStarGap), kStarsY, kStar, i < mark.rating);

  // the line to oneself, or the invitation to write one
  const int lineWidth = width - 2 * kMargin;
  if (mark.line.empty()) {
    Button::render(renderer, ButtonBounds{kMargin, kLineY, lineWidth, kLineHeight}, "Строчка себе на потом", false,
                   lineFont);
  } else {
    const std::string quoted = "\xC2\xAB" + mark.line + "\xC2\xBB";
    const std::string text = renderer.text.truncate(lineFont, quoted.c_str(), lineWidth - 24);
    renderer.rectangle.render(kMargin, kLineY, lineWidth, kLineHeight, true, true);
    renderer.text.renderUntranslated(
        lineFont, (width - renderer.text.getUntranslatedWidth(lineFont, text.c_str())) / 2,
        kLineY + (kLineHeight - renderer.text.getLineHeight(lineFont)) / 2, text.c_str());
  }
  return true;
}

Tap tap(const GfxRenderer& renderer, const std::string& bookPath, const std::string& title, const std::string& author,
        const int x, const int y) {
  if (!shown(renderer)) return Tap::None;
  if (y >= kLineY && y < kLineY + kLineHeight && x >= kMargin && x < renderer.getScreenWidth() - kMargin) {
    return Tap::Line;
  }
  if (y < kStarsY - 10 || y >= kStarsY + kStar + 8) return Tap::None;
  const int left = starsLeft(renderer) - kStarGap / 2;
  const int cell = kStar + kStarGap;
  if (x < left || x >= left + 5 * cell) return Tap::None;
  const int rating = (x - left) / cell + 1;
  polka::setRating(bookPath, title, author, polka::mark(bookPath).rating == rating ? 0 : rating);
  return Tap::Rated;
}

}  // namespace polka_end
