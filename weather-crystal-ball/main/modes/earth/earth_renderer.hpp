#ifndef EARTH_RENDERER_HPP
#define EARTH_RENDERER_HPP

// Earth renderer for the ESP32 firmware. Scene is built once per frame in
// beginFrame(); each strip is rasterized by renderStrip() into the board's
// RGB565_SWAPPED strip buffer. The 2D background is filled by EarthScene
// before renderStrip(); Graphics3D clear is disabled.
#include <cstddef>
#include <cstdint>

#include "earth_atmosphere.hpp"
#include "earth_daynight.hpp"
#include "earth_math.hpp"
#include "earth_model.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx3d/gfx3d.hpp"

namespace earth {

class EarthRenderer {
 public:
  static constexpr float kFovYDeg = 35.0f;
  static constexpr float kNearPlane = 0.1f;
  static constexpr float kFarPlane = 50.0f;

  bool init(int width, int height, int detail, void *arena, size_t arenaBytes);
  void setTextures(const g2::Texture *day, const g2::Texture *night, const g2::Texture *cloud);
  bool ready() const { return ready_ && effect_.configured() && model_ && model_->vertexCount() > 0; }

  // Satellite-style camera: the Earth spins around its polar axis
  // (modelSpinYaw), while the camera orbits the Earth at (camYaw, camPitch)
  // and always looks at its centre. toSunModel is the sun direction in the
  // Earth's geographic (model) frame.
  void beginFrame(float modelSpinYaw, float camYawRad, float camPitchRad,
                  float cameraDistance, const g3::vec3f &toSunModel,
                  float cloudDriftRad);
  void endFrame();
  void renderStrip(g2::Graphics2D &g, int y, int rows, int ctx);

  bool projectLatLon(float latDeg, float lonDeg, float modelSpinYaw,
                     float camYawRad, float camPitchRad, float cameraDistance,
                     float &sx, float &sy, bool &visible) const;
  float globeScreenRadius(float cameraDistance) const;
  // View rotation of the last frame (for projecting background stars) and
  // focal length in pixels. Both are valid after beginFrame().
  const g3::mat4f &viewMatrix() const { return view_; }
  float focalPx() const { return focalPx_; }

  DayNightEffect &effect() { return effect_; }
  const DayNightEffect &effect() const { return effect_; }
  const g3::Stats &stats() const { return stats_; }
  int sphereSegmentsU() const { return model_ ? model_->segmentsU() : 0; }
  int sphereSegmentsV() const { return model_ ? model_->segmentsV() : 0; }
  size_t arenaBytes() const { return arenaBytes_; }

 private:
  int width_ = 0, height_ = 0;
  float focalPx_ = 1.0f;
  size_t arenaBytes_ = 0;
  EarthModel *model_ = nullptr;
  g3::Graphics3D g3d_;
  g3::mat4f projection_{};
  g3::mat4f view_{};
  g3::mat4f viewProj_{};  // projection_ * view_, cached by beginFrame()
  AtmosphereEffect atmosphere_;
  DayNightEffect effect_;
  g3::Stats stats_{};
  bool ready_ = false;
  bool rendering_ = false;
};

}  // namespace earth
#endif
