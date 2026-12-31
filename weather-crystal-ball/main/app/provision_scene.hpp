#ifndef APP_PROVISION_SCENE_HPP
#define APP_PROVISION_SCENE_HPP

// Provisioning screen shown before Wi-Fi provisioning completes:
// plain white background with black URL(s) centered on the 360x360 display
// (ASCII only, no Chinese glyphs required).

#include "shapoco/gfx2d/graphics2d.hpp"

namespace app {

class ProvisionScene {
 public:
  bool init(int width, int height);

  // Draw one strip of the white provisioning screen (URLs for phone).
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core) const;

  // Draw one strip of the white "Connecting..." screen shown at boot while
  // saved Wi-Fi credentials are being used to connect.
  void drawConnecting(shapoco::gfx2d::Graphics2D &g, int y, int rows,
                      int core) const;

 private:
  int width_ = 0, height_ = 0;
};

}  // namespace app

#endif
