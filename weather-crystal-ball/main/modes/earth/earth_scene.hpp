#ifndef EARTH_SCENE_HPP
#define EARTH_SCENE_HPP

// Earth display mode for the 360x360 round screen.
//
// - fixed day/night look (no toggle)
// - auto-rotation keeps running while the IMU adds a bounded local view
//   offset (yaw/pitch) for 3D view tracking
// - touch: short press toggles auto-rotation, long press toggles the centered
//   information overlay, 3 s hold is handled by the app (IMU recalibration)
// - the GUI is kept near the screen centre because the hemispherical lens
//   distorts the outer rim
#include <cstdint>
#include <ctime>

#include "earth_geo.hpp"
#include "earth_overlay.hpp"
#include "earth_renderer.hpp"
#include "earth_texture.hpp"

namespace app {

class EarthScene {
 public:
  bool init(int width, int height);
  bool ready() const { return ready_; }

  void update(float dt);
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core);

  void setCameraOrbit(float yawRad, float pitchRad) {
    orbitYaw_ = yawRad;
    orbitPitch_ = pitchRad;
  }
  void toggleAutoRotate() { autoRotate_ = !autoRotate_; }
  void setAutoRotate(bool on) { autoRotate_ = on; }
  bool autoRotate() const { return autoRotate_; }
  void toggleOverlay() { hud_.toggle(); }
  void hideOverlay() { hud_.hide(); }
  bool overlayVisible() const { return hud_.visible(); }
  void noteActivity() { hud_.noteActivity(); }
  const char *cityName() const { return overlayData_.city; }

 private:
  struct Star {
    earth::g3::vec3f dir{0.0f, 0.0f, -1.0f};  // world direction at infinity
    uint8_t r = 0, g = 0, b = 0;
    uint8_t size = 1;
    uint8_t base = 255;    // peak brightness (0..255)
    uint8_t twPhase = 0;   // twinkle phase offset
    uint8_t twSpeed = 0;   // 0 = steady, 1..3 = twinkle rate class
  };
  static constexpr int kStarCount = 800;
  Star stars_[kStarCount] = {};
  // Per-frame projected positions / brightness, computed once in update()
  // so draw() only does integer band filtering (was: full projection per strip).
  int16_t starSX_[kStarCount] = {};
  int16_t starSY_[kStarCount] = {};
  uint8_t starBright_[kStarCount] = {};
  void buildStars();
  void projectStars();
  void refreshLocation();
  void computeBaseView();
  void refreshTime();
  void refreshSun();
  void drawMarker(shapoco::gfx2d::Graphics2D &g) const;

  int width_ = 0, height_ = 0;
  void *arena_ = nullptr;
  earth::EarthTexture textures_;
  earth::EarthRenderer renderer_;
  earth::EarthHud hud_;
  earth::EarthOverlayData overlayData_{};

  bool ready_ = false;
  bool autoRotate_ = true;

  char cityId_[12] = {};
  bool ipValid_ = false;
  bool ipApplied_ = false;
  earth_geo::Location ipLoc_{};
  float cityLat_ = 39.9042f;
  float cityLon_ = 116.4074f;

  float baseCamYaw_ = 0.0f, baseCamPitch_ = 0.30f;
  float spinYaw_ = 0.0f;
  float orbitYaw_ = 0.0f, orbitPitch_ = 0.0f;
  float cloudDrift_ = 0.0f;
  earth::g3::vec3f toSunModel_{0.0f, 0.0f, 1.0f};
  bool sunValid_ = false;
  float time_ = 0.0f;
  float refreshTimer_ = 0.0f;
  int timezoneMin_ = 0;
  bool haveTimezone_ = false;

  float markerX_ = 0.0f, markerY_ = 0.0f;
  bool markerVisible_ = false;
};

}  // namespace app
#endif
