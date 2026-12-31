#ifndef APP_DOG_BUBBLE_HPP
#define APP_DOG_BUBBLE_HPP

// 2D emotion/speech bubble drawn above the dog's head. The anchor is the
// dog's head projected from world space to screen coordinates; the bubble
// stays inside the glass dome, pops in with a small overshoot, bobs gently
// and fades out at the end of its life.

#include "model.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"

namespace app {

class DogBubble {
 public:
  // Draw the bubble for one screen strip. sx/sy is the projected anchor.
  static void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, float sx, float sy,
                   const ModelBubble &b);
};

}  // namespace app

#endif
