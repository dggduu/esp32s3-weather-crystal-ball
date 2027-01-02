#ifndef EARTH_DAY_NIGHT_EFFECT_HPP
#define EARTH_DAY_NIGHT_EFFECT_HPP

// Combined Earth surface effect for the ESP32 earth mode: one custom vertex +
// span shader draws the day texture, additive night city lights, additive
// cloud layer and the atmospheric surface veil in a single raster pass over
// the sphere. The old implementation submitted three overlapping spheres plus
// a separate full-screen veil quad; merging them removes 3x sphere overdraw
// and one full-screen additive pass while keeping the same look.
#include "shapoco/gfx3d/shader.hpp"
#include "earth_math.hpp"

namespace earth {

namespace detail {
struct AtmosphereVeilUniforms;
}

namespace detail {
struct SurfaceUniforms {
  float enabled = 1.0f;
  int32_t cloudShiftQ8 = 0;  // cloud_u shift in texels, Q8
  int32_t cloudEnabled = 1;
  const uint16_t *dayPixels = nullptr;
  const uint16_t *nightPixels = nullptr;
  const uint16_t *cloudPixels = nullptr;
  const AtmosphereVeilUniforms *veil = nullptr;
  int32_t texW = 512, texH = 256;
};
}  // namespace detail

class DayNightEffect {
 public:
  DayNightEffect();
  DayNightEffect(const DayNightEffect &) = delete;
  DayNightEffect &operator=(const DayNightEffect &) = delete;

  void configure(const g2::Texture *dayTexture, const g2::Texture *nightTexture,
                 const g2::Texture *cloudTexture = nullptr);
  void setEnabled(bool enabled) { uniforms_.enabled = enabled ? 1.0f : 0.0f; }
  bool enabled() const { return uniforms_.enabled >= 0.5f; }
  void setCloudsEnabled(bool enabled) { cloudsEnabled_ = enabled; }
  bool cloudsEnabled() const { return cloudsEnabled_ && cloudConfigured_; }
  bool cloudConfigured() const { return cloudConfigured_; }
  bool configured() const { return configured_; }
  // Cloud texture longitude shift (radians of equatorial rotation) applied in
  // the combined span shader.
  void setCloudDrift(float rad);
  // Veil (haze) parameters refreshed each frame by AtmosphereEffect::update().
  void setVeilUniforms(const detail::AtmosphereVeilUniforms *veil) {
    veil_ = veil;
    uniforms_.veil = veil;
  }

  const g3::Material &surfaceMaterial() const { return surfaceMaterial_; }

 private:
  detail::SurfaceUniforms uniforms_{};
  g3::Shader surfaceShader_{};
  g3::Material surfaceMaterial_{};
  const detail::AtmosphereVeilUniforms *veil_ = nullptr;
  bool configured_ = false;
  bool cloudConfigured_ = false;
  bool cloudsEnabled_ = true;
};

}  // namespace earth
#endif
