#ifndef EARTH_DAY_NIGHT_EFFECT_HPP
#define EARTH_DAY_NIGHT_EFFECT_HPP

// Day / night / cloud materials for the ESP32 earth mode, using ShapoGFX
// custom vertex shaders (SHAPOGFX3D_SHADER=1). The day/night effect is fixed
// ON in this mode; there is no UI toggle.
#include "shapoco/gfx3d/shader.hpp"
#include "earth_math.hpp"

namespace earth {

namespace detail {
struct DayNightUniforms {
  float enabled = 1.0f;
  float padding[3] = {0, 0, 0};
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

  const g3::Material &dayMaterial() const { return dayMaterial_; }
  const g3::Material &nightMaterial() const { return nightMaterial_; }
  const g3::Material &cloudMaterial() const { return cloudMaterial_; }

 private:
  detail::DayNightUniforms uniforms_{};
  g3::Shader dayShader_{};
  g3::Shader nightShader_{};
  g3::Shader cloudShader_{};
  g3::Material dayMaterial_{};
  g3::Material nightMaterial_{};
  g3::Material cloudMaterial_{};
  bool configured_ = false;
  bool cloudConfigured_ = false;
  bool cloudsEnabled_ = true;
};

}  // namespace earth
#endif
