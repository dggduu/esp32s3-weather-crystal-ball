#ifndef APP_TOON_SHADER_HPP
#define APP_TOON_SHADER_HPP

// Shared vertex stage for the whole diorama (scene props, models and the dog):
// bright, vivid cartoon sunlight in the spirit of a painted anime backdrop.
//
// The original stage quantized the light into three flat bands (0 / 0.64 / 1.0)
// on a dark ambient, which read as a hard, muddy retro/PS1 look. This one
// keeps a cel read but makes it luminous, soft and colourful:
//   - wrapped (half-Lambert) diffuse: light bleeds past the terminator, so
//     there is no black side and no hard seam;
//   - a readable, smooth cel terminator plus a golden top band, giving clear
//     bright-vs-shade contrast without any hard steps;
//   - golden sunlight against a cool chromatic sky ambient (blue in daylight,
//     violet at dusk, deep blue at night), so the contrast is carried by warm
//     light vs. cool luminous shade rather than by darkening;
//   - a "paint" lift on the albedo (gamma 0.75) that opens up dark palette
//     colours like the sage pedestal or pine green;
//   - hemisphere fill and a warm ground bounce that keep the lower tiers and
//     undersides open and bright;
//   - a soft rim glow on silhouette edges, strongest on the lit side;
//   - a vividness lift and a hue-preserving highlight roll-off, so colours
//     stay saturated and bright surfaces ease off instead of clipping.

#include <cmath>

#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx3d/shader.hpp"

namespace app {

namespace g3 = shapoco::gfx3d;

inline float toonClamp01(float t) { return t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t); }

inline float toonSmooth(float t) {
  t = toonClamp01(t);
  return t * t * (3.0f - 2.0f * t);
}

// Paint lift: c^0.75 via two square roots, brightening dark albedos much more
// than light ones so a dark sage or pine reads fresh and colourful.
inline float toonLift(float c) {
  return c <= 0.0f ? 0.0f : std::sqrt(c * std::sqrt(c));
}

inline void toonVertexShader(const g3::VertexShaderContext &ctx, const g3::VertexIn &in,
                             uint16_t, g3::VertexOut &out) {
  const g3::Material &m = ctx.material;
  const g3::vec3f n = ctx.viewNormal(in.normal);
  const g3::vec3f ld = ctx.parallelLightDir();
  const g3::vec3f env = ctx.environmentLight();
  const g3::vec3f sun = ctx.parallelLight();

  // Wrapped diffuse: the light bleeds past the terminator, so the shadow side
  // keeps a soft gradient instead of dropping to black.
  const float ndl = -(n.x * ld.x + n.y * ld.y + n.z * ld.z);
  const float wrap = toonClamp01((ndl + 0.25f) / 1.25f);

  // Soft cel curve: a readable (still smooth) terminator and a golden top band
  // on the faces that catch the sun; the top band pushes past 1.0 so sunlit
  // surfaces pop against the shade.
  const float lit = toonSmooth((wrap - 0.42f) / 0.22f);
  const float glow = toonSmooth((wrap - 0.66f) / 0.24f);
  const float cel = 0.34f + 0.56f * lit + 0.16f * glow;  // 0.34 .. 0.90 .. 1.06

  // Hemisphere fill: sky light from above, slightly less from below; a warm
  // bounce off the ground lifts the underside of the pedestal and drifts.
  const float up = toonClamp01(n.y * 0.5f + 0.5f);
  const float fill = 0.95f + 0.20f * up;  // 0.95 .. 1.15
  const float bounce = toonClamp01(-n.y) * 0.20f;

  // Cool chromatic sky ambient: push the ambient away from grey and bias it
  // toward blue so the shade is a clean sky colour instead of muddy grey.
  const float envL = 0.2126f * env.x + 0.7152f * env.y + 0.0722f * env.z;
  const float envR = envL + (env.x - envL) * 1.40f - 0.06f * envL;
  const float envG = envL + (env.y - envL) * 1.40f;
  const float envB = envL + (env.z - envL) * 1.40f + 0.12f * envL;

  // Golden sunlight: warm yellow-white, the complementary partner of the cool
  // sky ambient.
  const g3::vec3f warm = {sun.x * 1.16f, sun.y * 1.03f, sun.z * 0.76f};

  // Overall exposure: keeps the whole frame bright and airy; the highlight
  // roll-off below still protects the brightest sunlit surfaces.
  constexpr float kExposure = 0.90f;
  const float sunK = cel + bounce;
  const float lr = (envR * fill + warm.x * sunK) * kExposure;
  const float lg = (envG * fill + warm.y * sunK) * kExposure;
  const float lb = (envB * fill + warm.z * sunK) * kExposure;

  // Albedo: material colour (ambient and diffuse share it on every lit
  // material) times the per-vertex tint (pedestal tiers, house, dog...).
  float ar = m.diffuse.r, ag = m.diffuse.g, ab = m.diffuse.b;
  if (m.flags & g3::MaterialFlags::VERTEX_COLOR) {
    ar *= (float)shapoco::gfx2d::colorR(in.color) * (1.0f / 255.0f);
    ag *= (float)shapoco::gfx2d::colorG(in.color) * (1.0f / 255.0f);
    ab *= (float)shapoco::gfx2d::colorB(in.color) * (1.0f / 255.0f);
  }
  ar = toonLift(ar);
  ag = toonLift(ag);
  ab = toonLift(ab);

  float r = ar * lr;
  float g = ag * lg;
  float b = ab * lb;

  // Soft rim: a sunlit glow on silhouette edges, strongest where the surface
  // also faces the light, like the bright edge light of a painted backdrop.
  const float rim = 1.0f - toonClamp01(n.z);
  const float rimK = 0.16f * rim * rim * (0.35f + 0.65f * lit);
  r += (0.40f + 0.60f * ar) * warm.x * rimK;
  g += (0.40f + 0.60f * ag) * warm.y * rimK;
  b += (0.40f + 0.60f * ab) * warm.z * rimK;

  // Vividness lift: push colour a little away from its luminance so the
  // palette reads clean and saturated instead of pastel-grey.
  const float luma = 0.2126f * r + 0.7152f * g + 0.0722f * b;
  const float vivid = 1.25f;
  r = luma + (r - luma) * vivid;
  g = luma + (g - luma) * vivid;
  b = luma + (b - luma) * vivid;

  // Highlight roll-off, hue preserving: only the channel that exceeds 1 is
  // compressed, and all three are scaled together, so bright gold or cream
  // stays saturated instead of washing out to white.
  const float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
  if (mx > 1.0f) {
    const float d = mx - 1.0f;
    const float k = (1.0f - 0.45f * d * d / (d + 1.2f)) / mx;
    r *= k;
    g *= k;
    b *= k;
  }

  out.color = {toonClamp01(r), toonClamp01(g), toonClamp01(b)};
}

}  // namespace app

#endif  // APP_TOON_SHADER_HPP
