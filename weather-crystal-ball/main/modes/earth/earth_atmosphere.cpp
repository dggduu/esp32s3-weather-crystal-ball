#include "earth_atmosphere.hpp"

#include <cmath>

namespace earth {

namespace {

// ---------------------------------------------------------------------------
// Fixed-point helpers (Q8 pixels, Q12/Q14 factors). The RGB565 fast paths
// below are pure integer maths: no float sqrt, no float->int conversions.
// ESP32-S3 has no hardware sqrt and float<->int conversions are costly in a
// per-pixel loop, so the shaders run on Q8/Q12/Q14 fixed point with an
// integer isqrt and a smoothstep LUT instead.
// ---------------------------------------------------------------------------

constexpr int32_t kQ12 = 1 << 12;  // 4096
constexpr int32_t kQ14 = 1 << 14;  // 16384

inline int32_t mulQ(int32_t a, int32_t b, int shift) {
  return static_cast<int32_t>((static_cast<int64_t>(a) * b) >> shift);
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

// smoothstep(0, 1, x) for x in [0,1], index in Q8 steps (0..256), value in Q14.
struct Smooth01Lut {
  int32_t v[257];
  constexpr Smooth01Lut() : v{} {
    for (int i = 0; i <= 256; ++i) {
      const float t = static_cast<float>(i) / 256.0f;
      v[i] = static_cast<int32_t>(t * t * (3.0f - 2.0f * t) * static_cast<float>(kQ14) + 0.5f);
    }
  }
};
constexpr Smooth01Lut kSmooth01Lut{};

inline int32_t smooth01Q14(int32_t xQ8Index) {
  if (xQ8Index <= 0) return 0;
  if (xQ8Index >= 256) return kQ14;
  return kSmooth01Lut.v[xQ8Index];
}

// Additive RGB565 write: saturating add of an 8-bit RGB contribution.
inline void addRgb565i(uint16_t &p, int32_t r, int32_t g, int32_t b) {
  uint32_t r5 = (p >> 11) + (static_cast<uint32_t>(r * 31 + 127) >> 8);
  uint32_t g6 = ((p >> 5) & 63u) + (static_cast<uint32_t>(g * 63 + 127) >> 8);
  uint32_t b5 = (p & 31u) + (static_cast<uint32_t>(b * 31 + 127) >> 8);
  if (r5 > 31u) r5 = 31u;
  if (g6 > 63u) g6 = 63u;
  if (b5 > 31u) b5 = 31u;
  p = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
}

inline void addRgb565(uint16_t &p, float r, float g, float b) {
  if (r > 255.0f) r = 255.0f;
  if (g > 255.0f) g = 255.0f;
  if (b > 255.0f) b = 255.0f;
  uint32_t r5 = p >> 11;
  uint32_t g6 = (p >> 5) & 63u;
  uint32_t b5 = p & 31u;
  r5 += static_cast<uint32_t>(r * (31.0f / 255.0f) + 0.5f);
  g6 += static_cast<uint32_t>(g * (63.0f / 255.0f) + 0.5f);
  b5 += static_cast<uint32_t>(b * (31.0f / 255.0f) + 0.5f);
  if (r5 > 31u) r5 = 31u;
  if (g6 > 63u) g6 = 63u;
  if (b5 > 31u) b5 = 31u;
  p = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
}

inline void addGeneric(const g3::SpanArgs &a, int i, float r, float g, float b) {
  const g2::Color c = g3::readPixel(a, i);
  const g2::Color out = g2::makeColor(g2::colorR(c) + static_cast<int>(r + 0.5f),
                                      g2::colorG(c) + static_cast<int>(g + 0.5f),
                                      g2::colorB(c) + static_cast<int>(b + 0.5f));
  g3::writePixel(a, i, out);
}

// Outer halo pass: soft radial falloff + tight bright rim outside the globe,
// brighter on the side of the limb that faces the sun.
//
// RGB565 fast path: pure integer (Q8 pixel coords, Q12 factors). The radius is
// obtained with an integer isqrt of r^2 (kept in Q16), the radial falloff
// powers are Q12 multiplies and the sun factor comes from the smoothstep LUT.
void haloSpanShader(const g3::SpanShaderContext &, g3::SpanArgs &a) {
  if (a.n <= 0) return;
  const detail::AtmosphereHaloUniforms &u = *static_cast<const detail::AtmosphereHaloUniforms *>(a.user);
  const float invRange = 1.0f / (u.outerR - u.innerR);
  const bool hasSun = (u.sunX != 0.0f || u.sunY != 0.0f);
  const float py = static_cast<float>(a.screenY) + 0.5f - u.cy;

  if (a.format == g2::PixelFormat::RGB565 || a.format == g2::PixelFormat::RGB565_SWAPPED) {
    const bool sw = a.format == g2::PixelFormat::RGB565_SWAPPED;
    uint16_t *row = static_cast<uint16_t *>(a.row) + a.x;
    const int32_t pyQ8 = ((static_cast<int32_t>(a.screenY) << 8) + 128) - u.cyQ8;
    const int32_t py2Q16 = static_cast<uint32_t>(pyQ8 * pyQ8);
    int32_t pxQ8 = ((static_cast<int32_t>(a.screenX) << 8) + 128) - u.cxQ8;
    const int32_t sunFactorNoSun = 2867;  // 0.70 in Q12

    for (int i = 0; i < a.n; ++i, pxQ8 += 256) {
      // Guard the Q16 squared-radius range (halo radius stays far below this).
      const int32_t ax = pxQ8 < 0 ? -pxQ8 : pxQ8;
      if (ax > 45000) continue;
      const uint32_t r2Q16 = static_cast<uint32_t>(pxQ8 * pxQ8) + py2Q16;
      if (r2Q16 < u.innerR2Q16) continue;
      const int32_t rQ8 = static_cast<int32_t>(isqrt32(r2Q16));  // sqrt(Q16) -> Q8
      if (rQ8 >= u.outerRQ8) continue;

      int32_t tQ12 = ((rQ8 - u.innerRQ8) * u.invRangeQ12) >> 8;
      if (tQ12 < 0) tQ12 = 0;
      if (tQ12 > kQ12) tQ12 = kQ12;
      const int32_t invQ12 = kQ12 - tQ12;
      const int32_t inv2 = mulQ(invQ12, invQ12, 12);          // (1-t)^2
      const int32_t sqrtInvQ12 =
          static_cast<int32_t>(isqrt32(static_cast<uint32_t>(invQ12 << 12)));  // sqrt(Q24) -> Q12
      const int32_t fall = mulQ(inv2, sqrtInvQ12, 12);        // (1-t)^2.5
      const int32_t inv4 = mulQ(inv2, inv2, 12);              // (1-t)^4
      const int32_t rim = mulQ(mulQ(inv4, inv2, 12), invQ12, 12);  // (1-t)^7

      int32_t sunFactorQ12 = sunFactorNoSun;
      if (hasSun) {
        // d = (px,py) . sun / |(px,py)| in [-1, 1]
        const int32_t dotQ12 = ((pxQ8 * u.sunXQ12) + (pyQ8 * u.sunYQ12)) >> 8;
        const int32_t invRQ12 = 1048576 / (rQ8 > 0 ? rQ8 : 1);  // 4096/r
        int32_t dQ12 = mulQ(dotQ12, invRQ12, 12);
        if (dQ12 < -kQ12) dQ12 = -kQ12;
        if (dQ12 > kQ12) dQ12 = kQ12;
        int32_t sQ12 = mulQ(dQ12, 2048, 12) + 2048;  // d*0.5 + 0.5
        if (sQ12 < 0) sQ12 = 0;
        if (sQ12 > kQ12) sQ12 = kQ12;
        sunFactorQ12 = 1638 + mulQ(2458, kSmooth01Lut.v[sQ12 >> 4], 14);
      }

      const int32_t glow = mulQ(mulQ(fall, 3277, 12) + mulQ(rim, 2048, 12),
                                mulQ(sunFactorQ12, u.intensityQ12, 12), 12);
      const int32_t rimR = mulQ(72 << 12, rim, 12);
      const int32_t rimG = mulQ(74 << 12, rim, 12);
      const int32_t rimB = mulQ(14 << 12, rim, 12);
      const int32_t colR = mulQ((64 << 12) + rimR, glow, 12) >> 12;
      const int32_t colG = mulQ((130 << 12) + rimG, glow, 12) >> 12;
      const int32_t colB = mulQ((238 << 12) + rimB, glow, 12) >> 12;
      uint16_t cell = row[i];
      if (sw) cell = g2::bswap16(cell);
      addRgb565i(cell, colR, colG, colB);
      if (sw) cell = g2::bswap16(cell);
      row[i] = cell;
    }
    (void)invRange;
    (void)py;
    return;
  }

  for (int i = 0; i < a.n; ++i) {
    const float px = static_cast<float>(a.screenX + i) + 0.5f - u.cx;
    const float r = std::sqrt(px * px + py * py);
    if (r < u.innerR || r >= u.outerR) continue;
    const float t = (r - u.innerR) * invRange;
    const float inv = 1.0f - t;
    const float fall = inv * inv * std::sqrt(inv);
    const float rim = inv * inv * inv * inv * inv * inv * inv;
    const float glow = (fall * 0.80f + rim * 0.50f) * 0.70f * u.intensity;
    addGeneric(a, i, (64.0f + 72.0f * rim) * glow, (130.0f + 74.0f * rim) * glow,
               (238.0f + 14.0f * rim) * glow);
  }
}

// Surface veil pass: additive atmospheric haze over the globe itself.
//
// For each pixel inside the silhouette the view-space normal of the sphere is
//   n = (sx, sy, sqrt(1 - sx^2 - sy^2))
// where (sx, sy) are screen coordinates normalised by the silhouette radius
// (sy points up). The sunlit factor uses the same soft terminator as the
// surface / cloud vertex shaders, so the haze disappears on the night side and
// the city lights stay clear. Haze density grows towards the limb (nz -> 0),
// which softens the surface and blends the edge into the outer halo.
//
// RGB565 fast path: pure integer (Q14 factors, integer isqrt, smoothstep LUT).
void veilSpanShader(const g3::SpanShaderContext &, g3::SpanArgs &a) {
  if (a.n <= 0) return;
  const detail::AtmosphereVeilUniforms &u = *static_cast<const detail::AtmosphereVeilUniforms *>(a.user);
  const float invR = 1.0f / u.radius;
  const float py = -(static_cast<float>(a.screenY) + 0.5f - u.cy) * invR;

  if (a.format == g2::PixelFormat::RGB565 || a.format == g2::PixelFormat::RGB565_SWAPPED) {
    const bool sw = a.format == g2::PixelFormat::RGB565_SWAPPED;
    uint16_t *row = static_cast<uint16_t *>(a.row) + a.x;
    const int32_t pyQ8 = -(((static_cast<int32_t>(a.screenY) << 8) + 128) - u.cyQ8);
    const int32_t pyQ14 = mulQ(pyQ8, u.invRadiusQ22, 16);
    int32_t pxQ8 = ((static_cast<int32_t>(a.screenX) << 8) + 128) - u.cxQ8;
    constexpr int64_t kOneQ28 = 1ll << 28;

    for (int i = 0; i < a.n; ++i, pxQ8 += 256) {
      const int32_t pxQ14 = mulQ(pxQ8, u.invRadiusQ22, 16);  // normalised coord
      // rho^2 in Q28: raw Q14*Q14 product (no shift), 1.0 == 1 << 28.
      const int64_t rho2Q28 =
          static_cast<int64_t>(pxQ14) * pxQ14 + static_cast<int64_t>(pyQ14) * pyQ14;
      if (rho2Q28 >= kOneQ28) continue;
      const int32_t nzQ14 =
          static_cast<int32_t>(isqrt32(static_cast<uint32_t>(kOneQ28 - rho2Q28)));  // sqrt(Q28) -> Q14
      const int32_t ndlQ14 = mulQ(pxQ14, u.sunXQ14, 14) + mulQ(pyQ14, u.sunYQ14, 14) +
                             mulQ(nzQ14, u.sunZQ14, 14);
      // Same -0.22..0.25 soft terminator as the surface shaders.
      int32_t dayQ14 = mulQ(ndlQ14 + 3604, 34858, 14);
      if (dayQ14 <= 0) continue;
      if (dayQ14 > kQ14) dayQ14 = kQ14;
      dayQ14 = smooth01Q14(dayQ14 >> 6);

      const int32_t tQ14 = kQ14 - nzQ14;        // 0 at disc centre, 1 at limb
      const int32_t limb = mulQ(tQ14, tQ14, 14);
      const int32_t dens = mulQ(
          u.baseQ14 + mulQ(u.strengthQ14, mulQ(limb, 9830 + mulQ(6554, limb, 14), 14), 14),
          dayQ14, 14);
      const int32_t colR = (95 * dens) >> 14;
      const int32_t colG = (148 * dens) >> 14;
      const int32_t colB = (235 * dens) >> 14;
      uint16_t cell = row[i];
      if (sw) cell = g2::bswap16(cell);
      addRgb565i(cell, colR, colG, colB);
      if (sw) cell = g2::bswap16(cell);
      row[i] = cell;
    }
    (void)invR;
    (void)py;
    return;
  }

  for (int i = 0; i < a.n; ++i) {
    const float px = (static_cast<float>(a.screenX + i) + 0.5f - u.cx) * invR;
    const float rho2 = px * px + py * py;
    if (rho2 >= 1.0f) continue;
    const float nz = std::sqrt(1.0f - rho2);
    const float ndl = px * u.sunX + py * u.sunY + nz * u.sunZ;
    const float day = (0.22f + ndl) / 0.47f;  // same -0.22..0.25 soft terminator
    if (day <= 0.0f) continue;
    const float t = 1.0f - nz;
    const float limb = t * t;
    const float dens = (u.base + u.strength * limb * (0.60f + 0.40f * limb)) * day;
    addGeneric(a, i, 95.0f * dens, 148.0f * dens, 235.0f * dens);
  }
}

}  // namespace

AtmosphereEffect::AtmosphereEffect() = default;

void AtmosphereEffect::init(int screenWidth, int screenHeight) {
  haloUniforms_.cx = veilUniforms_.cx = static_cast<float>(screenWidth) * 0.5f;
  haloUniforms_.cy = veilUniforms_.cy = static_cast<float>(screenHeight) * 0.5f;

  const float h = kQuadHalfSize;
  vertices_[0] = {{-h, -h, 0.0f}, {0, 0, 1}, {0, 0}, g3::VERTEX_WHITE};
  vertices_[1] = {{h, -h, 0.0f}, {0, 0, 1}, {1, 0}, g3::VERTEX_WHITE};
  vertices_[2] = {{h, h, 0.0f}, {0, 0, 1}, {1, 1}, g3::VERTEX_WHITE};
  vertices_[3] = {{-h, h, 0.0f}, {0, 0, 1}, {0, 1}, g3::VERTEX_WHITE};

  vb_ = g3::VertexBuffer{};
  vb_.vertexCount = 4;
  vb_.vertices = vertices_.data();

  haloShader_.vertex = nullptr;
  haloShader_.span = &haloSpanShader;
  haloShader_.user = &haloUniforms_;
  haloShader_.flags = 0;

  veilShader_.vertex = nullptr;
  veilShader_.span = &veilSpanShader;
  veilShader_.user = &veilUniforms_;
  veilShader_.flags = 0;

  auto makeMaterial = [](const g3::Shader *shader) {
    g3::Material m{};
    m.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
    m.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
    m.texture = nullptr;
    m.blendMode = g3::BlendMode::ADD;
    m.flags = g3::MaterialFlags::DOUBLE_SIDED;
    m.shader = shader;
    return m;
  };
  haloMaterial_ = makeMaterial(&haloShader_);
  veilMaterial_ = makeMaterial(&veilShader_);

  primitive_ = {};
  primitive_.type = g3::PrimitiveType::TRIANGLES;
  primitive_.flags = 0;
  primitive_.indexCount = 6;
  primitive_.vertexBuffer = &vb_;
  primitive_.indices = indices_.data();
  primitive_.material = nullptr;

  initialized_ = true;
}

void AtmosphereEffect::update(float globeRadiusPx, const g3::vec3f &sunDirToSun) {
  if (!initialized_) return;
  // Outer halo.
  haloUniforms_.innerR = globeRadiusPx * 0.97f;
  haloUniforms_.outerR = globeRadiusPx * 1.26f + 4.0f;
  float sx = sunDirToSun.x;
  float sy = -sunDirToSun.y;  // screen Y grows downwards
  const float len = std::sqrt(sx * sx + sy * sy);
  if (len > 0.08f) {
    sx /= len;
    sy /= len;
  } else {
    sx = 0.0f;  // sun roughly along the view axis: uniform halo
    sy = 0.0f;
  }
  haloUniforms_.sunX = sx;
  haloUniforms_.sunY = sy;
  haloUniforms_.intensity = 0.95f;

  // Surface veil: view-space sun direction (+X right, +Y up, +Z to viewer).
  veilUniforms_.radius = globeRadiusPx;
  veilUniforms_.sunX = sunDirToSun.x;
  veilUniforms_.sunY = sunDirToSun.y;
  veilUniforms_.sunZ = sunDirToSun.z;
  veilUniforms_.strength = 0.95f;
  veilUniforms_.base = 0.16f;

  // Fixed-point copies for the RGB565 fast paths.
  const auto q = [](float v, int shift) -> int32_t {
    return static_cast<int32_t>(std::lround(v * static_cast<float>(1 << shift)));
  };
  haloUniforms_.cxQ8 = q(haloUniforms_.cx, 8);
  haloUniforms_.cyQ8 = q(haloUniforms_.cy, 8);
  haloUniforms_.innerRQ8 = q(haloUniforms_.innerR, 8);
  haloUniforms_.outerRQ8 = q(haloUniforms_.outerR, 8);
  haloUniforms_.innerR2Q16 = static_cast<uint32_t>(
      static_cast<int64_t>(haloUniforms_.innerRQ8) * haloUniforms_.innerRQ8);
  int32_t rangeQ8 = haloUniforms_.outerRQ8 - haloUniforms_.innerRQ8;
  if (rangeQ8 < 1) rangeQ8 = 1;
  haloUniforms_.invRangeQ12 = (kQ12 << 8) / rangeQ8;
  haloUniforms_.sunXQ12 = q(sx, 12);
  haloUniforms_.sunYQ12 = q(sy, 12);
  haloUniforms_.intensityQ12 = q(haloUniforms_.intensity, 12);

  veilUniforms_.cxQ8 = q(veilUniforms_.cx, 8);
  veilUniforms_.cyQ8 = q(veilUniforms_.cy, 8);
  const int32_t radiusQ8 = q(veilUniforms_.radius, 8);
  // 1/radius in Q22 (round to nearest): a plain Q14 value would carry ~0.2%
  // relative error, which the sqrt near the limb amplifies into visible haze
  // differences between the day-side edge and the float reference.
  veilUniforms_.invRadiusQ22 =
      static_cast<int32_t>(((1ll << 30) + radiusQ8 / 2) / (radiusQ8 > 0 ? radiusQ8 : 1));
  veilUniforms_.sunXQ14 = q(veilUniforms_.sunX, 14);
  veilUniforms_.sunYQ14 = q(veilUniforms_.sunY, 14);
  veilUniforms_.sunZQ14 = q(veilUniforms_.sunZ, 14);
  veilUniforms_.strengthQ14 = q(veilUniforms_.strength, 14);
  veilUniforms_.baseQ14 = q(veilUniforms_.base, 14);
}

}  // namespace earth
