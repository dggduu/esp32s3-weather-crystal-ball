#ifndef APP_MODEL_BUILDER_HPP
#define APP_MODEL_BUILDER_HPP

// Shared helpers for hand-written diorama models. A model file only describes
// geometry: it owns fixed vertex/index buffers and submits them with the
// scene's standard materials. All generated primitives use outward normals
// and right-handed counter-clockwise (CCW) front-face winding.

#include <cmath>
#include <cstdlib>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

#include "model.hpp"

#include "shapoco/gfx2d/graphics2d.hpp"

namespace app {

// Allocate large model geometry buffers off internal SRAM (in PSRAM on ESP32)
// so models never starve Wi-Fi, DMA strip buffers or FreeRTOS task stacks.
inline void *modelAlloc(size_t bytes) {
#if defined(ESP_PLATFORM)
  void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p) return p;
#endif
  return std::malloc(bytes);
}

inline void modelFree(void *p) {
#if defined(ESP_PLATFORM)
  heap_caps_free(p);
#else
  std::free(p);
#endif
}

inline shapoco::gfx2d::Color modelColor(uint32_t rgb) {
  return 0xFF000000u | (rgb & 0xFFFFFFu);
}

inline shapoco::gfx2d::Color modelRgb(float r, float g, float b) {
  auto ch = [](float v) -> uint32_t {
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return (uint32_t)(v * 255.0f + 0.5f);
  };
  return 0xFF000000u | (ch(r) << 16) | (ch(g) << 8) | ch(b);
}

inline shapoco::gfx2d::Color lerpModelColor(shapoco::gfx2d::Color a,
                                            shapoco::gfx2d::Color b, float t) {
  if (t <= 0.0f) return a;
  if (t >= 1.0f) return b;
  auto mix = [&](int shift) -> uint32_t {
    const float ca = (float)((a >> shift) & 0xFFu);
    const float cb = (float)((b >> shift) & 0xFFu);
    return (uint32_t)(ca + (cb - ca) * t + 0.5f);
  };
  return 0xFF000000u | (mix(16) << 16) | (mix(8) << 8) | mix(0);
}

// Builds indexed flat-shaded or smooth-normal geometry into fixed buffers.
struct MeshBuf {
  g3::Vertex *v;
  uint16_t *ix;
  int nv = 0, ni = 0;
  int maxV = 0, maxI = 0;

  void quad(const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
            const g3::vec3f &p3, const g3::vec3f &n, shapoco::gfx2d::Color c) {
    if (nv + 4 > maxV || ni + 6 > maxI) return;
    const uint16_t b = (uint16_t)nv;
    const g3::vec3f ps[4] = {p0, p1, p2, p3};
    for (int i = 0; i < 4; i++) v[nv++] = g3::Vertex{ps[i], n, {0.0f, 0.0f}, c};
    const uint16_t ii[6] = {b, (uint16_t)(b + 1), (uint16_t)(b + 2),
                            b, (uint16_t)(b + 2), (uint16_t)(b + 3)};
    for (int i = 0; i < 6; i++) ix[ni++] = ii[i];
  }

  // Quad with a normal per vertex (smooth shading across the face).
  void quadN(const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
             const g3::vec3f &p3, const g3::vec3f &n0, const g3::vec3f &n1,
             const g3::vec3f &n2, const g3::vec3f &n3, shapoco::gfx2d::Color c) {
    if (nv + 4 > maxV || ni + 6 > maxI) return;
    const uint16_t b = (uint16_t)nv;
    v[nv++] = g3::Vertex{p0, n0, {0.0f, 0.0f}, c};
    v[nv++] = g3::Vertex{p1, n1, {0.0f, 0.0f}, c};
    v[nv++] = g3::Vertex{p2, n2, {0.0f, 0.0f}, c};
    v[nv++] = g3::Vertex{p3, n3, {0.0f, 0.0f}, c};
    const uint16_t ii[6] = {b, (uint16_t)(b + 1), (uint16_t)(b + 2),
                            b, (uint16_t)(b + 2), (uint16_t)(b + 3)};
    for (int i = 0; i < 6; i++) ix[ni++] = ii[i];
  }

  void tri(const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
           const g3::vec3f &n, shapoco::gfx2d::Color c) {
    if (nv + 3 > maxV || ni + 3 > maxI) return;
    const uint16_t b = (uint16_t)nv;
    v[nv++] = g3::Vertex{p0, n, {0.0f, 0.0f}, c};
    v[nv++] = g3::Vertex{p1, n, {0.0f, 0.0f}, c};
    v[nv++] = g3::Vertex{p2, n, {0.0f, 0.0f}, c};
    ix[ni++] = b;
    ix[ni++] = (uint16_t)(b + 1);
    ix[ni++] = (uint16_t)(b + 2);
  }

  // Flat-shaded triangle whose outward normal is computed from CCW winding.
  void triAuto(const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
               shapoco::gfx2d::Color c) {
    const g3::vec3f e1 = p1 - p0;
    const g3::vec3f e2 = p2 - p0;
    const g3::vec3f cr = g3::cross(e1, e2);
    const float len2 = cr.x * cr.x + cr.y * cr.y + cr.z * cr.z;
    if (len2 < 1e-12f) return;
    tri(p0, p1, p2, cr * (1.0f / std::sqrt(len2)), c);
  }

  // Flat-shaded quad whose outward normal is computed from CCW winding.
  void quadAuto(const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
                const g3::vec3f &p3, shapoco::gfx2d::Color c) {
    const g3::vec3f e1 = p1 - p0;
    const g3::vec3f e2 = p2 - p0;
    const g3::vec3f cr = g3::cross(e1, e2);
    const float len2 = cr.x * cr.x + cr.y * cr.y + cr.z * cr.z;
    if (len2 < 1e-12f) return;
    quad(p0, p1, p2, p3, cr * (1.0f / std::sqrt(len2)), c);
  }

  // Vertical wall quad with an explicit outward normal and winding.
  // axis 0: face normal +/-Z (u is X); axis 1: face normal +/-X (u is Z).
  void wallQuad(int axis, float coord, float u0, float u1, float y0, float y1,
                float nSign, shapoco::gfx2d::Color c) {
    if (axis == 0) {
      const g3::vec3f n = {0.0f, 0.0f, nSign};
      if (nSign > 0) {
        quad({u0, y0, coord}, {u1, y0, coord}, {u1, y1, coord}, {u0, y1, coord}, n, c);
      } else {
        quad({u1, y0, coord}, {u0, y0, coord}, {u0, y1, coord}, {u1, y1, coord}, n, c);
      }
    } else {
      const g3::vec3f n = {nSign, 0.0f, 0.0f};
      if (nSign > 0) {
        quad({coord, y0, u1}, {coord, y0, u0}, {coord, y1, u0}, {coord, y1, u1}, n, c);
      } else {
        quad({coord, y0, u0}, {coord, y0, u1}, {coord, y1, u1}, {coord, y1, u0}, n, c);
      }
    }
  }

  // Warm window with dark mullions on a wall plane.
  void window(int axis, float wallCoord, float centerU, float halfU, float y0, float y1,
              float nSign) {
    const float out = wallCoord + nSign * 0.004f;
    const float in = out + nSign * 0.0015f;
    wallQuad(axis, out, centerU - halfU, centerU + halfU, y0, y1, nSign, modelColor(0xffd98a));
    const float bar = 0.007f, midY = (y0 + y1) * 0.5f;
    wallQuad(axis, in, centerU - bar, centerU + bar, y0, y1, nSign, modelColor(0x2b1a12));
    wallQuad(axis, in, centerU - halfU, centerU + halfU, midY - bar, midY + bar, nSign,
             modelColor(0x2b1a12));
  }

  // Watertight tapered limb (trunk, branch, root) connecting p0 (radius r0) to
  // p1 (radius r1) with outward CCW normals and optional closed end caps.
  void taperedLimb(const g3::vec3f &p0, float r0, const g3::vec3f &p1, float r1,
                   int segs, shapoco::gfx2d::Color c, bool capStart = true,
                   bool capEnd = true) {
    if (segs < 3) segs = 3;
    const g3::vec3f axis = p1 - p0;
    const float len = std::sqrt(axis.x * axis.x + axis.y * axis.y + axis.z * axis.z);
    if (len < 1e-5f) return;
    const g3::vec3f dir = axis * (1.0f / len);
    // Build orthonormal basis (u, dir, w) where u x dir = w.
    const g3::vec3f ref = std::fabs(dir.y) < 0.9f ? g3::vec3f{0.0f, 1.0f, 0.0f}
                                                  : g3::vec3f{1.0f, 0.0f, 0.0f};
    const g3::vec3f w = g3::normalize(g3::cross(ref, dir));
    const g3::vec3f u = g3::normalize(g3::cross(dir, w));
    constexpr float kTwoPi = 6.283185307179586f;
    for (int i = 0; i < segs; i++) {
      const float a0 = kTwoPi * (float)i / (float)segs;
      const float a1 = kTwoPi * (float)(i + 1) / (float)segs;
      const g3::vec3f d0 = u * std::cos(a0) + w * std::sin(a0);
      const g3::vec3f d1 = u * std::cos(a1) + w * std::sin(a1);
      const g3::vec3f b0 = p0 + d0 * r0;
      const g3::vec3f b1 = p0 + d1 * r0;
      const g3::vec3f t0 = p1 + d0 * r1;
      const g3::vec3f t1 = p1 + d1 * r1;
      // Side quad: as angle increases from a0 to a1 around +dir,
      // (t0 - b0) x (b1 - b0) points outward.
      quadAuto(b0, t0, t1, b1, c);
      if (capStart && r0 > 1e-4f) triAuto(p0, b0, b1, c);
      if (capEnd && r1 > 1e-4f) triAuto(p1, t1, t0, c);
    }
  }

  // Watertight low-poly ellipsoid puff (foliage canopy, snow cushion, bush)
  // with flat-shaded outward CCW triangles for crisp cel-shaded shading.
  void facetedEllipsoid(const g3::vec3f &center, const g3::vec3f &radii, int segU,
                        int segV, shapoco::gfx2d::Color c, float flattenBottom = 0.0f) {
    if (segU < 4) segU = 4;
    if (segV < 2) segV = 2;
    constexpr float kPi = 3.141592653589793f;
    constexpr float kTwoPi = 6.283185307179586f;
    auto pt = [&](int iu, int iv) -> g3::vec3f {
      const float phi = kPi * (float)iv / (float)segV;  // 0 at +Y, pi at -Y
      const float th = kTwoPi * (float)(iu % segU) / (float)segU;
      const float sp = std::sin(phi);
      float py = std::cos(phi);
      if (flattenBottom > 0.0f && py < 0.0f) {
        py *= (1.0f - flattenBottom);
      }
      return {center.x + radii.x * sp * std::cos(th),
              center.y + radii.y * py,
              center.z + radii.z * sp * std::sin(th)};
    };
    for (int iv = 0; iv < segV; iv++) {
      for (int iu = 0; iu < segU; iu++) {
        const g3::vec3f p00 = pt(iu, iv);
        const g3::vec3f p10 = pt(iu + 1, iv);
        const g3::vec3f p01 = pt(iu, iv + 1);
        const g3::vec3f p11 = pt(iu + 1, iv + 1);
        if (iv == 0) {
          triAuto(p00, p11, p01, c);
        } else if (iv == segV - 1) {
          triAuto(p00, p10, p11, c);
        } else {
          quadAuto(p00, p10, p11, p01, c);
        }
      }
    }
  }
};

inline void submitPrimitive(g3::Graphics3D &r, const g3::VertexBuffer &vb,
                            const uint16_t *idx, int count) {
  if (!idx || count <= 0) return;
  const g3::Primitive prim = {g3::PrimitiveType::TRIANGLES, 0, (uint16_t)count, &vb, idx,
                              nullptr};
  r.putPrimitive(prim);
}

}  // namespace app

#endif
