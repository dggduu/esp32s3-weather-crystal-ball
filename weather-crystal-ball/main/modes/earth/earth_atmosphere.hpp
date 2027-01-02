#ifndef EARTH_ATMOSPHERE_EFFECT_HPP
#define EARTH_ATMOSPHERE_EFFECT_HPP

#include <array>
#include <cstdint>

#include "shapoco/gfx3d/shader.hpp"

#include "earth_math.hpp"

namespace earth {

namespace detail {
// Uniforms of the outer halo pass (quad behind the Earth, screen-space radial
// falloff, brighter towards the sunlit limb).
struct AtmosphereHaloUniforms {
  float cx = 0.0f, cy = 0.0f;          // globe centre on screen (pixels)
  float innerR = 1.0f, outerR = 2.0f;  // halo start / end radius (pixels)
  float sunX = 0.0f, sunY = 0.0f;      // screen-space direction towards the sun
  float intensity = 1.0f;
  float pad = 0.0f;

  // Fixed-point copies (Q8 pixels / Q12 factors) used by the RGB565 fast
  // path in earth_atmosphere.cpp; filled together with the float fields.
  int32_t cxQ8 = 0, cyQ8 = 0;
  int32_t innerRQ8 = 256, outerRQ8 = 512;
  uint32_t innerR2Q16 = 65536;
  int32_t invRangeQ12 = 0;
  int32_t sunXQ12 = 0, sunYQ12 = 0;
  int32_t intensityQ12 = 4096;
};

// Uniforms of the surface veil pass (quad in front of the Earth). The shader
// reconstructs the view-space normal of the sphere per pixel from the screen
// position, evaluates the same soft terminator as the Earth shaders and adds
// a blue Rayleigh-like haze: a thin veil over the whole day disc plus a much
// stronger layer towards the limb. This is what keeps the planet from looking
// like a razor-sharp texture on a ball.
struct AtmosphereVeilUniforms {
  float cx = 0.0f, cy = 0.0f;      // globe centre on screen (pixels)
  float radius = 1.0f;             // globe silhouette radius (pixels)
  float sunX = 0.0f, sunY = 0.0f, sunZ = 0.0f;  // towards sun, view space
  float strength = 0.85f;          // limb haze strength
  float base = 0.13f;              // uniform veil over the day disc

  // Fixed-point copies (Q14 factors) for the RGB565 fast path.
  int32_t cxQ8 = 0, cyQ8 = 0;
  int32_t invRadiusQ22 = 0;  // 1/radius in Q22: small value, needs headroom
  int32_t sunXQ14 = 0, sunYQ14 = 0, sunZQ14 = 0;
  int32_t strengthQ14 = 13924;     // 0.85 in Q14
  int32_t baseQ14 = 2130;          // 0.13 in Q14
};
}  // namespace detail

// Atmospheric scattering. The outer halo is a custom SPAN shader pass; the
// surface veil is folded into the combined Earth surface shader
// (earth_daynight.cpp) to avoid a separate full-screen pass:
//
//   1. Halo  (first, back layer):  additive quad behind the Earth; radial
//      falloff outside the silhouette, brighter on the sunlit limb.
//   2. Veil  (last, front layer):  additive quad in front of the Earth; per
//      pixel it reconstructs the sphere normal, computes the sunlit factor and
//      adds blue haze that thickens towards the limb. Day detail keeps a soft,
//      humid look instead of a crisp cut-out, and the silhouette blends into
//      the outer halo.
//
// Only 2 + 2 triangles of geometry and two span shader passes over the 360x360
// screen: no textures, no PBR, no post-process buffers, suitable for embedded
// targets with an FPU (or a LUT-based rewrite on cores without one).
class AtmosphereEffect {
 public:
  AtmosphereEffect();
  ~AtmosphereEffect() = default;
  AtmosphereEffect(const AtmosphereEffect &) = delete;
  AtmosphereEffect &operator=(const AtmosphereEffect &) = delete;

  void init(int screenWidth, int screenHeight);
  // globeRadiusPx: projected silhouette radius for the current camera;
  // sunDirToSun: direction towards the sun in view space (+X right, +Y up,
  // +Z towards the viewer). For the straight-on camera used here this equals
  // the rotated world direction.
  void update(float globeRadiusPx, const g3::vec3f &sunDirToSun);

  const g3::Material &haloMaterial() const { return haloMaterial_; }
  const detail::AtmosphereVeilUniforms &veilUniforms() const { return veilUniforms_; }
  // Shared camera-facing quad (both passes use the same vertex buffer).
  const g3::Primitive &primitive() const { return primitive_; }
  static constexpr float quadHalfSize() { return kQuadHalfSize; }

 private:
  static constexpr float kQuadHalfSize = 3.0f;  // world units, plane z = 0

  detail::AtmosphereHaloUniforms haloUniforms_{};
  detail::AtmosphereVeilUniforms veilUniforms_{};
  g3::Shader haloShader_{};
  g3::Material haloMaterial_{};
  std::array<g3::Vertex, 4> vertices_{};
  std::array<uint16_t, 6> indices_{0, 1, 2, 0, 2, 3};
  g3::VertexBuffer vb_{};
  g3::Primitive primitive_{};
  bool initialized_ = false;
};

}  // namespace earth

#endif  // EARTH_ATMOSPHERE_EFFECT_HPP
