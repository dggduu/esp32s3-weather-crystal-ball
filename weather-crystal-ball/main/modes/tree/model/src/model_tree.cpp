// A standalone big tree diorama model with four seasonal appearances
// (spring sakura blossoms, summer emerald canopy, autumn golden-crimson leaves,
// winter snow-capped bare branches) resting on a deep, solid, fully closed
// pedestal base (no floating sky island, no hollow bottom clipping).
//
// The tree also owns its own seasonal 3D particles (spring sakura petals,
// summer fireflies, autumn fallen leaves) emitted directly from its canopy.
// Geometry and particle pools are allocated via modelAlloc() (PSRAM on ESP32).

#include <cmath>
#include <cstdint>

#include "model_builder.hpp"
#include "model_tree.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

constexpr float kTwoPi = 6.283185307179586f;

// Vertical shift so the mound sits low and grounded inside the snow globe
// rather than floating like a sky island (dome center y=0.30, bottom y=-0.70).
constexpr float kBaseRimY = -0.14f;
constexpr float kBaseBottomY = -0.72f;
constexpr float kTreeY = -0.14f;

constexpr int kMaxBarkV = 520, kMaxBarkI = 640;
constexpr int kMaxBaseV = 360, kMaxBaseI = 440;
constexpr int kMaxCanopyV = 380, kMaxCanopyI = 400;
constexpr int kMaxTreeParticles = 48;

struct PuffSpec {
  g3::vec3f pos;
  g3::vec3f radii;
  float winterScaleY;
  float winterScaleXZ;
  float winterLiftY;
  uint32_t springRgb;
  uint32_t summerRgb;
  uint32_t autumnRgb;
  uint32_t winterRgb;
};

// 11 compact overlapping foliage puffs anchored around the upper limbs and crown.
// Local coordinates are shifted by kTreeY when emitted.
constexpr PuffSpec kPuffs[] = {
    // Crown center & top
    {{0.00f, 0.96f, 0.00f}, {0.28f, 0.20f, 0.27f}, 0.42f, 0.72f, 0.01f, 0xffd0e0, 0x3fa852, 0xf0b23a, 0xf4f8ff},
    {{0.07f, 1.04f, -0.05f}, {0.20f, 0.16f, 0.19f}, 0.44f, 0.68f, 0.00f, 0xffe4ee, 0x56c260, 0xf5cc58, 0xf8fbff},
    {{-0.14f, 0.89f, 0.11f}, {0.22f, 0.16f, 0.21f}, 0.40f, 0.70f, 0.01f, 0xffb2cc, 0x329248, 0xe0642c, 0xe8f1fc},
    // Front-right limb cluster
    {{0.33f, 0.76f, 0.20f}, {0.22f, 0.15f, 0.20f}, 0.38f, 0.72f, 0.02f, 0xffc6da, 0x43ae54, 0xeb922b, 0xf0f6ff},
    {{0.42f, 0.68f, 0.08f}, {0.16f, 0.12f, 0.16f}, 0.38f, 0.68f, 0.02f, 0xf692b6, 0x2d8040, 0xc7432a, 0xe2ecf8},
    // Front-left limb cluster
    {{-0.32f, 0.75f, 0.19f}, {0.22f, 0.15f, 0.21f}, 0.38f, 0.72f, 0.02f, 0xffd9e6, 0x48b556, 0xf0a635, 0xf2f7ff},
    {{-0.40f, 0.66f, 0.04f}, {0.16f, 0.12f, 0.16f}, 0.38f, 0.68f, 0.02f, 0xffb8d0, 0x2f8743, 0xd4522a, 0xe4eef9},
    // Right-back & left-back clusters
    {{0.31f, 0.79f, -0.20f}, {0.23f, 0.16f, 0.21f}, 0.38f, 0.70f, 0.02f, 0xffe0ec, 0x3b9f4e, 0xe68229, 0xedf4fe},
    {{-0.28f, 0.80f, -0.22f}, {0.22f, 0.16f, 0.21f}, 0.38f, 0.70f, 0.02f, 0xffc0d6, 0x3ca34f, 0xee9c30, 0xf0f6ff},
    // Inner lower accent (shrinks more in winter so the dark trunk stands out)
    {{0.06f, 0.67f, 0.17f}, {0.17f, 0.12f, 0.16f}, 0.28f, 0.48f, 0.03f, 0x8fd175, 0x266f38, 0xc94a28, 0xeaf2fc},
    // Back upper accent
    {{0.01f, 0.87f, -0.24f}, {0.20f, 0.15f, 0.19f}, 0.38f, 0.68f, 0.02f, 0xffd2e2, 0x4bb658, 0xf2c14e, 0xf4f8ff},
};
constexpr int kPuffCount = (int)(sizeof(kPuffs) / sizeof(kPuffs[0]));

// Scattered fallen petals (spring) / fallen leaves (autumn) on the mound.
struct GroundAccent {
  float x, z;
  float r, h;
  uint32_t springRgb;
  uint32_t autumnRgb;
};
constexpr GroundAccent kAccents[] = {
    {0.34f, 0.28f, 0.078f, 0.022f, 0xffc4d8, 0xe89b2d},
    {-0.38f, 0.24f, 0.084f, 0.022f, 0xffdae7, 0xd4562a},
    {0.44f, -0.20f, 0.072f, 0.020f, 0xf59ab9, 0xf2c14e},
    {-0.28f, -0.36f, 0.080f, 0.021f, 0xffcce0, 0xc7432a},
};
constexpr int kAccentCount = (int)(sizeof(kAccents) / sizeof(kAccents[0]));

constexpr float moundHeight(float r) {
  constexpr float kRimR = 0.96f;
  const float t = r / kRimR;
  if (t >= 1.0f) return kBaseRimY;
  const float u = 1.0f - t * t;
  return kBaseRimY + 0.13f * u * (0.65f + 0.35f * u);
}

inline Color blendSeasonRgb(uint32_t sp, uint32_t su, uint32_t au, uint32_t wi,
                            const float w[4]) {
  auto ch = [&](int shift) -> float {
    return (float)((sp >> shift) & 0xFFu) * w[0] +
           (float)((su >> shift) & 0xFFu) * w[1] +
           (float)((au >> shift) & 0xFFu) * w[2] +
           (float)((wi >> shift) & 0xFFu) * w[3];
  };
  return modelRgb(ch(16) / 255.0f, ch(8) / 255.0f, ch(0) / 255.0f);
}

struct TreeParticleState {
  g3::vec3f p = {};
  g3::vec3f v = {};
  float age = 0.0f;
  float life = 0.0f;
  float size = 0.011f;
  float phase = 0.0f;
  float freq = 1.0f;
  uint8_t kind = 0;     // 0: spring petal, 1: summer firefly, 2: autumn leaf
  uint8_t variant = 0;
  bool alive = false;
};

class TreeModelImpl : public Model {
 public:
  TreeModelImpl() {
    ensureAllocated();
    buildBarkMesh();
    const float defaultW[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    rebuildSeasonalMeshes(defaultW);
  }

  ~TreeModelImpl() override {
    modelFree(barkVerts_);
    modelFree(barkIdx_);
    modelFree(baseVerts_);
    modelFree(baseIdx_);
    modelFree(canopyVerts_);
    modelFree(canopyIdx_);
    modelFree(particles_);
  }

  const char *id() const override { return "tree"; }
  const char *title() const override { return "Four-season tree"; }

  // Standalone solid diorama: replaces default ground, pines, drifts, and
  // generic seasonal particles (the tree emits its own petals/leaves/fireflies).
  ModelFeatures features() const override {
    return ModelFeatures{
        /*usesSceneSky=*/true,
        /*usesSceneGround=*/false,
        /*usesSceneTrees=*/false,
        /*usesSceneDrifts=*/false,
        /*usesSceneSeasonParticles=*/false,
    };
  }

  void build(g3::Graphics3D &r, const ModelMaterials &m, ModelStage stage,
             const ModelContext &ctx) const override {
    if (stage != ModelStage::Lit || !m.lit) return;
    if (!barkVerts_ || !baseVerts_ || !canopyVerts_) return;

    float w[4] = {ctx.seasonWeight(ModelSeason::Spring),
                  ctx.seasonWeight(ModelSeason::Summer),
                  ctx.seasonWeight(ModelSeason::Autumn),
                  ctx.seasonWeight(ModelSeason::Winter)};
    const float sum = w[0] + w[1] + w[2] + w[3];
    if (sum > 1e-4f) {
      const float inv = 1.0f / sum;
      for (int i = 0; i < 4; i++) w[i] *= inv;
    } else {
      w[0] = w[1] = w[2] = 0.0f;
      w[3] = 1.0f;
    }

    float diff = 0.0f;
    for (int i = 0; i < 4; i++) diff += std::fabs(w[i] - lastW_[i]);
    if (diff > 0.004f) {
      rebuildSeasonalMeshes(w);
    }

    r.setMaterial(*m.lit);
    submitPrimitive(r, baseVB_, baseIdx_, baseIC_);
    submitPrimitive(r, barkVB_, barkIdx_, barkIC_);
    submitPrimitive(r, canopyVB_, canopyIdx_, canopyIC_);
  }

  void updateParticles(float dt, const ModelContext &ctx,
                       const g3::vec3f &wind,
                       const g3::vec3f &shakeAccel) override {
    if (!particles_) return;
    const float step = dt > 0.0f ? (dt > 0.1f ? 0.1f : dt) : 0.0f;
    const float sp = ctx.seasonWeight(ModelSeason::Spring);
    const float su = ctx.seasonWeight(ModelSeason::Summer);
    const float au = ctx.seasonWeight(ModelSeason::Autumn);

    // Continuous emission rate driven by active season:
    //   Spring: generous falling sakura petals from the canopy
    //   Summer: gentle glowing fireflies / pollen drifting around the crown
    //   Autumn: steady falling golden/crimson leaves
    //   Winter: 0 (scene snowfall owns the air)
    const float emitRate = sp * 11.0f + su * 3.5f + au * 12.0f;
    if (emitRate > 0.05f && step > 0.0f) {
      emitAccum_ += emitRate * step;
      while (emitAccum_ >= 1.0f) {
        emitAccum_ -= 1.0f;
        int slot = -1;
        for (int i = 0; i < kMaxTreeParticles; i++) {
          if (!particles_[i].alive) {
            slot = i;
            break;
          }
        }
        if (slot < 0) break;
        uint8_t kind = 0;
        if (au >= sp && au >= su) {
          kind = 2;
        } else if (su > sp && su > au) {
          kind = 1;
        }
        spawnParticle(particles_[slot], kind);
      }
    }

    const float drag = 1.4f;
    const float kvel = step > 0.0f ? 1.0f - std::exp(-drag * step) : 0.0f;
    const g3::vec3f sa = shakeAccel * step;

    for (int i = 0; i < kMaxTreeParticles; i++) {
      TreeParticleState &q = particles_[i];
      if (!q.alive || step <= 0.0f) continue;
      q.age += step;
      if (q.age >= q.life) {
        q.alive = false;
        continue;
      }

      const float t = ctx.time * q.freq + q.phase;
      float tvx = wind.x * 1.4f + std::sin(t) * (q.kind == 1 ? 0.08f : 0.06f);
      float tvz = wind.z * 1.4f + std::cos(t * 0.83f + q.phase) * (q.kind == 1 ? 0.08f : 0.05f);
      float tvy = q.kind == 1 ? (std::sin(t * 1.3f) * 0.035f)
                              : (q.kind == 0 ? -0.085f : -0.115f);

      q.v.x += (tvx - q.v.x) * kvel;
      q.v.y += (tvy - q.v.y) * kvel;
      q.v.z += (tvz - q.v.z) * kvel;
      q.v = q.v + sa;
      const float s2 = q.v.x * q.v.x + q.v.y * q.v.y + q.v.z * q.v.z;
      if (s2 > 9.0f) q.v = q.v * (3.0f / std::sqrt(s2));

      q.p = q.p + q.v * step;

      // Kill cleanly when landing on the mound.
      const float r = std::sqrt(q.p.x * q.p.x + q.p.z * q.p.z);
      if (q.p.y < moundHeight(r) + 0.01f) {
        q.alive = false;
        continue;
      }
      // Keep inside the glass dome sphere (center y=0.30, r=0.98).
      const float dy = q.p.y - 0.30f;
      if (q.p.x * q.p.x + dy * dy + q.p.z * q.p.z > 0.98f * 0.98f) {
        q.alive = false;
      }
    }
  }

  int getParticles(ModelParticle *out, int maxCount) const override {
    if (!particles_ || !out || maxCount <= 0) return 0;
    int n = 0;
    for (int i = 0; i < kMaxTreeParticles && n < maxCount; i++) {
      const TreeParticleState &q = particles_[i];
      if (!q.alive) continue;
      const float u = q.age / q.life;
      const float fadeIn = u < 0.15f ? (u / 0.15f) : 1.0f;
      const float fadeOut = u > 0.80f ? ((1.0f - u) / 0.20f) : 1.0f;
      float alpha = fadeIn * fadeOut;
      if (q.kind == 1) {
        // Gentle firefly pulse
        alpha *= 0.45f + 0.55f * (0.5f + 0.5f * std::sin(q.age * 4.5f + q.phase));
      }
      const uint32_t a = (uint32_t)(alpha * 255.0f + 0.5f) & 0xFFu;
      if (a <= 4) continue;
      uint32_t rgb = 0xFFFFFFu;
      if (q.kind == 0) {
        // Spring sakura petals
        switch (q.variant % 3) {
          case 0: rgb = 0xffbed2u; break;
          case 1: rgb = 0xffe4eeu; break;
          default: rgb = 0xf6a2c0u; break;
        }
      } else if (q.kind == 1) {
        // Summer fireflies / warm pollen
        rgb = (q.variant & 1) ? 0xffe88au : 0xc8ff88u;
      } else {
        // Autumn fallen leaves
        switch (q.variant % 4) {
          case 0: rgb = 0xe69632u; break;
          case 1: rgb = 0xc85528u; break;
          case 2: rgb = 0xd8b446u; break;
          default: rgb = 0x9e5b2cu; break;
        }
      }
      out[n++] = ModelParticle{q.p, q.size, (a << 24) | rgb};
    }
    return n;
  }

  int ventCount() const override { return 0; }

 private:
  float rnd() {
    uint32_t x = rng_;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_ = x;
    return (float)(x >> 8) * (1.0f / 16777216.0f);
  }

  void spawnParticle(TreeParticleState &q, uint8_t kind) {
    // Emit from a randomly selected canopy puff so particles fall off the tree!
    const PuffSpec &pf = kPuffs[(int)(rnd() * (float)kPuffCount) % kPuffCount];
    const float ang = rnd() * kTwoPi;
    const float rr = std::sqrt(rnd());
    q.p = {pf.pos.x + std::cos(ang) * pf.radii.x * rr,
           pf.pos.y + kTreeY + (rnd() - 0.35f) * pf.radii.y,
           pf.pos.z + std::sin(ang) * pf.radii.z * rr};
    q.v = {(rnd() - 0.5f) * 0.04f, kind == 1 ? 0.01f : -0.05f, (rnd() - 0.5f) * 0.04f};
    q.age = 0.0f;
    q.life = kind == 1 ? (2.8f + rnd() * 2.5f) : (4.2f + rnd() * 3.8f);
    q.size = kind == 1 ? (0.008f + rnd() * 0.005f) : (0.011f + rnd() * 0.006f);
    q.phase = rnd() * kTwoPi;
    q.freq = 0.7f + rnd() * 1.3f;
    q.kind = kind;
    q.variant = (uint8_t)(rnd() * 4.0f);
    q.alive = true;
  }

  void ensureAllocated() {
    barkVerts_ = (g3::Vertex *)modelAlloc(sizeof(g3::Vertex) * kMaxBarkV);
    barkIdx_ = (uint16_t *)modelAlloc(sizeof(uint16_t) * kMaxBarkI);
    baseVerts_ = (g3::Vertex *)modelAlloc(sizeof(g3::Vertex) * kMaxBaseV);
    baseIdx_ = (uint16_t *)modelAlloc(sizeof(uint16_t) * kMaxBaseI);
    canopyVerts_ = (g3::Vertex *)modelAlloc(sizeof(g3::Vertex) * kMaxCanopyV);
    canopyIdx_ = (uint16_t *)modelAlloc(sizeof(uint16_t) * kMaxCanopyI);
    particles_ = (TreeParticleState *)modelAlloc(sizeof(TreeParticleState) * kMaxTreeParticles);
    if (particles_) {
      for (int i = 0; i < kMaxTreeParticles; i++) particles_[i] = TreeParticleState{};
    }
  }

  void buildBarkMesh() {
    if (!barkVerts_ || !barkIdx_) return;
    MeshBuf b{barkVerts_, barkIdx_, 0, 0, kMaxBarkV, kMaxBarkI};

    const Color barkDark = modelColor(0x4b3324);
    const Color barkMid = modelColor(0x5f4230);
    const Color barkLight = modelColor(0x6e4d37);
    auto v = [](float x, float y, float z) -> g3::vec3f { return {x, y + kTreeY, z}; };

    // Main trunk buried firmly inside the solid mound (starts at -0.02 + kTreeY).
    b.taperedLimb(v(0.00f, -0.02f, 0.00f), 0.145f, v(0.01f, 0.22f, 0.00f), 0.112f, 5, barkDark, true, false);
    b.taperedLimb(v(0.01f, 0.22f, 0.00f), 0.112f, v(-0.01f, 0.50f, 0.00f), 0.078f, 5, barkMid, false, true);
    b.taperedLimb(v(0.00f, 0.48f, 0.00f), 0.068f, v(0.02f, 0.80f, -0.02f), 0.034f, 4, barkLight, true, true);

    // 4 flared roots planted deep into the solid mound.
    for (int i = 0; i < 4; i++) {
      const float a = kTwoPi * (float)i / 4.0f + 0.35f;
      const float ca = std::cos(a), sa = std::sin(a);
      b.taperedLimb(v(ca * 0.06f, 0.14f, sa * 0.06f), 0.056f,
                    v(ca * 0.26f, 0.04f, sa * 0.26f), 0.026f, 4, barkDark, false, true);
    }

    // 4 primary spreading limbs.
    b.taperedLimb(v(0.00f, 0.44f, 0.01f), 0.056f, v(0.29f, 0.68f, 0.17f), 0.026f, 4, barkMid, false, true);
    b.taperedLimb(v(-0.01f, 0.45f, 0.01f), 0.056f, v(-0.29f, 0.67f, 0.16f), 0.026f, 4, barkMid, false, true);
    b.taperedLimb(v(0.01f, 0.47f, -0.01f), 0.052f, v(0.28f, 0.72f, -0.18f), 0.024f, 4, barkDark, false, true);
    b.taperedLimb(v(-0.01f, 0.48f, -0.01f), 0.052f, v(-0.26f, 0.73f, -0.20f), 0.024f, 4, barkDark, false, true);

    // 4 secondary forked sub-branches (give crisp winter silhouette).
    b.taperedLimb(v(0.19f, 0.60f, 0.12f), 0.026f, v(0.39f, 0.66f, 0.07f), 0.014f, 3, barkLight, false, true);
    b.taperedLimb(v(-0.20f, 0.60f, 0.11f), 0.026f, v(-0.38f, 0.64f, 0.03f), 0.014f, 3, barkLight, false, true);
    b.taperedLimb(v(0.19f, 0.63f, -0.12f), 0.024f, v(0.20f, 0.69f, -0.28f), 0.013f, 3, barkLight, false, true);
    b.taperedLimb(v(0.01f, 0.68f, -0.01f), 0.030f, v(-0.12f, 0.87f, 0.10f), 0.015f, 3, barkLight, false, true);

    // 2 small stones nestled near the roots for scale.
    b.facetedEllipsoid(v(0.25f, 0.102f, 0.16f), {0.072f, 0.050f, 0.058f}, 5, 2, modelColor(0x7c8490), 0.45f);
    b.facetedEllipsoid(v(-0.25f, 0.098f, -0.18f), {0.066f, 0.046f, 0.055f}, 5, 2, modelColor(0x6e7682), 0.45f);

    barkVC_ = b.nv;
    barkIC_ = b.ni;
    barkVB_ = g3::VertexBuffer{(uint16_t)barkVC_, barkVerts_};
  }

  void rebuildSeasonalMeshes(const float w[4]) const {
    if (!baseVerts_ || !baseIdx_ || !canopyVerts_ || !canopyIdx_) return;
    for (int i = 0; i < 4; i++) lastW_[i] = w[i];

    // 1. Deep, solid grounded base reaching all the way to the bottom of the
    //    glass dome (y = -0.14 down to -0.72), never looking like a floating island.
    {
      MeshBuf b{baseVerts_, baseIdx_, 0, 0, kMaxBaseV, kMaxBaseI};

      constexpr int kSegs = 12;
      const Color moundOuter = blendSeasonRgb(0x4f9442, 0x357a34, 0x9c7b38, 0xd4e2f4, w);
      const Color moundInner = blendSeasonRgb(0x63ad4e, 0x43913e, 0xb88636, 0xe8f1fc, w);
      const Color rimCol = blendSeasonRgb(0x526170, 0x465666, 0x62544b, 0x687d9c, w);
      const Color bodyCol = blendSeasonRgb(0x3a4757, 0x334052, 0x483d38, 0x445675, w);
      const Color bottomCol = blendSeasonRgb(0x283240, 0x242e3b, 0x332b28, 0x2f3e57, w);

      struct Ring {
        float r;
        float y;
      };
      constexpr Ring kTopRings[] = {
          {0.55f, moundHeight(0.55f)},
          {0.96f, kBaseRimY},
      };
      constexpr Ring kBotRings[] = {
          {0.96f, kBaseRimY},
          {0.94f, -0.44f},
          {0.82f, kBaseBottomY},
      };

      const g3::vec3f apex = {0.0f, moundHeight(0.0f), 0.0f};
      const g3::vec3f botCenter = {0.0f, kBaseBottomY, 0.0f};

      for (int i = 0; i < kSegs; i++) {
        const float a0 = kTwoPi * (float)i / (float)kSegs;
        const float a1 = kTwoPi * (float)(i + 1) / (float)kSegs;
        const float c0 = std::cos(a0), s0 = std::sin(a0);
        const float c1 = std::cos(a1), s1 = std::sin(a1);

        // Inner mound fan (CCW looking from +Y)
        const g3::vec3f p0 = {kTopRings[0].r * c0, kTopRings[0].y, kTopRings[0].r * s0};
        const g3::vec3f p1 = {kTopRings[0].r * c1, kTopRings[0].y, kTopRings[0].r * s1};
        b.triAuto(apex, p1, p0, moundInner);

        // Outer mound ring to rim
        const g3::vec3f r0 = {kTopRings[1].r * c0, kTopRings[1].y, kTopRings[1].r * s0};
        const g3::vec3f r1 = {kTopRings[1].r * c1, kTopRings[1].y, kTopRings[1].r * s1};
        b.quadAuto(p0, p1, r1, r0, moundOuter);

        // Solid grounded cylindrical pedestal wall reaching into the lower dome
        for (int k = 0; k < 2; k++) {
          const g3::vec3f u0 = {kBotRings[k].r * c0, kBotRings[k].y, kBotRings[k].r * s0};
          const g3::vec3f u1 = {kBotRings[k].r * c1, kBotRings[k].y, kBotRings[k].r * s1};
          const g3::vec3f d0 = {kBotRings[k + 1].r * c0, kBotRings[k + 1].y, kBotRings[k + 1].r * s0};
          const g3::vec3f d1 = {kBotRings[k + 1].r * c1, kBotRings[k + 1].y, kBotRings[k + 1].r * s1};
          b.quadAuto(d0, u0, u1, d1, k == 0 ? rimCol : bodyCol);
        }

        // Solid flat bottom cap (CCW looking from -Y)
        const g3::vec3f b0 = {kBotRings[2].r * c0, kBotRings[2].y, kBotRings[2].r * s0};
        const g3::vec3f b1 = {kBotRings[2].r * c1, kBotRings[2].y, kBotRings[2].r * s1};
        b.triAuto(botCenter, b0, b1, bottomCol);
      }

      // Fallen petals in spring / fallen leaves in autumn.
      const float accentVis = w[0] + w[2];
      if (accentVis > 0.08f) {
        const float auFrac = w[2] / accentVis;
        for (int i = 0; i < kAccentCount; i++) {
          const GroundAccent &a = kAccents[i];
          const float dist = std::sqrt(a.x * a.x + a.z * a.z);
          const float y = moundHeight(dist) - 0.002f;
          const Color c = lerpModelColor(modelColor(a.springRgb), modelColor(a.autumnRgb), auFrac);
          const float s = 0.45f + 0.55f * accentVis;
          b.facetedEllipsoid({a.x, y, a.z}, {a.r * s, a.h * s, a.r * s}, 4, 2, c, 0.55f);
        }
      }

      baseVC_ = b.nv;
      baseIC_ = b.ni;
      baseVB_ = g3::VertexBuffer{(uint16_t)baseVC_, baseVerts_};
    }

    // 2. Compact 5x2 faceted seasonal canopy puffs (10 tris each).
    {
      MeshBuf b{canopyVerts_, canopyIdx_, 0, 0, kMaxCanopyV, kMaxCanopyI};
      const float wi = w[3];
      for (int i = 0; i < kPuffCount; i++) {
        const PuffSpec &p = kPuffs[i];
        const float sxz = 1.0f + (p.winterScaleXZ - 1.0f) * wi;
        const float sy = 1.0f + (p.winterScaleY - 1.0f) * wi;
        const g3::vec3f radii = {p.radii.x * sxz, p.radii.y * sy, p.radii.z * sxz};
        const g3::vec3f center = {p.pos.x, p.pos.y + kTreeY + p.winterLiftY * wi, p.pos.z};
        const Color col =
            blendSeasonRgb(p.springRgb, p.summerRgb, p.autumnRgb, p.winterRgb, w);
        const float flat = 0.22f + 0.48f * wi;
        b.facetedEllipsoid(center, radii, 5, 2, col, flat);
      }
      canopyVC_ = b.nv;
      canopyIC_ = b.ni;
      canopyVB_ = g3::VertexBuffer{(uint16_t)canopyVC_, canopyVerts_};
    }
  }

  g3::Vertex *barkVerts_ = nullptr;
  uint16_t *barkIdx_ = nullptr;
  int barkVC_ = 0, barkIC_ = 0;
  g3::VertexBuffer barkVB_ = {};

  mutable g3::Vertex *baseVerts_ = nullptr;
  mutable uint16_t *baseIdx_ = nullptr;
  mutable int baseVC_ = 0, baseIC_ = 0;
  mutable g3::VertexBuffer baseVB_ = {};

  mutable g3::Vertex *canopyVerts_ = nullptr;
  mutable uint16_t *canopyIdx_ = nullptr;
  mutable int canopyVC_ = 0, canopyIC_ = 0;
  mutable g3::VertexBuffer canopyVB_ = {};

  TreeParticleState *particles_ = nullptr;
  float emitAccum_ = 0.0f;
  uint32_t rng_ = 0x73a4c91du;

  mutable float lastW_[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
};

}  // namespace

const Model *createTreeModel() {
  static TreeModelImpl model;
  return &model;
}

const ModelDescriptor &treeModelDescriptor() {
  static const ModelDescriptor desc = {"tree", "Four-season tree", &createTreeModel};
  return desc;
}

}  // namespace app
