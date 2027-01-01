#include "earth_atmosphere.hpp"

#include <cmath>

namespace earth {

namespace {

inline float smooth01(float t) {
  if (t <= 0.0f) return 0.0f;
  if (t >= 1.0f) return 1.0f;
  return t * t * (3.0f - 2.0f * t);
}

// Additive RGB565 write: saturating add of an 8-bit RGB contribution.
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
void haloSpanShader(const g3::SpanShaderContext &, g3::SpanArgs &a) {
  if (a.n <= 0) return;
  const detail::AtmosphereHaloUniforms &u = *static_cast<const detail::AtmosphereHaloUniforms *>(a.user);
  const float invRange = 1.0f / (u.outerR - u.innerR);
  const bool hasSun = (u.sunX != 0.0f || u.sunY != 0.0f);
  const float py = static_cast<float>(a.screenY) + 0.5f - u.cy;

  if (a.format == g2::PixelFormat::RGB565 || a.format == g2::PixelFormat::RGB565_SWAPPED) {
    const bool sw = a.format == g2::PixelFormat::RGB565_SWAPPED;
    uint16_t *row = static_cast<uint16_t *>(a.row) + a.x;
    for (int i = 0; i < a.n; ++i) {
      const float px = static_cast<float>(a.screenX + i) + 0.5f - u.cx;
      const float r2 = px * px + py * py;
      if (r2 < u.innerR * u.innerR) continue;
      const float r = std::sqrt(r2);
      if (r >= u.outerR) continue;

      const float t = (r - u.innerR) * invRange;
      const float inv = 1.0f - t;
      const float inv2 = inv * inv;
      const float fall = inv2 * std::sqrt(inv);  // (1 - t)^2.5: wide soft glow
      const float inv4 = inv2 * inv2;
      const float rim = inv4 * inv2 * inv;        // (1 - t)^7: thin bright limb

      float sunFactor = 0.70f;
      if (hasSun) {
        const float d = (px * u.sunX + py * u.sunY) / (r > 1e-3f ? r : 1.0f);
        sunFactor = 0.40f + 0.60f * smooth01(d * 0.5f + 0.5f);
      }

      const float glow = (fall * 0.80f + rim * 0.50f) * sunFactor * u.intensity;
      uint16_t cell = row[i];
      if (sw) cell = g2::bswap16(cell);
      addRgb565(cell, (64.0f + 72.0f * rim) * glow, (130.0f + 74.0f * rim) * glow,
                (238.0f + 14.0f * rim) * glow);
      if (sw) cell = g2::bswap16(cell);
      row[i] = cell;
    }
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
void veilSpanShader(const g3::SpanShaderContext &, g3::SpanArgs &a) {
  if (a.n <= 0) return;
  const detail::AtmosphereVeilUniforms &u = *static_cast<const detail::AtmosphereVeilUniforms *>(a.user);
  const float invR = 1.0f / u.radius;
  const float py = -(static_cast<float>(a.screenY) + 0.5f - u.cy) * invR;

  if (a.format == g2::PixelFormat::RGB565 || a.format == g2::PixelFormat::RGB565_SWAPPED) {
    const bool sw = a.format == g2::PixelFormat::RGB565_SWAPPED;
    uint16_t *row = static_cast<uint16_t *>(a.row) + a.x;
    for (int i = 0; i < a.n; ++i) {
      const float px = (static_cast<float>(a.screenX + i) + 0.5f - u.cx) * invR;
      const float rho2 = px * px + py * py;
      if (rho2 >= 1.0f) continue;
      const float nz = std::sqrt(1.0f - rho2);
      const float ndl = px * u.sunX + py * u.sunY + nz * u.sunZ;
      const float day = smooth01((ndl + 0.22f) / 0.47f);  // same -0.22..0.25 soft terminator
      if (day <= 0.0f) continue;

      const float t = 1.0f - nz;          // 0 at disc centre, 1 at the limb
      const float limb = t * t;           // concentrates the haze near the limb
      const float dens = (u.base + u.strength * limb * (0.60f + 0.40f * limb)) * day;
      uint16_t cell = row[i];
      if (sw) cell = g2::bswap16(cell);
      addRgb565(cell, 95.0f * dens, 148.0f * dens, 235.0f * dens);
      if (sw) cell = g2::bswap16(cell);
      row[i] = cell;
    }
    return;
  }

  for (int i = 0; i < a.n; ++i) {
    const float px = (static_cast<float>(a.screenX + i) + 0.5f - u.cx) * invR;
    const float rho2 = px * px + py * py;
    if (rho2 >= 1.0f) continue;
    const float nz = std::sqrt(1.0f - rho2);
    const float ndl = px * u.sunX + py * u.sunY + nz * u.sunZ;
    const float day = smooth01((ndl + 0.22f) / 0.47f);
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
}

}  // namespace earth
