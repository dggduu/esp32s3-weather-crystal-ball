#ifndef EARTH_OVERLAY_HPP
#define EARTH_OVERLAY_HPP

// Centered information overlay for the earth mode. The round panel sits behind
// a hemispherical lens that distorts the outer rim, so the whole card is kept
// within ~70 px of the screen centre (well inside the safe area).
#include "hud_base.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"

namespace earth {

struct EarthOverlayData {
  char city[40] = {};
  char coords[48] = {};
  char time[16] = {};
  char date[16] = {};
  char tz[24] = {};
  bool localValid = false;
  bool autoRotate = true;
  bool hasCity = false;
};

class EarthOverlay {
 public:
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, const EarthOverlayData &d) const;
};

// Mode-specific HUD: inherits visibility and auto-close from HudBase.
class EarthHud : public app::HudBase {
 public:
  void setData(const EarthOverlayData &d) { data_ = d; }
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows) override {
    if (!open_) return;
    overlay_.draw(g, y, rows, data_);
  }

 private:
  EarthOverlay overlay_;
  EarthOverlayData data_{};
};

}  // namespace earth
#endif
