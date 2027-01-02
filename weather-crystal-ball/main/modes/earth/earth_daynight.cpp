#include "earth_daynight.hpp"

#include <cmath>
#include <cstdint>

#include "earth_atmosphere.hpp"

namespace earth {

namespace {

constexpr float kDayStart = -0.22f;
constexpr float kDayEnd = 0.25f;
constexpr float kNightStart = -0.28f;
constexpr float kNightEnd = 0.16f;

inline uint16_t swap16(uint16_t v) {
  return (uint16_t)((v >> 8) | (v << 8));
}

// RGB565 (stored byte-swapped in the .tex assets) -> 8-bit channels.
inline void decode565(const uint16_t *tex, uint32_t u, uint32_t v,
                      uint32_t texW, uint32_t texH, int &r, int &g, int &b) {
  const uint16_t raw = tex[(v & (texH - 1u)) * texW + (u & (texW - 1u))];
  const uint16_t c = swap16(raw);
  const int r5 = c >> 11;
  const int g6 = (c >> 5) & 63;
  const int b5 = c & 31;
  r = (r5 << 3) | (r5 >> 2);
  g = (g6 << 2) | (g6 >> 4);
  b = (b5 << 3) | (b5 >> 2);
}

// Fixed-point helpers shared by the veil layer (same maths as
// earth_atmosphere.cpp so the combined output matches the old separate pass).
constexpr int32_t kQ12 = 1 << 12;
constexpr int32_t kQ14 = 1 << 14;
inline int32_t mulQ(int32_t a, int32_t b, int shift) {
  return (int32_t)(((int64_t)a * b) >> shift);
}
inline uint32_t isqrt32(uint32_t v) {
  uint32_t res = 0;
  uint32_t bit = 1u << 30;
  while (bit > v) bit >>= 2;
  while (bit != 0) {
    const uint32_t t = res + bit;
    if (v >= t) {
      v -= t;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return res;
}
struct Smooth01Lut {
  int32_t v[257];
  constexpr Smooth01Lut() : v{} {
    for (int i = 0; i <= 256; ++i) {
      const float t = (float)i / 256.0f;
      v[i] = (int32_t)(t * t * (3.0f - 2.0f * t) * (float)kQ14 + 0.5f);
    }
  }
};
constexpr Smooth01Lut kSmooth01Lut{};
inline int32_t smooth01Q14(int32_t xQ8) {
  if (xQ8 <= 0) return 0;
  if (xQ8 >= 256) return kQ14;
  return kSmooth01Lut.v[xQ8];
}

}  // namespace

// Vertex stage: packs the three lighting factors into the vertex colour
// (R = day, G = night) so one sphere pass can evaluate all layers.
void surfaceVertexShader(const g3::VertexShaderContext &ctx,
                         const g3::VertexIn &in, uint16_t,
                         g3::VertexOut &out) {
  const detail::SurfaceUniforms &u =
      *static_cast<const detail::SurfaceUniforms *>(ctx.user);
  if (u.enabled < 0.5f) {
    out.color = {1.0f, 1.0f, 1.0f};
    return;
  }
  const g3::vec3f n = ctx.viewNormal(in.normal);
  const g3::vec3f l = ctx.parallelLightDir();
  const float ndl = -(n.x * l.x + n.y * l.y + n.z * l.z);
  const float day = smoothstepf(kDayStart, kDayEnd, ndl);
  const float night = 1.0f - smoothstepf(kNightStart, kNightEnd, ndl);
  out.color = {day, night, 0.0f};
}

// Span stage: samples day / night / cloud maps and adds the atmospheric veil
// in one pixel pass. RGB565/RGB565_SWAPPED use fixed-point integer maths.
void surfaceSpanShader(const g3::SpanShaderContext &ctx, g3::SpanArgs &a) {
  if (a.n <= 0) return;
  const detail::SurfaceUniforms &u =
      *static_cast<const detail::SurfaceUniforms *>(a.user);
  if ((a.format != g2::PixelFormat::RGB565 &&
       a.format != g2::PixelFormat::RGB565_SWAPPED) ||
      !u.dayPixels) {
    ctx.drawStandard(a);
    return;
  }
  const bool sw = a.format == g2::PixelFormat::RGB565_SWAPPED;
  uint16_t *row = static_cast<uint16_t *>(a.row) + a.x;

  // Interpolated lighting factors (16.16 vertex colour from the span args).
  int32_t day16 = a.r;
  int32_t night16 = a.g;
  int32_t uu = a.u;
  int32_t vv = a.v;
  const int32_t shift16 = u.cloudShiftQ8 << 8;  // Q8 texels -> 16.16 texels
  const uint32_t texW = (uint32_t)u.texW, texH = (uint32_t)u.texH;

  // Veil setup (identical to the old veil quad pass).
  const detail::AtmosphereVeilUniforms *veil = u.veil;
  int32_t pxQ8 = 0, pyQ14 = 0;
  if (veil) {
    pxQ8 = ((int32_t)a.screenX << 8) + 128 - veil->cxQ8;
    const int32_t pyQ8 = -(((int32_t)a.screenY << 8) + 128 - veil->cyQ8);
    pyQ14 = mulQ(pyQ8, veil->invRadiusQ22, 16);
  }
  constexpr int64_t kOneQ28 = 1ll << 28;

  for (int i = 0; i < a.n; ++i) {
    // Vertex colors are 0..255 in 16.16: >> 16 gives ~0..256 (Q8 factor).
    int dayQ8 = (day16 + 32768) >> 16;
    if (dayQ8 < 0) dayQ8 = 0;
    if (dayQ8 > 256) dayQ8 = 256;
    int nightQ8 = (night16 + 32768) >> 16;
    if (nightQ8 < 0) nightQ8 = 0;
    if (nightQ8 > 256) nightQ8 = 256;

    const uint32_t tu = (uint32_t)uu >> 16;
    const uint32_t tv = (uint32_t)vv >> 16;
    const uint32_t cu = (uint32_t)(uu + shift16) >> 16;

    int dr8, dg8, db8;
    decode565(u.dayPixels, tu, tv, texW, texH, dr8, dg8, db8);
    int nr8 = 0, ng8 = 0, nb8 = 0;
    if (u.nightPixels) decode565(u.nightPixels, tu, tv, texW, texH, nr8, ng8, nb8);
    int cr8 = 0, cg8 = 0, cb8 = 0;
    if (u.cloudPixels && u.cloudEnabled) {
      decode565(u.cloudPixels, cu, tv, texW, texH, cr8, cg8, cb8);
    }

    // Light multipliers in Q8.
    const int dlR = 13 + ((243 * dayQ8) >> 8);
    const int dlG = 17 + ((230 * dayQ8) >> 8);
    const int dlB = 26 + ((204 * dayQ8) >> 8);
    const int nlR = nightQ8;
    const int nlG = (250 * nightQ8) >> 8;
    const int nlB = (241 * nightQ8) >> 8;
    const int cR = (218 * dayQ8) >> 8;
    const int cG = (211 * dayQ8) >> 8;
    const int cB = (201 * dayQ8) >> 8;

    int rr = ((dr8 * dlR) >> 8) + ((nr8 * nlR) >> 8) + ((cr8 * cR) >> 8);
    int gg = ((dg8 * dlG) >> 8) + ((ng8 * nlG) >> 8) + ((cg8 * cG) >> 8);
    int bb = ((db8 * dlB) >> 8) + ((nb8 * nlB) >> 8) + ((cb8 * cB) >> 8);
    if (rr > 255) rr = 255;
    if (gg > 255) gg = 255;
    if (bb > 255) bb = 255;

    if (veil) {
      const int32_t pxQ14 = mulQ(pxQ8, veil->invRadiusQ22, 16);
      const int64_t rho2Q28 =
          (int64_t)pxQ14 * pxQ14 + (int64_t)pyQ14 * pyQ14;
      if (rho2Q28 < kOneQ28) {
        const int32_t nzQ14 =
            (int32_t)isqrt32((uint32_t)(kOneQ28 - rho2Q28));
        const int32_t ndlQ14 = mulQ(pxQ14, veil->sunXQ14, 14) +
                               mulQ(pyQ14, veil->sunYQ14, 14) +
                               mulQ(nzQ14, veil->sunZQ14, 14);
        int32_t dayQ14 = mulQ(ndlQ14 + 3604, 34858, 14);
        if (dayQ14 > 0) {
          if (dayQ14 > kQ14) dayQ14 = kQ14;
          dayQ14 = smooth01Q14(dayQ14 >> 6);
          const int32_t tQ14 = kQ14 - nzQ14;
          const int32_t limb = mulQ(tQ14, tQ14, 14);
          const int32_t dens = mulQ(
              veil->baseQ14 +
                  mulQ(veil->strengthQ14,
                       mulQ(limb, 9830 + mulQ(6554, limb, 14), 14), 14),
              dayQ14, 14);
          rr += (95 * dens) >> 14;
          gg += (148 * dens) >> 14;
          bb += (235 * dens) >> 14;
          if (rr > 255) rr = 255;
          if (gg > 255) gg = 255;
          if (bb > 255) bb = 255;
        }
      }
      pxQ8 += 256;
    }

    const uint16_t pixel = (uint16_t)(((rr >> 3) << 11) |
                                      ((gg >> 2) << 5) | (bb >> 3));
    row[i] = sw ? swap16(pixel) : pixel;

    day16 += a.dr;
    night16 += a.dg;
    uu += a.du;
    vv += a.dv;
  }
}

DayNightEffect::DayNightEffect() {
  surfaceShader_.vertex = &surfaceVertexShader;
  surfaceShader_.span = &surfaceSpanShader;
  surfaceShader_.user = &uniforms_;

  surfaceMaterial_ = {};
  surfaceMaterial_.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
  surfaceMaterial_.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
  surfaceMaterial_.blendMode = g3::BlendMode::NONE;
  surfaceMaterial_.flags =
      g3::MaterialFlags::TEXTURE | g3::MaterialFlags::VERTEX_COLOR;
  surfaceMaterial_.shader = &surfaceShader_;
}

void DayNightEffect::configure(const g2::Texture *dayTexture,
                               const g2::Texture *nightTexture,
                               const g2::Texture *cloudTexture) {
  surfaceMaterial_.texture = dayTexture;
  uniforms_.dayPixels =
      dayTexture ? static_cast<const uint16_t *>(dayTexture->pixels) : nullptr;
  uniforms_.nightPixels =
      nightTexture ? static_cast<const uint16_t *>(nightTexture->pixels) : nullptr;
  uniforms_.cloudPixels =
      cloudTexture ? static_cast<const uint16_t *>(cloudTexture->pixels) : nullptr;
  if (dayTexture) {
    uniforms_.texW = dayTexture->width;
    uniforms_.texH = dayTexture->height;
  }
  configured_ = dayTexture != nullptr && nightTexture != nullptr;
  cloudConfigured_ = cloudTexture != nullptr;
  uniforms_.cloudEnabled = (cloudConfigured_ && cloudsEnabled_) ? 1 : 0;
}

void DayNightEffect::setCloudDrift(float rad) {
  // Equirectangular cloud map: rotating the sphere by rad around the polar
  // axis shifts u by rad / (2*pi) of the texture width.
  const float texels = rad * (512.0f / 6.28318530718f);
  uniforms_.cloudShiftQ8 = (int32_t)std::lround(-texels * 256.0f);
  uniforms_.cloudEnabled = (cloudConfigured_ && cloudsEnabled_) ? 1 : 0;
}

}  // namespace earth
