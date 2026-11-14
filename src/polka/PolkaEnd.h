#pragma once

/**
 * @file PolkaEnd.h
 * @brief «Полка» on the reader's end-of-book screen: five stars and a line to oneself.
 *
 * The block sits above Inx Pro's reading statistics. It is drawn only with a card and only
 * on a portrait screen (in landscape the statistics take the whole height).
 */

#include <string>

class GfxRenderer;

namespace polka_end {

/** Draws the block into the frame buffer. False when there is nothing to draw. */
bool render(const GfxRenderer& renderer, const std::string& bookPath);

/** Five stars in a row, `rating` of them filled. */
void drawStars(const GfxRenderer& renderer, int left, int top, int size, int gap, int rating);

enum class Tap {
  None,   ///< the tap was not for the block
  Rated,  ///< a star was tapped and the rating saved: redraw the screen
  Line,   ///< the line was tapped: open the keyboard
};

/** A tap at screen point (x, y). A tap on the current rating takes the rating away. */
Tap tap(const GfxRenderer& renderer, const std::string& bookPath, const std::string& title, const std::string& author,
        int x, int y);

}  // namespace polka_end
