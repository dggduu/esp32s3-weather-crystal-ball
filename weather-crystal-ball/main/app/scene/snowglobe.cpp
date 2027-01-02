#include "snowglobe.hpp"
#include "snow_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#include "app.hpp"
#include "model.hpp"
#include "toon_shader.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

constexpr float PI = 3.14159265358979f;

inline Color rgba(uint32_t rgb, int a) {
  return makeColor((int)((rgb >> 16) & 255), (int)((rgb >> 8) & 255), (int)(rgb & 255), a);
}
inline g3::colorf cf(float r, float g, float b) { return {r, g, b, 1.0f}; }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float ease(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

struct Scratch {
  uint8_t ops[64];
  float coords[256];
  vg::PathBuilder b{ops, 64, coords, 256};
};

void fillRadial(Graphics2D &g, vg::PathBuilder &b, float cx, float cy, float r,
                const vg::GradientStop *stops, int n) {
  const vg::Gradient grad = vg::radialGradient({cx, cy}, r, stops, n);
  g.setFillBrush(vg::gradientBrush(&grad));
  g.fillPath(b.path());
}

void strokeArc(Graphics2D &g, float cx, float cy, float r, float a0, float a1, float width,
               Color c) {
  Scratch s;
  s.b.arc(cx, cy, r, r, a0, a1);
  g.setStrokeBrush(vg::solidBrush(c));
  g.setStrokeStyle(vg::strokeStyle(width, vg::LineCap::ROUND, vg::LineJoin::ROUND));
  g.strokePath(s.b.path());
}

// The diorama, in world units (Y up, ground at y = 0, house front toward +Z).
constexpr float GROUND_R = 1.0f;

// Orbit camera base view from the front of the cottage. IMU orbit offsets
// (yaw +/-45 deg, pitch +/-30 deg from OrbitController) are applied around this
// base pose; no automatic sway.
// Portrait-friendly telephoto framing (narrower FOV + slightly further eye +
// tighter max elevation) prevents tall models from distorting at extreme angles.
constexpr float CAM_ELEV = 0.38f;
constexpr float CAM_ELEV_MIN = 0.14f;
constexpr float CAM_ELEV_MAX = 0.86f;
constexpr float CAM_DIST = 4.70f;
constexpr float CAM_FOV = 0.50f;
constexpr float CAM_ZNEAR = 0.10f;
// Far enough for the sky shell at infinity (SKY_D = 20 in buildSkyMesh; the
// shell's screen corners are < 23 units from the eye) and all scene geometry.
constexpr float CAM_ZFAR = 48.0f;
constexpr float TIME_FADE = 1.3f;
constexpr float SEASON_FADE = 4.5f;
constexpr g3::vec3f CAM_TARGET = {0.0f, 0.34f, 0.0f};

// Snow lives in a sphere inside the glass (center y, radius) above the ground.
constexpr float DOME_CY = 0.30f;
constexpr float DOME_R = 1.0f;
constexpr float FLOOR_Y = 0.02f;

// Shaking applies an acceleration (not a fixed animation) to every particle
// currently alive — snow, rain, petals/leaves and smoke. Harder shakes give a
// larger acceleration, so particles move faster, up to a capped speed.
constexpr float SHAKE_DECAY = 1.6f;        // acceleration decay rate, 1/s
constexpr float MAX_PARTICLE_SPEED = 3.2f; // speed cap in 3D units/s

// Particle lifetimes fade through their last seconds; forced removals (floor
// contact, weather easing out, seasonal fade) use the same fade so a particle
// never pops in or out of the picture.
constexpr float SNOW_FADE = 0.75f;
constexpr float RAIN_FADE = 0.30f;
constexpr float SEASON_PARTICLE_FADE = 0.45f;

inline void capSpeed(g3::vec3f &v, float maxS) {
  const float s2 = v.x * v.x + v.y * v.y + v.z * v.z;
  if (s2 > maxS * maxS) {
    v = v * (maxS / std::sqrt(s2));
  }
}


struct TreeSpec {
  float x, z, s;
};
constexpr TreeSpec TREES[] = {
    {-0.62f, -0.40f, 1.00f}, {-0.74f, -0.04f, 0.80f}, {0.62f, 0.30f, 0.95f},
    {0.56f, -0.44f, 1.08f},  {-0.14f, -0.66f, 0.82f},
};
constexpr int TREE_COUNT = sizeof(TREES) / sizeof(TREES[0]);

struct DriftSpec {
  float x, z, r, flat;
};
constexpr DriftSpec DRIFTS[] = {
    {-0.34f, 0.18f, 0.15f, 0.42f}, {0.35f, 0.15f, 0.13f, 0.40f},
    {0.28f, -0.34f, 0.14f, 0.44f}, {-0.25f, -0.35f, 0.12f, 0.40f},
    {0.10f, 0.34f, 0.11f, 0.36f},
};
constexpr int DRIFT_COUNT = sizeof(DRIFTS) / sizeof(DRIFTS[0]);

inline g3::colorf lerpCf(const g3::colorf &a, const g3::colorf &b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0f};
}
inline g3::vec3f lerpV3(const g3::vec3f &a, const g3::vec3f &b, float t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

TimeLook lerpLook(const TimeLook &a, const TimeLook &b, float t) {
  TimeLook r;
  r.skyTop = lerpCf(a.skyTop, b.skyTop, t);
  r.skyMid = lerpCf(a.skyMid, b.skyMid, t);
  r.skyHorizon = lerpCf(a.skyHorizon, b.skyHorizon, t);
  r.skyLow = lerpCf(a.skyLow, b.skyLow, t);
  r.ambient = lerpCf(a.ambient, b.ambient, t);
  r.sun = lerpCf(a.sun, b.sun, t);
  r.lightDir = g3::normalize(lerpV3(a.lightDir, b.lightDir, t));
  r.ground = lerpCf(a.ground, b.ground, t);
  r.base = lerpCf(a.base, b.base, t);
  r.snow = lerpCf(a.snow, b.snow, t);
  r.pine = lerpCf(a.pine, b.pine, t);
  r.trunk = lerpCf(a.trunk, b.trunk, t);
  r.wall = lerpCf(a.wall, b.wall, t);
  r.stone = lerpCf(a.stone, b.stone, t);
  r.brick = lerpCf(a.brick, b.brick, t);
  r.house = lerpCf(a.house, b.house, t);
  r.detail = lerpCf(a.detail, b.detail, t);
  r.cloud = lerpCf(a.cloud, b.cloud, t);
  r.cloudShade = lerpCf(a.cloudShade, b.cloudShade, t);
  r.celestial = lerpCf(a.celestial, b.celestial, t);
  r.celestialGlow = lerpCf(a.celestialGlow, b.celestialGlow, t);
  r.star = lerpCf(a.star, b.star, t);
  r.clear = lerpCf(a.clear, b.clear, t);
  r.starVis = a.starVis + (b.starVis - a.starVis) * t;
  r.celestialR = a.celestialR + (b.celestialR - a.celestialR) * t;
  r.moon = a.moon + (b.moon - a.moon) * t;
  return r;
}

TimeLook lookForSlot(int slot) {
  TimeLook l{};
  // Realistic palettes: cool blue dawn with a pale pink horizon, a natural
  // blue day, an amber/orange dusk and a deep blue night. Ambient + sun is
  // kept near 1 so lit colours hold their hue instead of clipping to white.
  if (slot == 0) {  // dawn: cool cyan-blue sky, pale pink sunrise
    l.skyTop = cf(0.20f, 0.36f, 0.62f);
    l.skyMid = cf(0.46f, 0.66f, 0.82f);
    l.skyHorizon = cf(0.96f, 0.78f, 0.70f);
    l.skyLow = cf(0.44f, 0.52f, 0.70f);
    l.ambient = cf(0.40f, 0.42f, 0.52f);
    l.sun = cf(0.68f, 0.55f, 0.46f);
    l.lightDir = g3::normalize({-0.70f, -0.34f, -0.62f});
    l.ground = cf(0.88f, 0.82f, 0.86f);
    l.base = cf(0.56f, 0.60f, 0.76f);
    l.snow = cf(0.92f, 0.86f, 0.88f);
    l.pine = cf(0.20f, 0.36f, 0.38f);
    l.trunk = cf(0.36f, 0.28f, 0.28f);
    l.wall = cf(0.88f, 0.74f, 0.68f);
    l.stone = cf(0.62f, 0.62f, 0.70f);
    l.brick = cf(0.74f, 0.56f, 0.52f);
    l.house = cf(0.93f, 0.90f, 0.90f);
    l.detail = cf(0.88f, 0.86f, 0.83f);
    l.cloud = cf(0.96f, 0.86f, 0.86f);
    l.cloudShade = cf(0.74f, 0.68f, 0.80f);
    l.celestial = cf(0.98f, 0.88f, 0.72f);
    l.celestialGlow = cf(0.96f, 0.68f, 0.60f);
    l.star = cf(0.95f, 0.92f, 0.86f);
    l.starVis = 0.18f;
    l.clear = cf(0.05f, 0.08f, 0.15f);
    l.celestialR = 0.24f;
  } else if (slot == 1) {  // day: natural blue sky, soft white snow
    l.skyTop = cf(0.20f, 0.50f, 0.82f);
    l.skyMid = cf(0.44f, 0.70f, 0.90f);
    l.skyHorizon = cf(0.80f, 0.90f, 0.95f);
    l.skyLow = cf(0.62f, 0.78f, 0.90f);
    l.ambient = cf(0.42f, 0.47f, 0.52f);
    l.sun = cf(0.68f, 0.64f, 0.55f);
    l.lightDir = g3::normalize({-0.35f, -0.78f, -0.52f});
    l.ground = cf(0.90f, 0.92f, 0.92f);
    l.base = cf(0.55f, 0.68f, 0.82f);
    l.snow = cf(0.88f, 0.90f, 0.92f);
    l.pine = cf(0.18f, 0.46f, 0.34f);
    l.trunk = cf(0.40f, 0.30f, 0.22f);
    l.wall = cf(0.90f, 0.82f, 0.68f);
    l.stone = cf(0.66f, 0.70f, 0.76f);
    l.brick = cf(0.78f, 0.54f, 0.46f);
    l.house = cf(0.90f, 0.91f, 0.92f);
    l.detail = cf(0.74f, 0.78f, 0.84f);
    l.cloud = cf(0.96f, 0.96f, 0.96f);
    l.cloudShade = cf(0.80f, 0.86f, 0.92f);
    l.celestial = cf(0.98f, 0.94f, 0.78f);
    l.celestialGlow = cf(0.96f, 0.88f, 0.68f);
    l.star = cf(0.95f, 0.93f, 0.88f);
    l.starVis = 0.0f;
    l.clear = cf(0.08f, 0.13f, 0.22f);
    l.celestialR = 0.22f;
  } else if (slot == 2) {  // dusk: amber and orange horizon, deep blue above
    l.skyTop = cf(0.20f, 0.26f, 0.50f);
    l.skyMid = cf(0.78f, 0.46f, 0.36f);
    l.skyHorizon = cf(0.98f, 0.68f, 0.30f);
    l.skyLow = cf(0.42f, 0.34f, 0.48f);
    l.ambient = cf(0.40f, 0.34f, 0.36f);
    l.sun = cf(0.66f, 0.52f, 0.38f);
    l.lightDir = g3::normalize({0.42f, -0.52f, -0.66f});
    l.ground = cf(0.90f, 0.78f, 0.68f);
    l.base = cf(0.64f, 0.50f, 0.58f);
    l.snow = cf(0.93f, 0.86f, 0.82f);
    l.pine = cf(0.18f, 0.32f, 0.32f);
    l.trunk = cf(0.38f, 0.26f, 0.22f);
    l.wall = cf(0.90f, 0.72f, 0.54f);
    l.stone = cf(0.66f, 0.54f, 0.60f);
    l.brick = cf(0.80f, 0.52f, 0.42f);
    l.house = cf(0.93f, 0.86f, 0.78f);
    l.detail = cf(0.92f, 0.88f, 0.80f);
    l.cloud = cf(0.94f, 0.72f, 0.62f);
    l.cloudShade = cf(0.66f, 0.48f, 0.58f);
    l.celestial = cf(0.98f, 0.80f, 0.50f);
    l.celestialGlow = cf(0.96f, 0.54f, 0.42f);
    l.star = cf(0.94f, 0.88f, 0.78f);
    l.starVis = 0.30f;
    l.clear = cf(0.08f, 0.05f, 0.13f);
    l.celestialR = 0.26f;
  } else {  // night: deep blue, crescent moon, stars and glowing windows
    l.skyTop = cf(0.02f, 0.06f, 0.20f);
    l.skyMid = cf(0.05f, 0.14f, 0.36f);
    l.skyHorizon = cf(0.10f, 0.24f, 0.48f);
    l.skyLow = cf(0.04f, 0.10f, 0.28f);
    l.ambient = cf(0.32f, 0.38f, 0.52f);
    l.sun = cf(0.56f, 0.62f, 0.78f);
    l.lightDir = g3::normalize({0.25f, -0.85f, -0.46f});
    l.ground = cf(0.46f, 0.54f, 0.72f);
    l.base = cf(0.24f, 0.32f, 0.50f);
    l.snow = cf(0.80f, 0.83f, 0.88f);
    l.pine = cf(0.12f, 0.26f, 0.32f);
    l.trunk = cf(0.22f, 0.22f, 0.28f);
    l.wall = cf(0.66f, 0.60f, 0.66f);
    l.stone = cf(0.38f, 0.42f, 0.54f);
    l.brick = cf(0.44f, 0.36f, 0.42f);
    l.house = cf(0.78f, 0.81f, 0.88f);
    l.detail = cf(0.84f, 0.86f, 0.90f);
    l.cloud = cf(0.30f, 0.38f, 0.56f);
    l.cloudShade = cf(0.20f, 0.27f, 0.42f);
    l.celestial = cf(0.90f, 0.92f, 0.96f);
    l.celestialGlow = cf(0.16f, 0.24f, 0.42f);
    l.star = cf(0.90f, 0.90f, 0.84f);
    l.starVis = 0.95f;
    l.clear = cf(0.02f, 0.03f, 0.08f);
    l.celestialR = 0.17f;
    l.moon = 1.0f;
  }
  return l;
}

inline g3::colorf desatCf(const g3::colorf &c, float sat) {
  const float l = 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b;
  return {l + (c.r - l) * sat, l + (c.g - l) * sat, l + (c.b - l) * sat, 1.0f};
}
inline g3::colorf scaleCf(const g3::colorf &c, float k) {
  return {c.r * k, c.g * k, c.b * k, 1.0f};
}

// Fog colour: the horizon colour without its hue, with a little of the upper
// sky so it stays cool blue at night and pale blue-grey by day. Fog scatters
// light: at night it is a little lighter than the dark sky, lit by the moon
// and the scene's own windows. Shared by weatherLook and the fog veil.
g3::colorf fogHazeColor(const TimeLook &t, float fog) {
  g3::colorf haze = desatCf(t.skyHorizon, 0.20f);
  haze = lerpCf(haze, t.skyMid, 0.18f);
  const float horizLum = 0.2126f * t.skyHorizon.r + 0.7152f * t.skyHorizon.g +
                         0.0722f * t.skyHorizon.b;
  const float fogLift = fog * clampf(0.55f - horizLum, 0.0f, 0.35f) * 1.2f;
  return lerpCf(haze, cf(0.46f, 0.50f, 0.58f), fogLift);
}

// Weather turns the time-of-day palette into overcast, rain or fog: the sky
// loses contrast and drifts to a desaturated haze, the direct sun is dimmed
// while the ambient light takes over, and the scene colours are washed out.
// All of it is done on a handful of colours, so changing weather costs no
// per-pixel work.
TimeLook weatherLook(const TimeLook &t, float cloud, float fog, float rain, float precip,
                     float flash) {
  cloud = clampf(cloud, 0.0f, 1.0f);
  fog = clampf(fog, 0.0f, 1.0f);
  rain = clampf(rain, 0.0f, 1.0f);
  precip = clampf(precip, 0.0f, 1.0f);
  const float overcast = clampf(cloud * 0.72f + rain * 0.28f, 0.0f, 1.0f);
  const g3::colorf haze = fogHazeColor(t, fog);

  TimeLook r = t;
  auto sky = [&](const g3::colorf &c, float fogK) {
    g3::colorf x = desatCf(c, 0.26f);
    x = lerpCf(c, x, overcast * 0.68f);
    return lerpCf(x, haze, fog * fogK);
  };
  r.skyTop = sky(t.skyTop, 0.35f);
  r.skyMid = sky(t.skyMid, 0.50f);
  r.skyHorizon = sky(t.skyHorizon, 0.70f);
  r.skyLow = sky(t.skyLow, 0.50f);
  // Overcast and fog flatten the vertical gradient.
  const float flat = clampf(overcast * 0.42f + fog * 0.22f, 0.0f, 0.65f);
  r.skyTop = lerpCf(r.skyTop, r.skyHorizon, flat * 0.50f);
  r.skyMid = lerpCf(r.skyMid, r.skyHorizon, flat * 0.34f);
  r.skyLow = lerpCf(r.skyLow, r.skyHorizon, flat * 0.34f);

  const float wash = clampf(overcast * 0.35f + fog * 0.70f, 0.0f, 0.90f);
  const float sat = clampf(1.0f - overcast * 0.50f - fog * 0.45f, 0.10f, 1.0f);
  auto mat = [&](const g3::colorf &c) {
    return lerpCf(desatCf(c, sat), haze, wash * 0.62f);
  };
  r.ground = mat(t.ground);
  r.base = mat(t.base);
  r.snow = mat(t.snow);
  r.pine = mat(t.pine);
  r.trunk = mat(t.trunk);
  r.wall = mat(t.wall);
  r.stone = mat(t.stone);
  r.brick = mat(t.brick);
  r.house = mat(t.house);
  r.detail = mat(t.detail);
  r.cloud = mat(t.cloud);
  r.cloudShade = mat(t.cloudShade);

  // Dim the direct light; the ambient (diffuse sky) light drops less, so an
  // overcast scene stays readable instead of just turning dark.
  const float sunDim = clampf(1.0f - overcast * 0.62f - fog * 0.22f - rain * 0.06f, 0.12f, 1.0f);
  const float ambDim = clampf(1.0f - overcast * 0.12f - fog * 0.04f, 0.55f, 1.0f);
  r.sun = scaleCf(desatCf(t.sun, 0.72f), sunDim);
  r.ambient = scaleCf(desatCf(t.ambient, 0.72f), ambDim);

  const float celestialFade = clampf(overcast * 0.85f + fog * 0.80f, 0.0f, 1.0f);
  r.celestial = lerpCf(t.celestial, haze, celestialFade);
  r.celestialGlow = lerpCf(t.celestialGlow, haze, celestialFade);
  r.starVis = t.starVis * (1.0f - 0.90f * cloud) * (1.0f - 0.85f * fog);

  // Rain and snow lower the exposure: the sky, clouds, ground and lights all
  // dim together, while the lit windows keep their warmth.
  const float dim = 1.0f - 0.25f * precip;
  r.skyTop = scaleCf(r.skyTop, dim);
  r.skyMid = scaleCf(r.skyMid, dim);
  r.skyHorizon = scaleCf(r.skyHorizon, dim);
  r.skyLow = scaleCf(r.skyLow, dim);
  r.cloud = scaleCf(r.cloud, dim);
  r.cloudShade = scaleCf(r.cloudShade, dim);
  r.star = scaleCf(r.star, dim);
  r.ground = scaleCf(r.ground, dim);
  r.sun = scaleCf(r.sun, dim);
  r.ambient = scaleCf(r.ambient, dim);
  r.celestial = scaleCf(r.celestial, dim);
  r.celestialGlow = scaleCf(r.celestialGlow, dim);

  if (flash > 0.0f) {
    const float k = clampf(flash, 0.0f, 1.0f) * 0.90f;
    const g3::colorf fc = cf(0.90f, 0.93f, 1.00f);
    r.skyTop = lerpCf(r.skyTop, fc, k * 0.65f);
    r.skyMid = lerpCf(r.skyMid, fc, k * 0.75f);
    r.skyHorizon = lerpCf(r.skyHorizon, fc, k * 0.85f);
    r.skyLow = lerpCf(r.skyLow, fc, k * 0.65f);
    r.ambient = lerpCf(r.ambient, cf(0.88f, 0.90f, 1.00f), k * 0.75f);
    r.sun = lerpCf(r.sun, cf(0.92f, 0.94f, 1.00f), k * 0.75f);
    r.snow = lerpCf(r.snow, cf(0.97f, 0.98f, 1.00f), k * 0.50f);
    r.ground = lerpCf(r.ground, cf(0.96f, 0.97f, 1.00f), k * 0.40f);
  }
  return r;
}

inline g3::colorf mulTint(const g3::colorf &c, const g3::colorf &t) {
  return {c.r * t.r, c.g * t.g, c.b * t.b, 1.0f};
}

// Season grading is applied after the time-of-day palette and before the
// weather, so rain/fog still wash the seasonal colours afterwards.
TimeLook seasonApply(const TimeLook &t, const SeasonLook &s) {
  TimeLook r = t;
  r.skyTop = mulTint(t.skyTop, s.skyTint);
  r.skyMid = mulTint(t.skyMid, s.skyTint);
  r.skyHorizon = mulTint(t.skyHorizon, s.skyTint);
  r.skyLow = mulTint(t.skyLow, s.skyTint);
  r.cloud = mulTint(t.cloud, s.skyTint);
  r.cloudShade = mulTint(t.cloudShade, s.skyTint);
  r.sun = mulTint(t.sun, s.lightTint);
  r.ambient = mulTint(t.ambient, s.lightTint);
  r.ground = mulTint(t.ground, s.groundTint);
  r.pine = mulTint(t.pine, s.foliageTint);
  return r;
}

g3::colorf skyColorAt(const TimeLook &lk, float ly) {
  const float horizon = -1.45f;
  if (ly >= horizon) {
    const float t = clampf((ly - horizon) / (0.95f - horizon), 0.0f, 1.0f);
    if (t < 0.5f) return lerpCf(lk.skyHorizon, lk.skyMid, t * 2.0f);
    return lerpCf(lk.skyMid, lk.skyTop, (t - 0.5f) * 2.0f);
  }
  const float t = clampf((horizon - ly) / 1.2f, 0.0f, 1.0f);
  return lerpCf(lk.skyHorizon, lk.skyLow, t);
}

}  // namespace

float SnowGlobe::rnd() {
  uint32_t x = rng_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_ = x;
  return (float)(x >> 8) * (1.0f / 16777216.0f);
}

int SnowGlobe::modelCount() const { return app::modelCount(); }

const char *SnowGlobe::modelId() const {
  const Model *m = modelAt(model_);
  return m ? m->id() : "none";
}

bool SnowGlobe::setModel(int index) {
  if (index < 0 || index >= modelCount()) return false;
  model_ = index;
  updateModelVent();
  return true;
}

void SnowGlobe::updateModelVent() {
  const Model *m = modelAt(model_);
  if (m && m->ventCount() > 0) {
    const SmokeVent v = m->vent(0);
    smokeVent_ = v.p;
    smokeRate_ = v.rate > 0.0f ? v.rate : 12.0f;
  } else {
    smokeVent_ = {0.16f, 0.79f, -0.06f};
    smokeRate_ = 0.0f;
  }
}

bool SnowGlobe::setModelByName(const char *nameOrIndex) {
  for (int i = 0; i < modelCount(); i++) {
    if (findModel(nameOrIndex) == modelAt(i)) return setModel(i);
  }
  return false;
}

const char *SnowGlobe::timeSlotName() const {
  static const char *kNames[TIME_COUNT] = {"dawn", "day", "dusk", "night"};
  return kNames[(timeSlot_ < 0 || timeSlot_ >= TIME_COUNT) ? 3 : timeSlot_];
}

void SnowGlobe::setTimeSlot(int index, bool instant) {
  index = ((index % TIME_COUNT) + TIME_COUNT) % TIME_COUNT;
  if (instant) {
    timeSlot_ = index;
    from_ = to_ = timeLook_ = lookForSlot(index);
    fadeT_ = 1.0f;
    look_ = weatherLook(seasonApply(timeLook_, seasonFx_), cloud_, fog_, rain_, precip_, flash_);
    if (ready_) applyLook(look_);
    return;
  }
  if (index == timeSlot_ && fadeT_ >= 1.0f) return;
  timeSlot_ = index;
  from_ = timeLook_;
  to_ = lookForSlot(index);
  fadeT_ = 0.0f;
}

void SnowGlobe::nextTimeSlot() { setTimeSlot((timeSlot_ + 1) % TIME_COUNT, false); }

bool SnowGlobe::setTimeSlotByName(const char *name) {
  if (!name) return false;
  if (!std::strcmp(name, "next")) {
    nextTimeSlot();
    return true;
  }
  const char *slots[TIME_COUNT] = {"dawn", "day", "dusk", "night"};
  for (int i = 0; i < TIME_COUNT; i++) {
    if (!std::strcmp(name, slots[i])) {
      setTimeSlot(i, false);
      return true;
    }
  }
  if (!std::strcmp(name, "morning") || !std::strcmp(name, "sunrise")) {
    setTimeSlot(0, false);
    return true;
  }
  if (!std::strcmp(name, "noon")) {
    setTimeSlot(1, false);
    return true;
  }
  if (!std::strcmp(name, "sunset") || !std::strcmp(name, "evening")) {
    setTimeSlot(2, false);
    return true;
  }
  if (!std::strcmp(name, "midnight")) {
    setTimeSlot(3, false);
    return true;
  }
  return false;
}

const char *SnowGlobe::seasonName() const { return app::seasonName(season_); }

void SnowGlobe::setSeason(int index, bool instant) {
  index = ((index % SEASON_COUNT) + SEASON_COUNT) % SEASON_COUNT;
  const Season next = (Season)index;
  if (instant) {
    season_ = fromSeason_ = toSeason_ = next;
    seasonFadeT_ = 1.0f;
    seasonFx_ = seasonLookFor(next);
    if (texPixels_) composeGroundTexture();
    return;
  }
  if (next == season_ && seasonFadeT_ >= 1.0f) return;
  fromSeason_ = seasonFadeT_ < 1.0f ? toSeason_ : season_;
  season_ = toSeason_ = next;
  seasonFadeT_ = 0.0f;
}

void SnowGlobe::nextSeason() { setSeason(((int)season_ + 1) % SEASON_COUNT, false); }

bool SnowGlobe::setSeasonByName(const char *name) {
  if (!name) return false;
  if (!std::strcmp(name, "next")) {
    nextSeason();
    return true;
  }
  Season s;
  if (!parseSeason(name, s)) return false;
  setSeason((int)s, false);
  return true;
}

void SnowGlobe::applyLook(const TimeLook &lk) {
  auto setLit = [](g3::Material &m, const g3::colorf &c) {
    m.diffuse = c;
    m.ambient = c;
  };
  setLit(matWall_, lk.wall);
  setLit(matStone_, lk.stone);
  setLit(matSnow_, lk.snow);
  setLit(matPine_, lk.pine);
  setLit(matTrunk_, lk.trunk);
  setLit(matBrick_, lk.brick);
  setLit(matBase_, lk.base);
  matGround_.diffuse = lk.ground;
  matLit_.diffuse = lk.house;
  matDetail_.diffuse = lk.detail;
}

// Small value-noise helper for the procedural ground textures. Smooth
// interpolation and irrationally placed octaves avoid the regular diamond
// grid that a sum of high-frequency sine waves produced in the soil.
inline float groundHash(int x, int y, uint32_t seed) {
  uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u +
               seed * 1442695041u + 0x9e3779b9u;
  h ^= h >> 13;
  h *= 1274126177u;
  h ^= h >> 16;
  return (float)(h & 0xFFFFFFu) * (1.0f / 16777216.0f);
}

inline float groundNoise(float x, float y, uint32_t seed) {
  const int ix = (int)std::floor(x), iy = (int)std::floor(y);
  const float fx0 = x - (float)ix, fy0 = y - (float)iy;
  const float fx = fx0 * fx0 * (3.0f - 2.0f * fx0);
  const float fy = fy0 * fy0 * (3.0f - 2.0f * fy0);
  const float a = groundHash(ix, iy, seed);
  const float b = groundHash(ix + 1, iy, seed);
  const float c = groundHash(ix, iy + 1, seed);
  const float d = groundHash(ix + 1, iy + 1, seed);
  return a + (b - a) * fx + (c - a) * fy + (a - b - c + d) * fx * fy;
}

// A small weighted 3x3 blur over a native RGB565 picture. It runs once at
// start-up on the tiny ground textures and removes any residual texel-level
// pattern, as well as softening the pond and path edges.
inline void blurGroundTexture(uint16_t *tex, uint16_t *tmp) {
  constexpr int W = 128;
  for (int y = 0; y < W; y++) {
    const int y0 = y > 0 ? y - 1 : 0, y1 = y < W - 1 ? y + 1 : W - 1;
    for (int x = 0; x < W; x++) {
      const int x0 = x > 0 ? x - 1 : 0, x1 = x < W - 1 ? x + 1 : W - 1;
      int r = 0, g = 0, b = 0;
      for (int yy = y0; yy <= y1; yy++) {
        for (int xx = x0; xx <= x1; xx++) {
          const int w = ((xx == x) ? 2 : 1) * ((yy == y) ? 2 : 1);
          const uint16_t p = tex[yy * W + xx];
          r += ((p >> 11) & 31) * w;
          g += ((p >> 5) & 63) * w;
          b += (p & 31) * w;
        }
      }
      r = (r + 8) >> 4, g = (g + 8) >> 4, b = (b + 8) >> 4;
      tmp[y * W + x] = (uint16_t)((r << 11) | (g << 5) | b);
    }
  }
  for (int i = 0; i < W * W; i++) tex[i] = tmp[i];
}

void SnowGlobe::buildGroundTextureFor(const SeasonLook &sl, uint16_t *dst) {
  if (!dst) return;
  const float snowCover = clampf(sl.snowCover, 0.0f, 1.0f);
  for (int iy = 0; iy < 128; iy++) {
    for (int ix = 0; ix < 128; ix++) {
      const float u = ((float)ix + 0.5f) / 128.0f;
      const float v = ((float)iy + 0.5f) / 128.0f;
      const float x = (2.0f * u - 1.0f) * GROUND_R;
      const float z = (2.0f * v - 1.0f) * GROUND_R;
      const float rr = std::sqrt(x * x + z * z);
      const float edge = clampf(rr / GROUND_R, 0.0f, 1.0f);

      // Very low frequencies: the ground should read as broad colour washes,
      // not as a pattern. Higher octaves showed up as a visible texel grid
      // once the 128x128 picture was magnified on the panel.
      const float n1 = groundNoise(x * 1.15f + 17.3f, z * 1.15f + 5.1f, 0x51f0a3u) * 2.0f - 1.0f;
      const float n2 = groundNoise(x * 2.45f + 3.2f, z * 2.45f + 29.4f, 0x9e3779b9u) * 2.0f - 1.0f;
      const float patch = clampf(0.5f + 0.5f * n1, 0.0f, 1.0f);

      // Grass / soil surface under the snow.
      const float soilMix = clampf(0.25f + 0.45f * patch, 0.0f, 1.0f);
      const float edgeDark = 1.0f - 0.26f * edge;
      float gr = (sl.grass.r * (1.0f - soilMix) + sl.soil.r * soilMix) * edgeDark;
      float gg = (sl.grass.g * (1.0f - soilMix) + sl.soil.g * soilMix) * edgeDark;
      float gb = (sl.grass.b * (1.0f - soilMix) + sl.soil.b * soilMix) * edgeDark;
      gr += 0.018f * n1 + 0.008f * n2;
      gg += 0.016f * n1 + 0.007f * n2;
      gb += 0.012f * n1 + 0.005f * n2;
      const float leafMix = clampf(sl.leafCover * (0.30f + 0.70f * (0.5f + 0.5f * n2)), 0.0f, 1.0f);
      gr += (sl.leaf.r - gr) * leafMix * 0.85f;
      gg += (sl.leaf.g - gg) * leafMix * 0.85f;
      gb += (sl.leaf.b - gb) * leafMix * 0.85f;

      // Snow mantle: full winter cover, patchy while it melts in spring.
      float sr = 0.84f - 0.36f * edge;
      float sg = 0.89f - 0.29f * edge;
      float sb = 0.97f - 0.18f * edge;
      sr += 0.018f * n1 + 0.008f * n2;
      sg += 0.016f * n1 + 0.007f * n2;
      sb += 0.012f * n1 + 0.005f * n2;
      const float noiseK = 0.75f * std::min(1.0f, snowCover * 2.0f);
      float snowMix = clampf(snowCover + (patch - 0.5f) * noiseK, 0.0f, 1.0f);
      if (snowCover >= 0.99f) snowMix = 1.0f;
      float r = gr + (sr - gr) * snowMix;
      float gg2 = gg + (sg - gg) * snowMix;
      float b = gb + (sb - gb) * snowMix;

      // Warm light spilling out of the door.
      {
        const float dx = x, dz = z - 0.27f;
        const float d = std::sqrt(dx * dx + dz * dz);
        const float warm = clampf(1.0f - d / 0.24f, 0.0f, 1.0f);
        const float w2 = warm * warm * (3.0f - 2.0f * warm);
        r += 0.26f * w2;
        gg2 += 0.15f * w2;
        b -= 0.03f * w2;
      }

      // Path from the porch winding to the front rim: snowy in winter, a
      // dirt track in the warm seasons.
      if (z > 0.14f) {
        const float zt = z - 0.14f;
        const float xc = 0.02f + 0.11f * zt + 0.045f * std::sin(zt * 3.2f);
        const float halfW = 0.060f + 0.012f * zt;
        const float d = std::fabs(x - xc);
        if (d < halfW + 0.022f) {
          const float k = 1.0f - clampf((d - halfW) / 0.022f, 0.0f, 1.0f);
          const float l = 1.0f - clampf((halfW - d) / 0.03f, 0.0f, 1.0f) * 0.15f;
          const float pr = (0.58f + (0.74f - 0.58f) * snowMix + 0.05f * n2) * l;
          const float pg = (0.46f + (0.81f - 0.46f) * snowMix + 0.04f * n2) * l;
          const float pb = (0.34f + (0.92f - 0.34f) * snowMix + 0.03f * n2) * l;
          r += (pr - r) * k;
          gg2 += (pg - gg2) * k;
          b += (pb - b) * k;
        }
      }

      // Pond, front-left: ice in winter, open blue water otherwise.
      {
        const float px0 = -0.46f, pz0 = 0.36f;
        const float ca = std::cos(-0.35f), sa = std::sin(-0.35f);
        const float lx = (x - px0) * ca + (z - pz0) * sa;
        const float lz = -(x - px0) * sa + (z - pz0) * ca;
        const float e = std::sqrt((lx / 0.27f) * (lx / 0.27f) + (lz / 0.21f) * (lz / 0.21f));
        if (e < 1.12f) {
          if (e > 1.0f) {
            const float k = 1.0f - clampf((e - 1.0f) / 0.12f, 0.0f, 1.0f);
            const float bankR = sl.soil.r + (0.93f - sl.soil.r) * snowMix;
            const float bankG = sl.soil.g + (0.96f - sl.soil.g) * snowMix;
            const float bankB = sl.soil.b + (1.00f - sl.soil.b) * snowMix;
            r += (bankR - r) * k;
            gg2 += (bankG - gg2) * k;
            b += (bankB - b) * k;
          } else {
            const float ri = clampf(e, 0.0f, 1.0f);
            const float hl = clampf(1.0f - (std::sqrt((lx + 0.08f) * (lx + 0.08f) +
                                                      (lz + 0.06f) * (lz + 0.06f)) /
                                          0.28f),
                                    0.0f, 1.0f);
            const float iceR = 0.16f + 0.44f * ri + 0.28f * hl;
            const float iceG = 0.40f + 0.38f * ri + 0.26f * hl;
            const float iceB = 0.64f + 0.28f * ri + 0.18f * hl;
            const float waterR = 0.10f + 0.08f * ri + 0.34f * hl;
            const float waterG = 0.30f + 0.10f * ri + 0.30f * hl;
            const float waterB = 0.48f + 0.08f * ri + 0.26f * hl;
            const float pondSnow = clampf(snowMix * 1.15f, 0.0f, 1.0f);
            r = waterR + (iceR - waterR) * pondSnow;
            gg2 = waterG + (iceG - waterG) * pondSnow;
            b = waterB + (iceB - waterB) * pondSnow;
          }
        }
      }

      // Glitter: only on snow.
      const uint32_t h = (uint32_t)(ix * 73856093u) ^ (uint32_t)(iy * 19349663u);
      if ((h & 511u) == 7u) {
        const float gk = 0.25f * snowMix;
        r += gk;
        gg2 += gk;
        b += gk;
      }

      const float fade = clampf((rr - 0.93f * GROUND_R) / (0.09f * GROUND_R), 0.0f, 1.0f);
      r += (0.10f - r) * fade;
      gg2 += (0.16f - gg2) * fade;
      b += (0.29f - b) * fade;

      dst[iy * 128 + ix] = packRgb565(cf(clampf(r, 0.0f, 1.0f), clampf(gg2, 0.0f, 1.0f),
                                         clampf(b, 0.0f, 1.0f)));
    }
  }
}

void SnowGlobe::buildGroundTextures() {
  texPixels_ = platform::alloc(128u * 128u * 2u, platform::Memory::LARGE);
  if (!texPixels_) return;
  constexpr int PIXELS = 128 * 128;
  seasonTex_ = (uint16_t *)platform::alloc((size_t)PIXELS * 2u * (size_t)SEASON_COUNT,
                                           platform::Memory::LARGE);
  if (seasonTex_) {
    for (int i = 0; i < SEASON_COUNT; i++) {
      uint16_t *picture = seasonTex_ + i * PIXELS;
      buildGroundTextureFor(seasonLookFor((Season)i), picture);
      blurGroundTexture(picture, (uint16_t *)texPixels_);
    }
  }
  groundSeasonA_ = groundSeasonB_ = -1;
  groundBlend_ = -1.0f;
  composeGroundTexture();
  groundTex_ = makeTexture(PixelFormat::RGB565_SWAPPED, 128, 128, texPixels_);
}

void SnowGlobe::composeGroundTexture() {
  if (!texPixels_) return;
  constexpr int PIXELS = 128 * 128;
  uint16_t *dst = (uint16_t *)texPixels_;
  const float ft = clampf(ease(seasonFadeT_), 0.0f, 1.0f);
  if (!seasonTex_) {
    // No PSRAM cache: keep the current ground during the fade and regenerate
    // the target picture once when the transition completes.
    if (seasonFadeT_ >= 1.0f) {
      buildGroundTextureFor(seasonLookFor(toSeason_), dst);
      for (int i = 0; i < PIXELS; i++) dst[i] = bswap16(dst[i]);
    }
  } else {
    const uint16_t *a = seasonTex_ + (int)fromSeason_ * PIXELS;
    const uint16_t *b = seasonTex_ + (int)toSeason_ * PIXELS;
    if (ft <= 0.0f) {
      for (int i = 0; i < PIXELS; i++) dst[i] = bswap16(a[i]);
    } else if (ft >= 1.0f) {
      for (int i = 0; i < PIXELS; i++) dst[i] = bswap16(b[i]);
    } else {
      const int w = (int)(ft * 256.0f + 0.5f);
      const int iw = 256 - w;
      for (int i = 0; i < PIXELS; i++) {
        const uint16_t pa = a[i], pb = b[i];
        const int r = (((pa >> 11) & 31) * iw + ((pb >> 11) & 31) * w + 128) >> 8;
        const int g = (((pa >> 5) & 63) * iw + ((pb >> 5) & 63) * w + 128) >> 8;
        const int bl = ((pa & 31) * iw + (pb & 31) * w + 128) >> 8;
        dst[i] = bswap16((uint16_t)((r << 11) | (g << 5) | bl));
      }
    }
  }
  groundSeasonA_ = (int)fromSeason_;
  groundSeasonB_ = (int)toSeason_;
  groundBlend_ = ft;
}

bool SnowGlobe::initAssets() {
  auto setLit = [](g3::Material &m, const g3::colorf &diffuse) {
    m = g3::Material{};
    m.diffuse = diffuse;
    m.ambient = diffuse;  // ambient keeps the hue of the albedo
    m.blendMode = BlendMode::NONE;
    m.flags = 0;
  };
  toonShader_ = g3::Shader{};
  toonShader_.vertex = toonVertexShader;

  matWall_ = {};
  setLit(matWall_, cf(0.76f, 0.58f, 0.40f));
  setLit(matStone_, cf(0.42f, 0.45f, 0.52f));
  setLit(matSnow_, cf(0.92f, 0.95f, 1.00f));
  setLit(matPine_, cf(0.10f, 0.34f, 0.24f));
  setLit(matTrunk_, cf(0.28f, 0.18f, 0.12f));
  setLit(matBrick_, cf(0.52f, 0.30f, 0.24f));
  setLit(matBase_, cf(0.42f, 0.52f, 0.70f));
  for (g3::Material *m : {&matWall_, &matStone_, &matSnow_, &matPine_, &matTrunk_,
                          &matBrick_, &matBase_})
    m->shader = &toonShader_;

  matLit_ = {};
  matLit_.diffuse = cf(1.0f, 1.0f, 1.0f);
  matLit_.ambient = cf(1.0f, 1.0f, 1.0f);
  matLit_.blendMode = BlendMode::NONE;
  matLit_.flags = g3::MaterialFlags::VERTEX_COLOR;
  matLit_.shader = &toonShader_;

  matDetail_ = {};
  matDetail_.diffuse = cf(1.0f, 1.0f, 1.0f);
  matDetail_.ambient = cf(1.0f, 1.0f, 1.0f);
  matDetail_.blendMode = BlendMode::NONE;
  matDetail_.flags = g3::MaterialFlags::VERTEX_COLOR;

  matGround_ = {};
  matGround_.diffuse = cf(1.0f, 1.0f, 1.0f);
  matGround_.ambient = cf(1.0f, 1.0f, 1.0f);
  matGround_.texture = &groundTex_;
  matGround_.blendMode = BlendMode::NONE;
  matGround_.flags = g3::MaterialFlags::TEXTURE;

  matSky_ = {};
  matSky_.diffuse = cf(1.0f, 1.0f, 1.0f);
  matSky_.ambient = cf(1.0f, 1.0f, 1.0f);
  matSky_.blendMode = BlendMode::NONE;
  matSky_.flags = g3::MaterialFlags::VERTEX_COLOR | g3::MaterialFlags::DOUBLE_SIDED;
  return true;
}

// Skybox at infinity. The sky is a fixed WORLD orientation and has no
// translation parallax: the gradient colours are evaluated for the world
// elevation of each screen ray, and the sun/moon, stars and clouds are fixed
// world directions shown on a camera-facing sky shell. Rotating the orbit
// camera therefore moves the whole sky opposite to the camera rotation by the
// full angle (not a scaled "parallax" factor), exactly like an infinitely far
// background.
void SnowGlobe::buildSkyMesh() {
  int nv = 0, ni = 0;
  g3::Vertex *verts = skyVerts_;
  uint16_t *idx = skyIdx_;
  auto col8 = [](const g3::colorf &c) {
    return makeColor((int)(clampf(c.r, 0.0f, 1.0f) * 255.0f + 0.5f),
                     (int)(clampf(c.g, 0.0f, 1.0f) * 255.0f + 0.5f),
                     (int)(clampf(c.b, 0.0f, 1.0f) * 255.0f + 0.5f));
  };
  auto putV = [&](const g3::vec3f &p, Color c) -> uint16_t {
    verts[nv] = g3::Vertex{p, {0.0f, 0.0f, 1.0f}, {0.0f, 0.0f}, c};
    return (uint16_t)(nv++);
  };
  auto quad = [&](const g3::vec3f &p0, const g3::vec3f &p1, const g3::vec3f &p2,
                  const g3::vec3f &p3, Color c0, Color c1, Color c2, Color c3) {
    if (nv + 4 > MAX_SKY_V || ni + 6 > MAX_SKY_I) return;
    const uint16_t b = (uint16_t)nv;
    putV(p0, c0);
    putV(p1, c1);
    putV(p2, c2);
    putV(p3, c3);
    idx[ni++] = b;
    idx[ni++] = (uint16_t)(b + 1);
    idx[ni++] = (uint16_t)(b + 2);
    idx[ni++] = b;
    idx[ni++] = (uint16_t)(b + 2);
    idx[ni++] = (uint16_t)(b + 3);
  };

  // Rest backdrop plane depth that the sky art (gradient, stars, sun) was
  // originally authored against (world z = -D at yaw 0).
  const float D = 3.70f;
  // Current camera basis (the same eye/lookAt as updateCamera()).
  const float ce = std::cos(camElev_), se = std::sin(camElev_);
  const float cy = std::cos(camYaw_), sy = std::sin(camYaw_);
  const g3::vec3f eye = {CAM_TARGET.x + CAM_DIST * ce * sy,
                         CAM_TARGET.y + CAM_DIST * se,
                         CAM_TARGET.z + CAM_DIST * ce * cy};
  const g3::vec3f F = {-ce * sy, -se, -ce * cy};  // forward
  const g3::vec3f R = {cy, 0.0f, -sy};            // screen right
  const g3::vec3f U = {-sy * se, ce, -cy * se};   // screen up

  // Camera-facing shell at a distance beyond every scene object: the scene
  // lives within ~6 units of the eye, the shell at 20 (still inside CAM_ZFAR).
  const float SKY_D = 20.0f;
  const float tanHalf = std::tan(CAM_FOV * 0.5f);
  const float halfY = SKY_D * tanHalf * 1.12f;  // full FOV + margin
  const float halfX = halfY * ((float)width_ / (float)height_);
  auto viewPt = [&](float x, float y, float d) -> g3::vec3f {
    return g3::vec3f{eye.x + R.x * x + U.x * y + F.x * d,
                     eye.y + R.y * x + U.y * y + F.y * d,
                     eye.z + R.z * x + U.z * y + F.z * d};
  };
  // Project a world direction onto the sky shell (orientation only: the eye
  // position never affects where a direction at infinity is shown).
  auto projDir = [&](const g3::vec3f &d, float &x, float &y, float &z) -> bool {
    z = d.x * F.x + d.y * F.y + d.z * F.z;
    if (z <= 0.02f) return false;
    const float inv = SKY_D / z;
    x = (d.x * R.x + d.y * R.y + d.z * R.z) * inv;
    y = (d.x * U.x + d.y * U.y + d.z * U.z) * inv;
    return true;
  };

  // Rest sky frame: the default (yaw 0, CAM_ELEV) camera orientation. Sky
  // features are authored in this frame and stay fixed in the world.
  const float ce0 = std::cos(CAM_ELEV), se0 = std::sin(CAM_ELEV);
  auto skyDirection = [&](float az, float el) -> g3::vec3f {
    const float ca = fastCos(az), sa = fastSin(az);
    const float cel = fastCos(el), sel = fastSin(el);
    return g3::vec3f{cel * sa, -cel * ca * se0 + sel * ce0,
                     -cel * ca * ce0 - sel * se0};
  };
  // Old backdrop-space height (the ly used by skyColorAt) for a world
  // elevation angle. At the default camera this reproduces the old gradient
  // exactly; for other camera elevations it shifts with the full rotation.
  const float restPlaneH = CAM_DIST * std::sin(CAM_ELEV);
  const float restPlaneD = D + CAM_DIST * std::cos(CAM_ELEV);
  auto lyFromWorldEl = [&](float el) -> float {
    if (el > 1.52f) el = 1.52f;
    if (el < -1.52f) el = -1.52f;
    return restPlaneH + restPlaneD * std::tan(el);
  };
  auto hash01 = [](uint32_t x) -> float {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return (float)(x & 0x00ffffffu) * (1.0f / 16777216.0f);
  };

  auto fan = [&](float cx, float cyy, float rx, float ry, float d, Color c, int seg) {
    if (nv + seg + 1 > MAX_SKY_V || ni + seg * 3 > MAX_SKY_I) return;
    const uint16_t b = (uint16_t)nv;
    putV(viewPt(cx, cyy, d), c);
    for (int k = 0; k < seg; k++) {
      const float a = 2.0f * PI * (float)k / (float)seg;
      putV(viewPt(cx + fastCos(a) * rx, cyy + fastSin(a) * ry, d), c);
    }
    for (int k = 0; k < seg; k++) {
      idx[ni++] = b;
      idx[ni++] = (uint16_t)(b + 1 + k);
      idx[ni++] = (uint16_t)(b + 1 + (k + 1) % seg);
    }
  };
  // A crescent: the part of a disc of radius R that lies outside a second
  // disc (centre C + v, radius R2) that covers the origin of the first.
  auto crescent = [&](float cx, float cyy, float R, float vx, float vy, float R2,
                      float d, Color c, int seg) {
    if (nv + 2 * (seg + 1) > MAX_SKY_V || ni + seg * 6 > MAX_SKY_I) return;
    const uint16_t base = (uint16_t)nv;
    const float d2 = vx * vx + vy * vy;
    const float r2s = R2 * R2;
    for (int k = 0; k <= seg; k++) {
      const float a = 2.0f * PI * (float)k / (float)seg;
      const float ux = fastCos(a), uy = fastSin(a);
      const float proj = ux * vx + uy * vy;
      const float disc = proj * proj - d2 + r2s;
      float t = R;
      if (disc > 0.0f) {
        t = proj + std::sqrt(disc);
        if (t < 0.0f) t = 0.0f;
        if (t > R) t = R;
      }
      putV(viewPt(cx + t * ux, cyy + t * uy, d), c);  // inner edge
      putV(viewPt(cx + R * ux, cyy + R * uy, d), c);  // outer edge
    }
    for (int k = 0; k < seg; k++) {
      const uint16_t i0 = (uint16_t)(base + 2 * k);
      const uint16_t o0 = (uint16_t)(i0 + 1);
      const uint16_t i1 = (uint16_t)(i0 + 2);
      const uint16_t o1 = (uint16_t)(i1 + 1);
      idx[ni++] = i0;
      idx[ni++] = o0;
      idx[ni++] = o1;
      idx[ni++] = i0;
      idx[ni++] = o1;
      idx[ni++] = i1;
    }
  };

  // Sky gradient: horizontal bands on the camera-facing shell. The colour of
  // each band is the sky colour for the WORLD elevation of that ray, so when
  // the camera pitches the gradient shifts on screen by the full angle.
  {
    const int bands = 12;
    const float step = (2.0f * halfY) / (float)bands;
    for (int j = 0; j < bands; j++) {
      const float y1 = halfY - (float)j * step;  // top edge of this band
      const float y2 = y1 - step;
      const float el1 = std::atan(y1 / SKY_D) - camElev_;
      const float el2 = std::atan(y2 / SKY_D) - camElev_;
      const Color cTop = col8(skyColorAt(look_, lyFromWorldEl(el1)));
      const Color cBottom = col8(skyColorAt(look_, lyFromWorldEl(el2)));
      quad(viewPt(-halfX, y2, SKY_D), viewPt(halfX, y2, SKY_D), viewPt(halfX, y1, SKY_D),
           viewPt(-halfX, y1, SKY_D), cBottom, cBottom, cTop, cTop);
    }
  }

  // Stars: a world-fixed field spread over the whole sky reachable by the
  // camera orbit. Candidates behind the camera or outside the view are culled,
  // so the vertex budget only holds the visible stars (capped below).
  if (look_.starVis > 0.02f) {
    const float starScale = SKY_D / 8.18f;
    int emitted = 0;
    for (int i = 0; i < 200 && emitted < 36; i++) {
      const float h1 = hash01((uint32_t)i * 3u + 0x1234u);
      const float h2 = hash01((uint32_t)i * 5u + 0x2345u);
      const float h3 = hash01((uint32_t)i * 7u + 0x3456u);
      const float h4 = hash01((uint32_t)i * 11u + 0x4567u);
      const float az = -1.25f + 2.5f * h1;
      const float el = -1.02f + 1.68f * h2;
      const g3::vec3f dir = skyDirection(az, el);
      float vx, vy, vz;
      if (!projDir(dir, vx, vy, vz)) continue;
      if (vx < -halfX - 1.0f || vx > halfX + 1.0f || vy < -halfY - 1.0f ||
          vy > halfY + 1.0f)
        continue;
      const float worldEl = std::asin(clampf(dir.y, -1.0f, 1.0f));
      const float tw =
          0.55f + 0.45f * fastSin(time_ * (0.7f + 1.3f * h4) + (float)i * 1.9f);
      const Color c = col8(
          lerpCf(skyColorAt(look_, lyFromWorldEl(worldEl)), look_.star, look_.starVis * tw));
      const float s = (0.018f + 0.026f * h3) * starScale;
      const float d = SKY_D - 0.05f;
      quad(viewPt(vx, vy + s, d), viewPt(vx + s, vy, d), viewPt(vx, vy - s, d),
           viewPt(vx - s, vy, d), c, c, c, c);
      emitted++;
    }
  }

  // Sun/moon: a fixed world direction. The old backdrop position (0.95,-0.36)
  // converted to the rest sky frame (azimuth, elevation).
  const float celestialVis =
      clampf(1.0f - 0.78f * cloud_ - 0.82f * fog_ - 0.15f * rain_, 0.0f, 1.0f);
  if (celestialVis > 0.03f) {
    const float slx = 0.95f, sly = -0.36f;
    const float compY = sly * ce0 + D * se0;
    const float compZ = CAM_DIST + D * ce0 - sly * se0;
    const float sunAz = std::atan2(slx, compZ);
    const float sunEl = std::atan2(compY, std::sqrt(slx * slx + compZ * compZ));
    const g3::vec3f dir = skyDirection(sunAz, sunEl);
    float vx, vy, vz;
    if (projDir(dir, vx, vy, vz) && std::fabs(vx) < halfX + 3.5f &&
        std::fabs(vy) < halfY + 3.5f) {
      const float sunScale = SKY_D / 7.70f;
      const float rr = look_.celestialR * sunScale;
      const float worldEl = std::asin(clampf(dir.y, -1.0f, 1.0f));
      const g3::colorf localSky = skyColorAt(look_, lyFromWorldEl(worldEl));
      const Color glow = col8(lerpCf(localSky, look_.celestialGlow, celestialVis));
      const Color mid =
          col8(lerpCf(localSky, lerpCf(look_.celestialGlow, look_.celestial, 0.55f),
                      celestialVis));
      const Color core = col8(lerpCf(localSky, look_.celestial, celestialVis));
      if (look_.moon < 0.5f) {
        fan(vx, vy, rr * 1.90f, rr * 1.90f, SKY_D - 0.15f, glow, 12);
        fan(vx, vy, rr * 1.35f, rr * 1.35f, SKY_D - 0.16f, mid, 12);
        fan(vx, vy, rr, rr, SKY_D - 0.17f, core, 12);
      } else {
        fan(vx, vy, rr * 1.55f, rr * 1.55f, SKY_D - 0.15f, glow, 12);
        crescent(vx, vy, rr, 0.26f * rr, 0.20f * rr, 0.88f * rr, SKY_D - 0.17f, core, 14);
      }
    }
  }

  // Clouds: a world-fixed set of cloud "slots" distributed in azimuth and
  // elevation over the sky reachable by the camera. Visible candidates are
  // collected first and the requested count is picked evenly across them, so
  // the clouds stay spread out while the camera orbits.
  {
    const float coverage = clampf(cloud_ + 0.60f * fog_ + 0.35f * rain_, 0.0f, 1.0f);
    const int cloudCount = std::clamp((int)(coverage * 5.0f + 0.2f), 0, 5);
    if (cloudCount > 0) {
      struct CloudCand {
        float az, el, h3, h4;
      };
      CloudCand cand[32];
      int nc = 0;
      const float kAz = 1.25f;
      const float kElMin = -1.02f, kElMax = 0.66f;
      for (int ci = 0; ci < 60 && nc < 32; ci++) {
        const float h1 = hash01((uint32_t)ci * 5u + 0x2345u);
        const float h2 = hash01((uint32_t)ci * 7u + 0x3456u);
        const float h3 = hash01((uint32_t)ci * 11u + 0x4567u);
        const float h4 = hash01((uint32_t)ci * 13u + 0x5678u);
        const float baseAz = -kAz + 2.0f * kAz * h1;
        const float el = kElMin + (kElMax - kElMin) * h2;
        const float driftSign = (ci & 1) ? -1.0f : 1.0f;
        const float drift =
            driftSign * (0.0030f + 0.0040f * h4) + windX_ * (0.35f / 8.18f);
        const float span = 2.0f * kAz;
        float az = baseAz + time_ * drift;
        az -= span * std::floor((az + kAz) / span);  // wrap to [-kAz, kAz)
        if (az >= kAz) az -= span;
        const g3::vec3f dir = skyDirection(az, el);
        float vx, vy, vz;
        if (!projDir(dir, vx, vy, vz)) continue;
        if (std::fabs(vx) > halfX + 6.0f || std::fabs(vy) > halfY + 6.0f) continue;
        cand[nc++] = CloudCand{az, el, h3, h4};
      }
      const float heavy =
          clampf(0.55f * cloud_ + 0.65f * rain_ + 0.25f * fog_, 0.0f, 1.0f);
      const Color mainC = col8(look_.cloud);
      const Color shadeC = col8(look_.cloudShade);
      const float cloudScale = SKY_D / 8.18f;
      const int want = cloudCount < nc ? cloudCount : nc;
      for (int k = 0; k < want; k++) {
        const int pick = (int)(((float)k + 0.5f) * (float)nc / (float)want);
        const CloudCand &c = cand[pick];
        const g3::vec3f dir = skyDirection(c.az, c.el);
        float vx, vy, vz;
        if (!projDir(dir, vx, vy, vz)) continue;
        const float breath = 1.0f + 0.07f * fastSin(time_ * 0.23f + c.h3 * 6.3f + 0.6f);
        const float s = (0.70f + 0.28f * c.h3) * breath *
                        (1.0f + 0.10f * (cloud_ - 0.5f) + 0.10f * fog_) * cloudScale;
        const float sx = s * (1.0f + 0.18f * heavy);
        const float sy = s * (1.0f - 0.24f * heavy);
        const float w0 = 0.06f * sx * fastSin(time_ * 0.31f + c.h4 * 6.3f + 0.4f);
        const float w1 = 0.05f * sy * fastCos(time_ * 0.27f + c.h4 * 5.7f);
        vy += (0.025f * fastSin(time_ * 0.30f + c.h3 * 6.3f + 1.2f) -
               0.05f * rain_) *
              cloudScale;
        fan(vx - 0.25f * sx + w0, vy, 0.21f * sx, 0.16f * sy, SKY_D - 0.25f, mainC, 6);
        fan(vx + 0.02f * sx, vy + 0.09f * sy + w1, 0.28f * sx, 0.23f * sy,
            SKY_D - 0.26f, mainC, 6);
        fan(vx + 0.28f * sx - w0, vy, 0.20f * sx, 0.15f * sy, SKY_D - 0.25f, mainC, 6);
        if (heavy > 0.35f) {
          fan(vx + 0.02f * sx, vy - 0.01f * sy, 0.38f * sx, 0.20f * sy, SKY_D - 0.255f,
              mainC, 6);
        }
        fan(vx + 0.02f * sx + w1, vy - 0.07f * sy, 0.42f * sx, 0.09f * sy,
            SKY_D - 0.28f, shadeC, 6);
      }
    }
  }

  skyVC_ = nv;
  skyIC_ = ni;
  skyVB_ = g3::VertexBuffer{(uint16_t)skyVC_, skyVerts_};
}

bool SnowGlobe::init(int width, int height) {
  width_ = width;
  height_ = height;
  buildSineTable();
  scale_ = std::fmin((float)width, (float)height) / ART;
  cx_ = (float)width * 0.5f;
  cy_ = (float)height * 0.5f;
  time_ = 0.0f;
  first_ = true;
  flakeCount_ = 0;
  target_ = 0;
  snowLoad_ = 0.62f;
  snowEmit_ = 0.0f;
  dropCount_ = 0;
  rainLoad_ = 0.0f;
  rainEmit_ = 0.0f;
  energy_ = 0;
  shakeAccel_ = {};
  windX_ = windZ_ = 0;
  emit_ = 0;
  cloud_ = 0.80f;
  fog_ = 0.03f;
  rain_ = 0.0f;
  lightning_ = 0.0f;
  precip_ = 0.64f;
  flash_ = 0.0f;
  strikeTimer_ = 0.0f;
  boltPoints_ = 0;
  rainSegCount_ = 0;
  season_ = fromSeason_ = toSeason_ = Season::Winter;
  seasonFadeT_ = 1.0f;
  seasonFx_ = seasonLookFor(Season::Winter);
  seasonSpriteCount_ = 0;
  seasonPartCount_ = 0;
  seasonLoad_ = 0.0f;
  seasonEmit_ = 0.0f;
  modelSpriteCount_ = 0;
  for (SeasonParticle &p : seasonParts_) p = SeasonParticle{};
  for (Flake3 &f : flakes_) f = Flake3{};
  for (Puff &p : puffs_) p = Puff{};
  rng_ = 0x9e3779b9u;

  // The animated dog adds ~1160 skinned triangles. With the old 104 KB arena
  // the triangle buffer occasionally overflowed as the dog changed pose,
  // dropping the geometry submitted after it (the pines) for a few frames.
  // 224 KB leaves generous headroom for the dog, the pines, drifts, the sky
  // and the span/hint tables; it lives in the 8 MB PSRAM (Memory::LARGE).
  constexpr size_t ARENA_BYTES = 224u * 1024u;
  arena_ = platform::alloc(ARENA_BYTES, platform::Memory::LARGE);
  if (!arena_) return false;
  buildGroundTextures();
  if (!texPixels_) return false;

  g3::Config cfg = g3::defaultConfig((int16_t)width, (int16_t)height, arena_, ARENA_BYTES);
  cfg.renderContexts = DRAW_CORES;
  // Span pool sized from the library's Stats (measured peak 77 spans on a
  // scanline across the house/dog scene with the dog's actions): the old 256
  // was 3x more than needed; the saved arena is available to the triangle
  // buffer and the hot span lists touch fewer PSRAM lines.
  cfg.spanCapacity = 128;
  g3d_.init(cfg);
  if (!g3d_.isInitialized()) return false;

  initAssets();
  updateModelVent();
  timeSlot_ = 3;
  from_ = to_ = timeLook_ = lookForSlot(timeSlot_);
  fadeT_ = 1.0f;
  look_ = weatherLook(seasonApply(timeLook_, seasonFx_), cloud_, fog_, rain_, precip_, flash_);
  applyLook(look_);

  // Cache the static 2D overlay in off-screen memory (PSRAM on the board).
  const size_t overlayBytes = (size_t)width_ * (size_t)height_ * 2u;
  overlayPixels_ = (uint16_t *)platform::alloc(overlayBytes, platform::Memory::LARGE);
  const size_t overlayArenaBytes = g2::Graphics2D::arenaBytes(16384);
  overlayArena_ = platform::alloc(overlayArenaBytes, platform::Memory::LARGE);
  if (overlayPixels_ && overlayArena_ &&
      overlayG_.init(overlayArena_, overlayArenaBytes)) {
    overlaySurf_ = g2::Surface{g2::PixelFormat::ARGB4444, (int16_t)width_,
                               (int16_t)height_, (uint32_t)(width_ * 2),
                               overlayPixels_};
    overlayTex_ = overlaySurf_.asTexture();
    overlayReady_ = true;
    buildOverlay();
  }
  // Rain drops and their screen segments live in off-screen memory; without
  // them the weather still works, only the rain streaks are left out.
  drops_ = (RainDrop *)platform::alloc((size_t)MAX_DROPS * sizeof(RainDrop),
                                       platform::Memory::LARGE);
  rainSegs_ = (RainSeg *)platform::alloc((size_t)MAX_DROPS * sizeof(RainSeg),
                                         platform::Memory::LARGE);
  if (drops_) {
    for (int i = 0; i < MAX_DROPS; i++) drops_[i] = RainDrop{};
  }
  ready_ = true;

  // Initial snow distribution (before the first update has had a frame).
  // Every flake gets a random point in the dome directly (no rejection
  // loop), with a staggered age so they do not all expire together.
  flakeCount_ = 0;
  const int seed = (int)(snowLoad_ * (float)MAX_FLAKES + 0.5f);
  for (int i = 0; i < seed && i < MAX_FLAKES; i++) {
    spawnFlake(flakes_[flakeCount_], true);
    flakeCount_++;
  }
  target_ = flakeCount_;
  return true;
}

void SnowGlobe::buildSineTable() {
  constexpr float kTwoPi = 6.28318530718f;
  for (int i = 0; i < kSinTableSize; i++) {
    sinTab_[i] = std::sin(kTwoPi * (float)i / (float)kSinTableSize);
  }
}

void SnowGlobe::bucketSprites(const Sprite *sprites, int count, int height,
                              uint16_t *order, uint16_t *start, float &maxR) {
  float mr = 0.0f;
  uint16_t counts[SPRITE_BANDS] = {};
  const float bandH = height > 0 ? (float)height / (float)SPRITE_BANDS : 1.0f;
  const float inv = 1.0f / bandH;
  for (int i = 0; i < count; i++) {
    const float r = sprites[i].r > 0.0f ? sprites[i].r : 0.0f;
    if (r > mr) mr = r;
    int b = (int)(sprites[i].y * inv);
    if (b < 0) b = 0;
    else if (b >= SPRITE_BANDS) b = SPRITE_BANDS - 1;
    counts[b]++;
  }
  uint16_t acc = 0;
  for (int b = 0; b < SPRITE_BANDS; b++) {
    start[b] = acc;
    acc = (uint16_t)(acc + counts[b]);
  }
  start[SPRITE_BANDS] = acc;
  uint16_t cursor[SPRITE_BANDS];
  for (int b = 0; b < SPRITE_BANDS; b++) cursor[b] = start[b];
  for (int i = 0; i < count; i++) {
    int b = (int)(sprites[i].y * inv);
    if (b < 0) b = 0;
    else if (b >= SPRITE_BANDS) b = SPRITE_BANDS - 1;
    order[cursor[b]++] = (uint16_t)i;
  }
  maxR = mr;
}

void SnowGlobe::spawnFlake(Flake3 &f, bool anywhere) {
  // Both spawn volumes are sampled directly: y, then a radius inside the
  // circular slice of the dome at that height. No rejection loop, so a spawn
  // burst can never stall the frame.
  float y;
  if (anywhere) {
    y = rndRange(FLOOR_Y + 0.01f, DOME_CY + DOME_R * 0.98f);
  } else {
    // Emission band below the dome's top cap: the wind pushes fresh flakes
    // along the upper glass wall, so spawning lower moves that swirling ring
    // down instead of letting it hug the very top of the globe.
    y = rndRange(0.72f, 1.02f);
  }
  const float dy = y - DOME_CY;
  const float allowed =
      std::sqrt(std::fmax(0.0f, DOME_R * DOME_R - dy * dy)) * 0.94f;
  const float ang = rnd() * 2.0f * PI;
  const float rr = allowed * std::sqrt(rnd());
  f.p = {fastCos(ang) * rr, y, fastSin(ang) * rr};
  f.v = {rndRange(-0.03f, 0.03f), rndRange(-0.12f, -0.04f), rndRange(-0.03f, 0.03f)};
  f.size = rndRange(0.75f, 1.35f);
  f.alpha = rndRange(0.45f, 1.0f);
  f.phase = rnd() * 2.0f * PI;
  f.freq = rndRange(0.55f, 2.1f);
  f.life = rndRange(6.0f, 13.0f);
  f.age = anywhere ? rnd() * f.life * 0.5f : 0.0f;
  f.fading = false;
  f.resting = false;
}

void SnowGlobe::shake(float strength) {
  if (!ready_) return;
  const float s = clampf(strength, 0.0f, 1.0f);
  if (s <= 0.0f) return;
  // A shake is an acceleration, not a fixed animation: it pushes whichever
  // particles are currently alive (snow, rain, petals/leaves, smoke) sideways
  // and upward. Harder shakes mean a larger acceleration and therefore a higher
  // speed, bounded by MAX_PARTICLE_SPEED in the particle updates.
  const float ang = rnd() * 2.0f * PI;
  const float mag = 4.0f + 16.0f * s;  // 3D units/s^2, decays in update()
  shakeAccel_.x = fastCos(ang) * mag;
  shakeAccel_.y = 0.60f * mag + 1.6f * s;  // lift the particles off the ground
  shakeAccel_.z = fastSin(ang) * mag;
  energy_ = clampf(energy_ + 0.70f + 0.50f * s, 0.0f, 1.5f);
}

void SnowGlobe::updateSnow(float dt, const WeatherFx &fx, const Perturb &p) {
  // Use the real frame interval dt (only capped at 0.1 s to avoid tunnelling
  // through the dome after multi-second stalls).
  const float step = clampf(dt, 0.0f, 0.1f);
  energy_ = fmaxf(0.0f, energy_ - energy_ * step / 1.15f - step * 0.04f);

  const float kw = (first_ || dt <= 0.0f) ? 1.0f : 1.0f - std::exp(-dt * 0.8f);
  const float tx = fx.windX * 0.00725f, tz = fx.windY * 0.00725f;
  windX_ += (tx - windX_) * kw;
  windZ_ += (tz - windZ_) * kw;

  // Snowfall eases toward the weather target instead of jumping to it, so a
  // weather change makes flakes fade in/out gradually. The pool is a compact
  // active list: spawning appends at the end, expiry swaps the last entry in.
  const float snowAmt = clampf(fx.snowfall, 0.0f, 1.0f);
  const float want = snowAmt * (float)MAX_FLAKES;
  if (first_ || step <= 0.0f) {
    snowLoad_ = want;
  } else {
    snowLoad_ += (want - snowLoad_) * (1.0f - std::exp(-step * 1.6f));
  }
  target_ = (int)(snowLoad_ + 0.5f);
  target_ = target_ < 0 ? 0 : (target_ > MAX_FLAKES ? MAX_FLAKES : target_);

  int active = 0;
  for (int i = 0; i < flakeCount_; i++) active += flakes_[i].fading ? 0 : 1;

  // Maintain the live set with a small, per-frame bounded spawn budget. The
  // old code searched the whole pool for every new flake and respawned dying
  // flakes at the top in the same frame; this version only appends free
  // entries, so emission is O(1) and cannot create a frame spike.
  constexpr int MAX_SPAWNS_PER_FRAME = 4;
  int spawned = 0;
  if (step > 0.0f && active < target_) {
    const float load = (float)target_ / (float)MAX_FLAKES;
    const float spawnRate = 10.0f + 44.0f * load;  // flakes per second
    snowEmit_ += spawnRate * step;
    while (snowEmit_ >= 1.0f && active < target_ &&
           flakeCount_ < MAX_FLAKES && spawned < MAX_SPAWNS_PER_FRAME) {
      snowEmit_ -= 1.0f;
      spawnFlake(flakes_[flakeCount_], false);
      flakeCount_++;
      active++;
      spawned++;
    }
    if (active >= target_) snowEmit_ = 0.0f;
    else if (snowEmit_ > 3.0f) snowEmit_ = 3.0f;  // bounded backlog
  } else if (step > 0.0f) {
    snowEmit_ = 0.0f;
  }

  // Weather easing out: shorten lifetimes instead of deleting particles.
  // They keep their position and fade out; new snow fades in from the top.
  for (int i = flakeCount_ - 1; i >= 0 && active > target_; i--) {
    Flake3 &f = flakes_[i];
    if (f.fading) continue;
    f.fading = true;
    f.life = fminf(f.life, f.age + SNOW_FADE);
    active--;
  }

  const float gustAmp = (0.035f + 0.16f * fx.gust) * (1.0f + 1.5f * energy_);
  // Force balance per unit mass: dv/dt = gravity + shake_force - drag*v (+wind).
  // Steady velocity under external forces is v_wind/grav + shake_force/drag;
  // integrate exactly over the real frame dt with factor exp(-drag*dt).
  const float drag = clampf(p.drag, 0.3f, 10.0f);  // air drag coefficient (1/s)
  const float decay = std::exp(-drag * step);
  const float kvel = 1.0f - decay;
  const float grav = 0.25f + 0.55f * clampf(p.gravity, 0.0f, 1.0f);
  const float tiltX = p.gx * 0.18f, tiltZ = p.gy * 0.18f;
  // shake_force equilibrium drift velocity = F_inertia / drag
  const float sfxV = p.shakeForceX / drag, sfyV = p.shakeForceY / drag,
              sfzV = p.shakeForceZ / drag;
  const float sfMag2 = p.shakeForceX * p.shakeForceX +
                       p.shakeForceY * p.shakeForceY +
                       p.shakeForceZ * p.shakeForceZ;
  if (sfMag2 > 0.2f) energy_ = fminf(1.5f, energy_ + std::sqrt(sfMag2) * step * 0.35f);
  const g3::vec3f sa = shakeAccel_ * step;

  for (int i = 0; i < flakeCount_;) {
    Flake3 &f = flakes_[i];
    f.age += step;
    if (f.age >= f.life) {
      // Lifetime ended (the last fade-out is already invisible): recycle the
      // slot by swapping the compact list's tail into it.
      flakes_[i] = flakes_[--flakeCount_];
      continue;
    }
    if (step <= 0.0f || f.resting) {
      i++;
      continue;
    }

    const float fall = (0.08f + 0.13f * f.size) * grav;
    float tvx = windX_ + tiltX * fall + fastSin(time_ * f.freq + f.phase) * gustAmp + sfxV;
    float tvy = -fall + sfyV;
    float tvz = windZ_ + tiltZ * fall +
                fastCos(time_ * f.freq * 0.73f + f.phase * 1.9f) * gustAmp * 0.8f + sfzV;
    // Gyro spins the snow around the vertical axis.
    if (p.spin != 0.0f) {
      const float rx = f.p.x, rz = f.p.z;
      tvx += -rz * p.spin * 1.2f;
      tvz += rx * p.spin * 1.2f;
    }
    f.v.x += (tvx - f.v.x) * kvel;
    f.v.y += (tvy - f.v.y) * kvel;
    f.v.z += (tvz - f.v.z) * kvel;
    // A shake accelerates the flake directly; drag (kvel) then lets it
    // settle back to a gentle fall, and the speed is capped.
    f.v = f.v + sa;
    capSpeed(f.v, MAX_PARTICLE_SPEED);
    f.p.x += f.v.x * step;
    f.p.y += f.v.y * step;
    f.p.z += f.v.z * step;

    // Landing: melt in place. The flake fades out over SNOW_FADE and its
    // slot is recycled only after it is fully invisible.
    if (f.p.y <= FLOOR_Y) {
      f.p.y = FLOOR_Y;
      f.v = {};
      f.resting = true;
      f.fading = true;
      f.life = fminf(f.life, f.age + SNOW_FADE);
      i++;
      continue;
    }

    // Keep the flake inside the glass dome: clamp and reflect the outward
    // component. The old code teleported such flakes back to the top.
    const float maxY = DOME_CY + DOME_R - 0.01f;
    if (f.p.y > maxY) {
      f.p.y = maxY;
      if (f.v.y > 0.0f) f.v.y = -0.35f * f.v.y;
    }
    const float dy = f.p.y - DOME_CY;
    const float allowed2 = DOME_R * DOME_R - dy * dy;
    if (allowed2 > 0.0f) {
      const float allowed = std::sqrt(allowed2);
      const float r2 = f.p.x * f.p.x + f.p.z * f.p.z;
      if (r2 > allowed * allowed) {
        const float r = std::sqrt(r2);
        const float nx = f.p.x / r, nz = f.p.z / r;
        f.p.x = nx * allowed;
        f.p.z = nz * allowed;
        const float vr = f.v.x * nx + f.v.z * nz;
        if (vr > 0.0f) {
          f.v.x -= 1.55f * vr * nx;
          f.v.z -= 1.55f * vr * nz;
        }
      }
    }
    i++;
  }
  first_ = false;
}

void SnowGlobe::updateSmoke(float dt, const WeatherFx &fx) {
  const float step = clampf(dt, 0.0f, 0.05f);
  const float rate = smokeRate_;
  if (rate > 0.0f) emit_ += step * rate;
  while (emit_ >= 1.0f) {
    emit_ -= 1.0f;
    for (Puff &puff : puffs_) {
      if (puff.alive) continue;
      puff.alive = true;
      puff.p = {smokeVent_.x + rndRange(-0.012f, 0.012f),
                smokeVent_.y + rndRange(-0.008f, 0.008f),
                smokeVent_.z + rndRange(-0.012f, 0.012f)};
      puff.v = {fx.windX * 0.0055f + rndRange(-0.025f, 0.025f),
                rndRange(0.18f, 0.26f),
                fx.windY * 0.0055f + rndRange(-0.025f, 0.025f)};
      puff.age = 0.0f;
      puff.life = rndRange(2.4f, 3.8f);
      puff.r0 = rndRange(0.018f, 0.026f);
      puff.r1 = rndRange(0.07f, 0.105f);
      puff.alpha = rndRange(0.28f, 0.46f);
      puff.phase = rnd() * 2.0f * PI;
      break;
    }
  }
  for (Puff &puff : puffs_) {
    if (!puff.alive) continue;
    puff.age += step;
    if (puff.age >= puff.life) {
      puff.alive = false;
      continue;
    }
    // Buoyant rise that slows, and a lazy sideways curl.
    puff.v.x += (fastSin(puff.age * 1.7f + puff.phase) * 0.05f - puff.v.x * 0.35f) * step;
    puff.v.y += (-puff.v.y * 0.25f - 0.02f) * step;
    puff.v.z += (fastCos(puff.age * 1.3f + puff.phase * 1.4f) * 0.04f - puff.v.z * 0.35f) * step;
    puff.v = puff.v + shakeAccel_ * step * 0.6f;
    capSpeed(puff.v, MAX_PARTICLE_SPEED);
    puff.p.x += puff.v.x * step;
    puff.p.y += puff.v.y * step;
    puff.p.z += puff.v.z * step;
  }
}

void SnowGlobe::spawnDrop(RainDrop &d) {
  // Start at the top of the dome, sampled directly inside its circular slice.
  const float y = rndRange(0.92f, 1.20f);
  const float dy = y - DOME_CY;
  const float allowed =
      std::sqrt(std::fmax(0.0f, DOME_R * DOME_R - dy * dy)) * 0.94f;
  const float ang = rnd() * 2.0f * PI;
  const float rr = allowed * std::sqrt(rnd());
  d.p = {fastCos(ang) * rr, y, fastSin(ang) * rr};
  d.v = {0.0f, -1.5f, 0.0f};
  d.speed = rndRange(1.3f, 2.1f);
  d.alpha = rndRange(0.50f, 0.90f);
  d.age = 0.0f;
  d.life = rndRange(2.4f, 4.5f);
  d.fading = false;
  d.resting = false;
}

void SnowGlobe::updateRain(float dt, const WeatherFx &fx, const Perturb &p) {
  if (!drops_) {
    dropCount_ = 0;
    rainSegCount_ = 0;
    return;
  }
  const float step = clampf(dt, 0.0f, 0.1f);
  const float want = clampf(rain_, 0.0f, 1.0f) * (float)MAX_DROPS;
  if (step > 0.0f) {
    rainLoad_ += (want - rainLoad_) * (1.0f - std::exp(-step * 2.5f));
  }
  int target = (int)(rainLoad_ + 0.5f);
  target = target < 0 ? 0 : (target > MAX_DROPS ? MAX_DROPS : target);

  int active = 0;
  for (int i = 0; i < dropCount_; i++) active += drops_[i].fading ? 0 : 1;

  // Same bounded, append-only emission as the snow: drops fade in at the top
  // instead of being written into freed slots all at once.
  constexpr int MAX_SPAWNS_PER_FRAME = 6;
  int spawned = 0;
  if (step > 0.0f && active < target) {
    const float load = (float)target / (float)MAX_DROPS;
    const float rate = 8.0f + 68.0f * load;  // drops per second
    rainEmit_ += rate * step;
    while (rainEmit_ >= 1.0f && active < target && dropCount_ < MAX_DROPS &&
           spawned < MAX_SPAWNS_PER_FRAME) {
      rainEmit_ -= 1.0f;
      spawnDrop(drops_[dropCount_]);
      dropCount_++;
      active++;
      spawned++;
    }
    if (active >= target) rainEmit_ = 0.0f;
    else if (rainEmit_ > 3.0f) rainEmit_ = 3.0f;
  } else if (step > 0.0f) {
    rainEmit_ = 0.0f;
  }

  for (int i = dropCount_ - 1; i >= 0 && active > target; i--) {
    RainDrop &d = drops_[i];
    if (d.fading) continue;
    d.fading = true;
    d.life = fminf(d.life, d.age + RAIN_FADE);
    active--;
  }

  const float drag = clampf(4.0f * (p.drag / 1.7f), 0.5f, 20.0f);
  const float kvel = step > 0.0f ? 1.0f - std::exp(-drag * step) : 0.0f;
  const float intensity = (0.85f + 0.35f * clampf(rain_, 0.0f, 1.0f)) *
                          (0.5f + 0.5f * clampf(p.gravity, 0.0f, 2.0f));
  const float sfxV = p.shakeForceX / drag, sfyV = p.shakeForceY / drag,
              sfzV = p.shakeForceZ / drag;
  const g3::vec3f sa = shakeAccel_ * step;
  for (int i = 0; i < dropCount_;) {
    RainDrop &d = drops_[i];
    d.age += step;
    if (d.age >= d.life) {
      drops_[i] = drops_[--dropCount_];
      continue;
    }
    if (step <= 0.0f || d.resting) {
      i++;
      continue;
    }
    const float tx = fx.windX * (0.016f + 0.012f * rain_) +
                     fastSin(time_ * 1.7f + d.speed * 9.0f) * 0.05f + sfxV;
    const float tz = fx.windY * (0.016f + 0.012f * rain_) +
                     fastCos(time_ * 1.3f + d.speed * 7.0f) * 0.04f + sfzV;
    const float ty = -d.speed * intensity + sfyV;
    d.v.x += (tx - d.v.x) * kvel;
    d.v.y += (ty - d.v.y) * kvel;
    d.v.z += (tz - d.v.z) * kvel;
    d.v = d.v + sa;
    capSpeed(d.v, MAX_PARTICLE_SPEED);
    d.p.x += d.v.x * step;
    d.p.y += d.v.y * step;
    d.p.z += d.v.z * step;

    // Landing: the streak stops and fades away in place; it is not teleported
    // to the top. The short fade keeps the rain from popping out under the
    // forest of sprites.
    if (d.p.y < FLOOR_Y) {
      d.p.y = FLOOR_Y;
      d.v = {};
      d.resting = true;
      d.fading = true;
      d.life = fminf(d.life, d.age + RAIN_FADE);
      i++;
      continue;
    }
    // Hit the glass: keep the drop inside, stop it, and fade it out.
    const float maxY = DOME_CY + DOME_R - 0.01f;
    if (d.p.y > maxY) d.p.y = maxY;
    const float dy = d.p.y - DOME_CY;
    const float allowed2 = DOME_R * DOME_R - dy * dy;
    bool hitGlass = allowed2 <= 0.0f;
    if (!hitGlass) {
      const float allowed = std::sqrt(allowed2);
      const float r2 = d.p.x * d.p.x + d.p.z * d.p.z;
      if (r2 > allowed * allowed) {
        const float r = std::sqrt(r2);
        d.p.x *= allowed / r;
        d.p.z *= allowed / r;
        hitGlass = true;
      }
    }
    if (hitGlass) {
      d.v = {};
      d.resting = true;
      d.fading = true;
      d.life = fminf(d.life, d.age + RAIN_FADE);
    }
    i++;
  }
}

void SnowGlobe::updateModelParticles(float dt) {
  Model *model = const_cast<Model *>(modelAt(model_));
  if (!model) return;
  ModelContext mctx{};
  mctx.snowCover = seasonFx_.snowCover;
  mctx.leafCover = seasonFx_.leafCover;
  mctx.time = time_;
  mctx.hour = hour_;
  mctx.snowfall = snowfall_;
  const float ft = clampf(ease(seasonFadeT_), 0.0f, 1.0f);

  const int sFrom = (int)fromSeason_;
  const int sTo = (int)toSeason_;
  for (int i = 0; i < (int)ModelSeason::Count; i++) mctx.seasonWeights[i] = 0.0f;
  if (sFrom >= 0 && sFrom < (int)ModelSeason::Count) mctx.seasonWeights[sFrom] += 1.0f - ft;
  if (sTo >= 0 && sTo < (int)ModelSeason::Count) mctx.seasonWeights[sTo] += ft;
  model->updateParticles(dt, mctx, {windX_, 0.0f, windZ_}, shakeAccel_);
}

void SnowGlobe::buildModelSprites() {
  modelSpriteCount_ = 0;
  const Model *model = modelAt(model_);
  if (!model) {
    bucketSprites(modelSprites_, 0, height_, modelOrder_, modelStart_, modelMaxR_);
    return;
  }
  ModelParticle parts[MAX_MODEL_PARTICLES];
  const int n = model->getParticles(parts, MAX_MODEL_PARTICLES);
  const float glassR = GLASS_R * scale_;
  for (int i = 0; i < n && modelSpriteCount_ < MAX_MODEL_PARTICLES; i++) {
    const ModelParticle &q = parts[i];
    float sx, sy, w;
    if (!project(q.p, sx, sy, w)) continue;
    const float dx = sx - cx_, dy = sy - cy_;
    const float d = std::sqrt(dx * dx + dy * dy);
    const float rim = ease((glassR - 1.5f - d) / 10.0f);
    if (rim <= 0.02f) continue;
    const int baseA = (int)((q.color >> 24) & 0xFFu);
    const int a = (int)((float)baseA * rim + 0.5f);
    if (a <= 3) continue;
    const g2::Color c = makeColor((int)((q.color >> 16) & 0xFFu),
                                  (int)((q.color >> 8) & 0xFFu),
                                  (int)(q.color & 0xFFu), a);
    modelSprites_[modelSpriteCount_++] = Sprite{sx, sy, q.size * focalPx_ / w, c};
  }
  bucketSprites(modelSprites_, modelSpriteCount_, height_, modelOrder_,
                modelStart_, modelMaxR_);
}

void SnowGlobe::spawnSeason(SeasonParticle &q, uint8_t kind) {
  const float y = rndRange(0.92f, 1.20f);
  const float dy = y - DOME_CY;
  const float allowed =
      std::sqrt(std::fmax(0.0f, DOME_R * DOME_R - dy * dy)) * 0.94f;
  const float ang = rnd() * 2.0f * PI;
  const float rr = allowed * std::sqrt(rnd());
  q.p = {fastCos(ang) * rr, y, fastSin(ang) * rr};
  q.v = {0.0f, -0.05f, 0.0f};
  q.size = rndRange(0.85f, 1.35f);
  q.phase = rnd() * 2.0f * PI;
  q.freq = rndRange(0.55f, 1.7f);
  q.alpha = rndRange(0.65f, 1.0f);
  q.age = 0.0f;
  q.life = rndRange(4.5f, 8.0f);
  q.kind = kind;
  q.variant = (uint8_t)(rnd() * (kind == 0 ? 3.0f : 4.0f));
  q.fading = false;
  q.resting = false;
}

void SnowGlobe::updateSeasonParticles(float dt, const WeatherFx &fx,
                                      const Perturb &p) {
  const Model *model = modelAt(model_);
  if (model && !model->features().usesSceneSeasonParticles) {
    seasonPartCount_ = 0;
    seasonLoad_ = 0.0f;
    seasonEmit_ = 0.0f;
    return;
  }
  const float step = clampf(dt, 0.0f, 0.1f);
  const float rate = clampf(seasonFx_.petalRate + seasonFx_.leafRate, 0.0f, 1.0f);
  const float want = rate * (float)MAX_SEASON_PARTICLES;
  if (step > 0.0f) {
    seasonLoad_ += (want - seasonLoad_) * (1.0f - std::exp(-step * 2.2f));
  }
  int target = (int)(seasonLoad_ + 0.5f);
  target = target < 0 ? 0 : (target > MAX_SEASON_PARTICLES ? MAX_SEASON_PARTICLES : target);

  int active = 0;
  for (int i = 0; i < seasonPartCount_; i++) {
    active += seasonParts_[i].fading ? 0 : 1;
  }

  constexpr int MAX_SPAWNS_PER_FRAME = 3;
  int spawned = 0;
  if (step > 0.0f && active < target) {
    const float load = (float)target / (float)MAX_SEASON_PARTICLES;
    const float emitRate = 5.0f + 18.0f * load;  // petals/leaves per second
    seasonEmit_ += emitRate * step;
    while (seasonEmit_ >= 1.0f && active < target &&
           seasonPartCount_ < MAX_SEASON_PARTICLES && spawned < MAX_SPAWNS_PER_FRAME) {
      seasonEmit_ -= 1.0f;
      const uint8_t kind = seasonFx_.leafRate > seasonFx_.petalRate ? 1 : 0;
      spawnSeason(seasonParts_[seasonPartCount_], kind);
      seasonPartCount_++;
      active++;
      spawned++;
    }
    if (active >= target) seasonEmit_ = 0.0f;
    else if (seasonEmit_ > 2.0f) seasonEmit_ = 2.0f;
  } else if (step > 0.0f) {
    seasonEmit_ = 0.0f;
  }

  for (int i = seasonPartCount_ - 1; i >= 0 && active > target; i--) {
    SeasonParticle &q = seasonParts_[i];
    if (q.fading) continue;
    q.fading = true;
    q.life = fminf(q.life, q.age + SEASON_PARTICLE_FADE);
    active--;
  }

  const float drag = clampf(1.35f * (p.drag / 1.7f), 0.3f, 10.0f);
  const float kvel = step > 0.0f ? 1.0f - std::exp(-drag * step) : 0.0f;
  const float sfxV = p.shakeForceX / drag, sfyV = p.shakeForceY / drag,
              sfzV = p.shakeForceZ / drag;
  const g3::vec3f sa = shakeAccel_ * step;
  for (int i = 0; i < seasonPartCount_;) {
    SeasonParticle &q = seasonParts_[i];
    q.age += step;
    if (q.age >= q.life) {
      seasonParts_[i] = seasonParts_[--seasonPartCount_];
      continue;
    }
    if (step <= 0.0f || q.resting) {
      i++;
      continue;
    }
    const float fall = (q.kind == 0 ? 0.065f : 0.11f) *
                       (0.5f + 0.5f * clampf(p.gravity, 0.0f, 2.0f));
    const float amp = 0.04f + 0.06f * fx.gust;
    const float tx = windX_ * 1.6f + fastSin(time_ * q.freq + q.phase) * amp + sfxV;
    const float ty = -fall + sfyV;
    const float tz = windZ_ * 1.6f +
                     fastCos(time_ * q.freq * 0.8f + q.phase * 1.7f) * amp * 0.8f + sfzV;
    q.v.x += (tx - q.v.x) * kvel;
    q.v.y += (ty - q.v.y) * kvel;
    q.v.z += (tz - q.v.z) * kvel;
    q.v = q.v + sa;
    capSpeed(q.v, MAX_PARTICLE_SPEED);
    q.p.x += q.v.x * step;
    q.p.y += q.v.y * step;
    q.p.z += q.v.z * step;

    // Landing / glass contact: the petal or leaf rests where it is and fades
    // out; it is not teleported to the top of the dome.
    bool stop = false;
    if (q.p.y <= FLOOR_Y) {
      q.p.y = FLOOR_Y;
      stop = true;
    } else {
      const float maxY = DOME_CY + DOME_R - 0.01f;
      if (q.p.y > maxY) {
        q.p.y = maxY;
        stop = true;
      }
      const float dy = q.p.y - DOME_CY;
      const float allowed2 = DOME_R * DOME_R - dy * dy;
      if (allowed2 <= 0.0f) {
        stop = true;
      } else {
        const float allowed = std::sqrt(allowed2);
        const float r2 = q.p.x * q.p.x + q.p.z * q.p.z;
        if (r2 > allowed * allowed) {
          const float r = std::sqrt(r2);
          q.p.x *= allowed / r;
          q.p.z *= allowed / r;
          stop = true;
        }
      }
    }
    if (stop) {
      q.v = {};
      q.resting = true;
      q.fading = true;
      q.life = fminf(q.life, q.age + SEASON_PARTICLE_FADE);
    }
    i++;
  }
}

void SnowGlobe::buildSeasonSprites() {
  seasonSpriteCount_ = 0;
  const float glassR = GLASS_R * scale_;
  for (int i = 0; i < seasonPartCount_; i++) {
    const SeasonParticle &q = seasonParts_[i];
    float sx, sy, w;
    if (!project(q.p, sx, sy, w)) continue;
    const float dx = sx - cx_, dy = sy - cy_;
    const float d = std::sqrt(dx * dx + dy * dy);
    const float rim = ease((glassR - 1.5f - d) / 10.0f);
    if (rim <= 0.02f) continue;
    const float fadeIn = ease(q.age / 0.35f);
    const float fadeOut = ease((q.life - q.age) / SEASON_PARTICLE_FADE);
    const int a = (int)(clampf(q.alpha * rim * fadeIn * fadeOut, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (a <= 3) continue;
    g2::Color c;
    if (q.kind == 0) {
      switch (q.variant % 3) {
        case 0: c = makeColor(255, 190, 210, a); break;
        case 1: c = makeColor(255, 226, 236, a); break;
        default: c = makeColor(246, 162, 192, a); break;
      }
    } else {
      switch (q.variant % 4) {
        case 0: c = makeColor(230, 150, 50, a); break;
        case 1: c = makeColor(200, 85, 40, a); break;
        case 2: c = makeColor(216, 180, 70, a); break;
        default: c = makeColor(150, 95, 45, a); break;
      }
    }
    if (seasonSpriteCount_ >= MAX_SEASON_PARTICLES) break;
    seasonSprites_[seasonSpriteCount_++] =
        Sprite{sx, sy, 0.011f * q.size * focalPx_ / w, c};
  }
  bucketSprites(seasonSprites_, seasonSpriteCount_, height_, seasonOrder_,
                seasonStart_, seasonMaxR_);
}

void SnowGlobe::buildRainSegs() {
  rainSegCount_ = 0;
  if (!drops_ || !rainSegs_) return;
  const float glassR = GLASS_R * scale_;
  // Against a bright daytime sky a pale streak disappears, against the dark
  // night sky a dark one does: pick the streak colour from the sky brightness.
  const float skyLum = 0.2126f * timeLook_.skyHorizon.r + 0.7152f * timeLook_.skyHorizon.g +
                       0.0722f * timeLook_.skyHorizon.b;
  const float darkStreak = clampf((skyLum - 0.30f) / 0.50f, 0.0f, 1.0f);
  const int cr = (int)(190.0f - 70.0f * darkStreak);
  const int cg = (int)(215.0f - 70.0f * darkStreak);
  const int cb = (int)(245.0f - 70.0f * darkStreak);
  for (int i = 0; i < dropCount_ && rainSegCount_ < MAX_DROPS; i++) {
    const RainDrop &d = drops_[i];
    float x0, y0, w0;
    if (!project(d.p, x0, y0, w0)) continue;
    const g3::vec3f tail = d.p - d.v * (0.060f + 0.025f * clampf(rain_, 0.0f, 1.0f));
    float x1, y1, w1;
    if (!project(tail, x1, y1, w1)) continue;
    const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
    const float dx = mx - cx_, dy = my - cy_;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float rim = ease((glassR - 0.5f - dist) / 6.0f);
    if (rim <= 0.02f) continue;
    const float near = clampf(1.0f - (w0 - 2.0f) / 5.0f, 0.60f, 1.30f);
    const float fadeIn = ease(d.age / 0.12f);
    const float fadeOut = ease((d.life - d.age) / RAIN_FADE);
    const int a = (int)(clampf(d.alpha * rim * near * fadeIn * fadeOut, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (a <= 3) continue;
    rainSegs_[rainSegCount_++] =
        RainSeg{x0, y0, x1, y1, makeColor(cr, cg, cb, a),
                (uint8_t)(w0 < 3.5f + 1.0f * rain_ ? 2 : 1)};
  }
}

void SnowGlobe::updateCamera() {
  // Orbit camera: rotate the eye around CAM_TARGET by IMU orbit angles while
  // keeping CAM_TARGET and distance fixed (world itself never rotates).
  const float yaw = orbitYaw_;
  camYaw_ = yaw;
  float elev = CAM_ELEV + orbitPitch_;
  if (elev < CAM_ELEV_MIN) elev = CAM_ELEV_MIN;
  if (elev > CAM_ELEV_MAX) elev = CAM_ELEV_MAX;
  camElev_ = elev;
  const float ce = std::cos(elev), se = std::sin(elev);
  const g3::vec3f eye = {CAM_TARGET.x + CAM_DIST * ce * std::sin(yaw),
                         CAM_TARGET.y + CAM_DIST * se,
                         CAM_TARGET.z + CAM_DIST * ce * std::cos(yaw)};
  const float aspect = (float)width_ / (float)height_;
  const g3::mat4f proj =
      g3::mat4f::perspective(CAM_FOV, aspect, CAM_ZNEAR, CAM_ZFAR);
  const g3::mat4f view = g3::mat4f::lookAt(eye, CAM_TARGET, {0.0f, 1.0f, 0.0f});
  viewProj_ = proj * view;
  focalPx_ = 0.5f * (float)height_ / std::tan(CAM_FOV * 0.5f);

  g3d_.beginScene();
  g3d_.setPerspectiveProjection(CAM_FOV, aspect, CAM_ZNEAR, CAM_ZFAR);
  g3d_.lookAt(eye, CAM_TARGET, {0.0f, 1.0f, 0.0f});
  // The sky plane covers the whole screen at every camera angle, so the
  // clear pass would only fill pixels that the sky draws over again.
  g3d_.disableClear();
}

void SnowGlobe::buildScene() {
  const Model *model = modelAt(model_);
  const ModelFeatures feat = model ? model->features() : ModelFeatures{};
  const ModelMaterials mats{&matLit_, &matDetail_, &matWall_, &matStone_, &matBrick_, &matSnow_,
                            &matTrunk_, &matPine_, &matBase_, &matSky_};

  const float ce = std::cos(camElev_), se = std::sin(camElev_);
  const g3::vec3f eye = {CAM_TARGET.x + CAM_DIST * ce * std::sin(camYaw_),
                         CAM_TARGET.y + CAM_DIST * se,
                         CAM_TARGET.z + CAM_DIST * ce * std::cos(camYaw_)};

  ModelContext mctx{};
  mctx.snowCover = seasonFx_.snowCover;
  mctx.leafCover = seasonFx_.leafCover;
  mctx.time = time_;
  mctx.hour = hour_;
  mctx.snowfall = snowfall_;
  mctx.camEye = eye;
  mctx.camTarget = CAM_TARGET;
  mctx.camFov = CAM_FOV;
  mctx.camAspect = height_ > 0 ? (float)width_ / (float)height_ : 1.0f;
  const float ft = clampf(ease(seasonFadeT_), 0.0f, 1.0f);
  const int sFrom = (int)fromSeason_;
  const int sTo = (int)toSeason_;
  for (int i = 0; i < (int)ModelSeason::Count; i++) mctx.seasonWeights[i] = 0.0f;
  if (sFrom >= 0 && sFrom < (int)ModelSeason::Count) mctx.seasonWeights[sFrom] += 1.0f - ft;
  if (sTo >= 0 && sTo < (int)ModelSeason::Count) mctx.seasonWeights[sTo] += ft;

  // Skybox stage: either the default dynamic scene sky or the model's custom sky.
  g3d_.disableParallelLight();
  g3d_.disableEnvironmentLight();
  if (feat.usesSceneSky && skyIC_ > 0) {
    g3d_.setMaterial(matSky_);
    const g3::Primitive prim = {g3::PrimitiveType::TRIANGLES, 0, (uint16_t)skyIC_,
                                &skyVB_, skyIdx_, nullptr};
    g3d_.putPrimitive(prim);
  }
  if (model) model->build(g3d_, mats, ModelStage::Sky, mctx);

  // Unlit: optional textured snow floor and glowing details.
  if (feat.usesSceneGround) {
    g3d_.setMaterial(matGround_);
    g3d_.putDisk({0.0f, 0.0f, 0.0f}, GROUND_R, 32);
  }
  if (model) model->build(g3d_, mats, ModelStage::Unlit, mctx);

  // Lit geometry.
  g3d_.enableEnvironmentLight(look_.ambient);
  g3d_.enableParallelLight(look_.lightDir, look_.sun);

  // Blue shadowed side of the default ground floor.
  if (feat.usesSceneGround) {
    g3d_.setMaterial(matBase_);
    g3d_.putCylinder({0.0f, -0.05f, 0.0f}, GROUND_R, 0.10f, 28, 1, false);
  }

  // Snow-laden pines; the caps thin out and disappear outside winter.
  const float snowAmt = clampf(seasonFx_.snowCover, 0.0f, 1.0f);
  const bool hasSnow = snowAmt > 0.05f;
  if (feat.usesSceneTrees) {
    for (int i = 0; i < TREE_COUNT; i++) {
      const TreeSpec &t = TREES[i];
      const float s = t.s;
      g3d_.setMaterial(matTrunk_);
      g3d_.putCylinder({t.x, 0.075f * s, t.z}, 0.045f * s, 0.17f * s, 6, 1, false);
      const float cy[3] = {0.27f, 0.43f, 0.58f};
      const float cr[3] = {0.205f, 0.160f, 0.115f};
      const float ch[3] = {0.28f, 0.24f, 0.21f};
      for (int k = 0; k < 3; k++) {
        g3d_.setMaterial(matPine_);
        g3d_.putCone({t.x, cy[k] * s, t.z}, cr[k] * s, 0.0f, ch[k] * s, 6, 1, false);
      }
      if (hasSnow) {
        const float capScale = 0.25f + 0.75f * snowAmt;
        for (int k = 0; k < 3; k++) {
          const float top = (cy[k] + ch[k] * 0.5f) * s;
          const float sh = ch[k] * 0.55f * s * capScale;
          g3d_.setMaterial(matSnow_);
          g3d_.putCone({t.x, top - sh * 0.5f, t.z}, cr[k] * 0.65f * s, 0.0f, sh, 6, 1, false);
        }
      }
    }
  }

  // Soft snow drifts around the house: lower in spring, gone in summer.
  if (feat.usesSceneDrifts && hasSnow) {
    const float driftScale = 0.35f + 0.65f * snowAmt;
    for (int i = 0; i < DRIFT_COUNT; i++) {
      const DriftSpec &d = DRIFTS[i];
      if (!g3d_.pushState()) break;
      g3d_.translate(d.x, 0.015f, d.z);
      g3d_.scale(d.r, d.r * d.flat * driftScale, d.r);
      g3d_.setMaterial(matSnow_);
      g3d_.putSphereUV({0.0f, 0.0f, 0.0f}, 1.0f, 8, 3);
      g3d_.popState();
    }
  }

  // The swappable model (house, dog, tree, ...) is submitted after the
  // static props. If the triangle buffer ever fills (it should not with the
  // enlarged arena), the dynamic model loses triangles, not the pines and
  // drifts that used to vanish whenever the animated dog changed pose.
  if (model) model->build(g3d_, mats, ModelStage::Lit, mctx);

  g3d_.endScene();
  stats_ = g3d_.getStats();
  if (std::getenv("SG_DEBUG_STATS")) {
    SNOW_LOG("3d: tris=%d dropped=%d arena=%zu/%zu triBytes=%zu/%zu "
                "spanPeak=%d/%d spanDrop=%d\n",
                stats_.triCount, stats_.triDropped, stats_.arenaUsed, stats_.arenaSize,
                stats_.triBytes, stats_.triBytesTotal, stats_.spanPeak,
                stats_.spanCapacity, stats_.spanDropped);
  }
}

void SnowGlobe::update(float dt, const WeatherFx &fx, const Perturb &p) {
  if (!ready_) return;
  if (rendering_) {
    g3d_.endRender();
    rendering_ = false;
  }
  const float step = clampf(dt, 0.0f, 0.1f);
  time_ += step;
  if (fadeT_ < 1.0f) {
    fadeT_ = fminf(1.0f, fadeT_ + step / TIME_FADE);
    timeLook_ = lerpLook(from_, to_, ease(fadeT_));
  } else {
    timeLook_ = to_;
  }
  if (seasonFadeT_ < 1.0f) {
    seasonFadeT_ = fminf(1.0f, seasonFadeT_ + step / SEASON_FADE);
    seasonFx_ = lerpSeasonLook(seasonLookFor(fromSeason_), seasonLookFor(toSeason_),
                               ease(seasonFadeT_));
  } else {
    seasonFx_ = seasonLookFor(toSeason_);
  }
  {
    const float gb = clampf(ease(seasonFadeT_), 0.0f, 1.0f);
    if (groundSeasonA_ != (int)fromSeason_ || groundSeasonB_ != (int)toSeason_ ||
        groundBlend_ != gb) {
      composeGroundTexture();
    }
  }

  // Smooth the weather state so a command or the simulated sequence changes
  // the look over a second or two instead of in one frame.
  const float wk = (first_ || dt <= 0.0f) ? 1.0f : 1.0f - std::exp(-step * 1.2f);
  cloud_ += (clampf(fx.cloud, 0.0f, 1.0f) - cloud_) * wk;
  fog_ += (clampf(fx.fog, 0.0f, 1.0f) - fog_) * wk;
  rain_ += (clampf(fx.rainfall, 0.0f, 1.0f) - rain_) * wk;
  lightning_ += (clampf(fx.lightning, 0.0f, 1.0f) - lightning_) * wk;
  precip_ += (clampf(fx.snowfall + fx.rainfall, 0.0f, 1.0f) - precip_) * wk;
  snowfall_ += (clampf(fx.snowfall, 0.0f, 1.0f) - snowfall_) * wk;

  // Thunder: occasional short flashes (a few frames each) with a jagged
  // lightning bolt across the upper sky.
  if (step > 0.0f) {
    if (strikeTimer_ > 0.0f) strikeTimer_ -= step;
    if (lightning_ > 0.05f && strikeTimer_ <= 0.0f) {
      strikeTimer_ = rndRange(1.8f, 4.5f) / (0.35f + lightning_);
      flash_ = 1.0f;
      boltPoints_ = 0;
      float bx = rndRange(112.0f, 248.0f);
      float by = rndRange(34.0f, 54.0f);
      for (int i = 0; i < MAX_BOLT_POINTS; i++) {
        if (by > 148.0f) break;
        boltX_[boltPoints_] = bx;
        boltY_[boltPoints_] = by;
        boltPoints_++;
        by += rndRange(8.0f, 16.0f);
        bx += rndRange(-15.0f, 15.0f);
        if (bx < 80.0f) bx = 80.0f;
        if (bx > 280.0f) bx = 280.0f;
      }
    }
    if (flash_ > 0.0f) flash_ = fmaxf(0.0f, flash_ - step * 5.0f);
  }

  const TimeLook baseLook = seasonApply(timeLook_, seasonFx_);
  fogColor_ = fogHazeColor(baseLook, fog_);
  look_ = weatherLook(baseLook, cloud_, fog_, rain_, precip_, flash_);
  applyLook(look_);
  if (step > 0.0f && shakeAccel_.x * shakeAccel_.x + shakeAccel_.y * shakeAccel_.y +
                         shakeAccel_.z * shakeAccel_.z > 0.0001f) {
    shakeAccel_ = shakeAccel_ * std::exp(-step * SHAKE_DECAY);
  }
  updateSnow(dt, fx, p);
  updateSmoke(step, fx);
  updateRain(dt, fx, p);
  updateSeasonParticles(dt, fx, p);
  updateModelParticles(step);
  updateCamera();
  {
    const Model *active = modelAt(model_);
    if (!active || active->features().usesSceneSky) {
      buildSkyMesh();
    } else {
      skyVC_ = skyIC_ = 0;
    }
  }
  buildScene();
  buildSprites();
  buildSeasonSprites();
  buildModelSprites();
  buildRainSegs();
  g3d_.beginRender();
  rendering_ = true;
}

bool SnowGlobe::project(const g3::vec3f &p, float &sx, float &sy, float &w) const {
  float cw;
  const g3::vec3f c = viewProj_.transformPoint4(p, cw);
  if (cw <= 0.05f) return false;
  w = cw;
  sx = (c.x / cw * 0.5f + 0.5f) * (float)width_;
  sy = (0.5f - c.y / cw * 0.5f) * (float)height_;
  return true;
}

void SnowGlobe::buildSprites() {
  smokeSpriteCount_ = farSpriteCount_ = nearSpriteCount_ = 0;
  const float glassR = GLASS_R * scale_;

  auto add = [](Sprite *arr, int &count, int cap, float x, float y, float r, g2::Color c) {
    if (count >= cap) return;
    arr[count++] = Sprite{x, y, r, c};
  };

  // Chimney smoke (behind most of the falling snow).
  for (const Puff &puff : puffs_) {
    if (!puff.alive) continue;
    float sx, sy, w;
    if (!project(puff.p, sx, sy, w)) continue;
    const float inside = 1.0f - ease((std::sqrt((sx - cx_) * (sx - cx_) +
                                                (sy - cy_) * (sy - cy_)) - (glassR - 12.0f)) /
                                    12.0f);
    if (inside <= 0.0f) continue;
    const float t = puff.age / puff.life;
    const float fade = ease(t * 6.0f) * (1.0f - t) * (1.0f - t) * inside;
    const int a = (int)(clampf(puff.alpha * fade, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (a <= 2) continue;
    const float rw = puff.r0 + (puff.r1 - puff.r0) * ease(t);
    const float r = rw * focalPx_ / w;
    add(smokeSprites_, smokeSpriteCount_, MAX_SMOKE_SPRITES, sx, sy, r * 1.25f,
        rgba(0xc9d6e8, a / 3));
    add(smokeSprites_, smokeSpriteCount_, MAX_SMOKE_SPRITES, sx - r * 0.10f, sy - r * 0.12f,
        r * 0.82f, rgba(0xe9f0fa, a));
    add(smokeSprites_, smokeSpriteCount_, MAX_SMOKE_SPRITES, sx - r * 0.26f, sy - r * 0.30f,
        r * 0.42f, rgba(0xffffff, a * 2 / 3));
  }

  // Snow flakes: one projection pass per flake; far ones (w > 4) are drawn
  // first so that near ones sparkle on top.
  for (int i = 0; i < flakeCount_; i++) {
    const Flake3 &f = flakes_[i];
    float sx, sy, w;
    if (!project(f.p, sx, sy, w)) continue;
    const float dx = sx - cx_, dy = sy - cy_;
    const float d = std::sqrt(dx * dx + dy * dy);
    const float rim = ease((glassR - 1.5f - d) / 10.0f);
    if (rim <= 0.0f) continue;
    const float fadeIn = ease(f.age / 0.55f);
    const float fadeOut = ease((f.life - f.age) / SNOW_FADE);
    float a = f.alpha * rim * fadeIn * fadeOut;
    if (a < 0.015f) continue;
    const float radius = 0.0085f * f.size * focalPx_ / w;
    const int alpha = (int)(clampf(a, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (w > 4.0f) {
      const int r = (int)(224 + 14 * f.size * 0.7f);
      const int gg = (int)(234 + 10 * f.size * 0.7f);
      add(farSprites_, farSpriteCount_, MAX_FAR_SPRITES, sx, sy, radius,
          makeColor(r, gg, 255, (int)(alpha * 0.88f)));
    } else {
      add(nearSprites_, nearSpriteCount_, MAX_NEAR_SPRITES, sx, sy,
          radius * 2.35f, makeColor(220, 233, 255, alpha / 7));
      add(nearSprites_, nearSpriteCount_, MAX_NEAR_SPRITES, sx, sy, radius,
          makeColor(255, 255, 255, alpha));
      if (f.size > 1.15f) {
        add(nearSprites_, nearSpriteCount_, MAX_NEAR_SPRITES, sx - radius * 0.28f,
            sy - radius * 0.30f, radius * 0.40f, makeColor(255, 255, 255, alpha));
      }
    }
  }
  bucketSprites(smokeSprites_, smokeSpriteCount_, height_, smokeOrder_, smokeStart_,
                smokeMaxR_);
  bucketSprites(farSprites_, farSpriteCount_, height_, farOrder_, farStart_,
                farMaxR_);
  bucketSprites(nearSprites_, nearSpriteCount_, height_, nearOrder_, nearStart_,
                nearMaxR_);
}

void SnowGlobe::buildOverlay() {
  if (!overlayReady_) return;
  // The transparent centre is cleared to the vignette's colour at alpha 0
  // (clearing to transparent black would darken its soft edge).
  constexpr uint32_t VIGNETTE_RGB = 0x0e1324;
  g2::Graphics2D &g = overlayG_;
  g.setTarget(overlaySurf_);
  g.resetTransform();
  g.clear(rgba(VIGNETTE_RGB, 0));
  drawStatic(g);
}

void SnowGlobe::drawStatic(g2::Graphics2D &g) const {
  g.setAntialias(true);
  g.setBlendMode(BlendMode::ALPHA);
  g.setOpacity(255);

  // Vignette where the scene runs into the curved glass.
  {
    Scratch s;
    s.b.circle(CX, CY, GLASS_R);
    auto vcol = [](int a) { return makeColor(0x0e, 0x13, 0x24, a); };
    const vg::GradientStop st[] = {
        {0.00f, vcol(0)},   {0.72f, vcol(0)},   {0.86f, vcol(24)},
        {0.93f, vcol(74)},  {0.975f, vcol(126)}, {1.00f, vcol(170)},
    };
    fillRadial(g, s.b, CX, CY, GLASS_R, st, 6);
  }

  // Reflections on the inside of the glass, upper left.
  strokeArc(g, CX, CY, 142.5f, 3.26f, 4.28f, 11.0f, rgba(0xffffff, 22));
  strokeArc(g, CX, CY, 147.0f, 3.32f, 4.20f, 2.6f, rgba(0xffffff, 66));
  strokeArc(g, CX, CY, 151.5f, 3.55f, 3.95f, 1.2f, rgba(0xffffff, 48));
  strokeArc(g, CX, CY, 147.5f, 0.35f, 1.02f, 1.8f, rgba(0xbed7f0, 45));
  g.fillCircle({CX + std::cos(4.05f) * 146.0f, CY + std::sin(4.05f) * 146.0f}, 1.4f,
               rgba(0xffffff, 150));

  // The brass-coloured bezel around the glass, lit from the upper left; the
  // gradient reaches past the glass to the screen corners so the outside of
  // the bezel stays dark in every time of day.
  {
    const float RZ = 260.0f;
    const float k = RIM_R / RZ;
    Scratch s;
    s.b.circle(CX, CY, RZ);
    const vg::GradientStop st[] = {
        {0.000f * k, rgba(0x04090f, 0)},   {0.882f * k, rgba(0x04090f, 0)},
        {0.883f * k, rgba(0x04090f, 255)}, {0.895f * k, rgba(0x1a2a3e, 255)},
        {0.912f * k, rgba(0x40536b, 255)}, {0.927f * k, rgba(0x8ea4be, 255)},
        {0.939f * k, rgba(0xd4e0ee, 255)}, {0.950f * k, rgba(0x9db1c9, 255)},
        {0.962f * k, rgba(0x4a5f79, 255)}, {0.976f * k, rgba(0x1b2a3d, 255)},
        {0.989f * k, rgba(0x0a111c, 255)}, {1.000f * k, rgba(0x02040a, 255)},
        {1.000f, rgba(0x02040a, 255)},
    };
    fillRadial(g, s.b, CX, CY, RZ, st, 13);
  }
  strokeArc(g, CX, CY, 168.9f, 3.25f, 4.32f, 1.6f, rgba(0xffffff, 105));
  strokeArc(g, CX, CY, 172.6f, 0.18f, 1.05f, 1.3f, rgba(0xbed4ee, 58));
  strokeArc(g, CX, CY, 164.4f, 0.45f, 1.25f, 1.2f, rgba(0x0a1524, 85));
  strokeArc(g, CX, CY, 164.6f, 3.10f, 4.45f, 1.2f, rgba(0xeaf3ff, 70));
  g.setAntialias(false);
}

void SnowGlobe::draw(g2::Graphics2D &g, int y, int rows, int ctx) {
  if (!ready_) return;
  const g2::Surface target = g.target();
  if (!target.pixels) return;
  const int y1 = y + rows;

  // The 2D overlay covers everything outside the glass disc with the opaque
  // bezel, so the 3D scene only needs the columns that the disc occupies in
  // this strip (a narrower band towards the top and bottom of the screen).
  int x0 = 0, x1 = (int)width_;
  if (overlayReady_) {
    const float R = GLASS_R * scale_;
    float half = 0.0f;
    for (int row = y; row < y1; row++) {
      const float dy = (float)row + 0.5f - cy_;
      const float ady = dy < 0 ? -dy : dy;
      if (ady >= R) continue;
      const float h = std::sqrt(R * R - ady * ady);
      if (h > half) half = h;
    }
    if (half <= 0.5f) {
      x0 = x1 = 0;
    } else {
      x0 = (int)std::floor(cx_ - half) - 1;
      x1 = (int)std::ceil(cx_ + half) + 1;
      if (x0 < 0) x0 = 0;
      if (x1 > (int)width_) x1 = (int)width_;
    }
  }
  if (x1 > x0) {
    g3d_.render(ctx, (int16_t)x0, (int16_t)y, (int16_t)(x1 - x0), (int16_t)rows, target,
                (int16_t)x0, 0);
  }

  // Low-visibility fog veil: a haze-coloured layer over the rendered scene,
  // rising steeply with fog_ so real fog washes the house, trees and ground
  // into the haze while clear/overcast weather stays clear. Drawn before the
  // particles so nearby flakes/rain/leaves remain crisp against the mist.
  float veil = clampf((fog_ - 0.08f) / 0.88f, 0.0f, 1.0f);
  veil *= veil;
  if (veil > 0.01f && x1 > x0) {
    g.setBlendMode(BlendMode::ALPHA);
    g.setAntialias(false);
    g.setOpacity(255);
    const float t = ((float)y + (float)rows * 0.5f) / (float)height_;
    const float dens = 0.72f + 0.28f * ease((t - 0.20f) / 0.65f);
    const int a = (int)(clampf(veil * dens * 0.86f, 0.0f, 1.0f) * 255.0f + 0.5f);
    if (a > 2) {
      const Color fc = makeColor((int)(clampf(fogColor_.r, 0.0f, 1.0f) * 255.0f + 0.5f),
                                 (int)(clampf(fogColor_.g, 0.0f, 1.0f) * 255.0f + 0.5f),
                                 (int)(clampf(fogColor_.b, 0.0f, 1.0f) * 255.0f + 0.5f), a);
      g.fillRect((int)x0, y, (int)(x1 - x0), rows, fc);
    }
  }

  // Smoke and snow projected from 3D, then the glass and bezel over them.
  g.setBlendMode(BlendMode::ALPHA);
  g.setAntialias(false);
  g.setOpacity(255);
  const float bandInv = (height_ > 0)
                            ? (float)SPRITE_BANDS / (float)height_
                            : 1.0f;
  auto drawSprites = [&](const Sprite *sprites, int count, const uint16_t *order,
                         const uint16_t *start, float maxR) {
    if (count <= 0) return;
    // Only the row buckets that the strip can touch (expanded by the list's
    // largest sprite radius): the per-strip loop no longer scans every
    // particle of every layer.
    int b0 = (int)(((float)y - maxR) * bandInv);
    int b1 = (int)(((float)y1 + maxR) * bandInv);
    if (b0 < 0) b0 = 0;
    if (b1 >= SPRITE_BANDS) b1 = SPRITE_BANDS - 1;
    if (b0 >= SPRITE_BANDS || b0 > b1) return;
    for (int k = start[b0]; k < start[b1 + 1]; k++) {
      const Sprite &s = sprites[order[k]];
      if (s.y + s.r < (float)y || s.y - s.r >= (float)y1) continue;
      if (s.x + s.r < 0.0f || s.x - s.r >= (float)width_) continue;
      g.fillCircle({s.x, s.y}, s.r, s.color);
    }
  };
  drawSprites(smokeSprites_, smokeSpriteCount_, smokeOrder_, smokeStart_,
              smokeMaxR_);
  drawSprites(farSprites_, farSpriteCount_, farOrder_, farStart_, farMaxR_);
  drawSprites(nearSprites_, nearSpriteCount_, nearOrder_, nearStart_, nearMaxR_);
  drawSprites(seasonSprites_, seasonSpriteCount_, seasonOrder_, seasonStart_,
              seasonMaxR_);
  drawSprites(modelSprites_, modelSpriteCount_, modelOrder_, modelStart_,
              modelMaxR_);
  // Rain streaks in front of the scene and the snow.
  for (int i = 0; i < rainSegCount_; i++) {
    const RainSeg &r = rainSegs_[i];
    const float ya = r.y0 < r.y1 ? r.y0 : r.y1;
    const float yb = r.y0 < r.y1 ? r.y1 : r.y0;
    if (yb < (float)y || ya >= (float)y1) continue;
    const float xa = r.x0 < r.x1 ? r.x0 : r.x1;
    const float xb = r.x0 < r.x1 ? r.x1 : r.x0;
    if (xb < 0.0f || xa >= (float)width_) continue;
    g.drawLine((int)r.x0, (int)r.y0, (int)r.x1, (int)r.y1, r.color);
    if (r.width > 1) {
      g.drawLine((int)r.x0 + 1, (int)r.y0, (int)r.x1 + 1, (int)r.y1, r.color);
    }
  }
  // Lightning bolt: jagged screen-space polyline, fading with the flash.
  if (boltPoints_ > 1 && flash_ > 0.03f) {
    const int a = (int)(clampf(flash_, 0.0f, 1.0f) * 255.0f);
    const Color c = makeColor(228, 236, 255, a);
    for (int i = 0; i + 1 < boltPoints_; i++) {
      const float ya = boltY_[i] < boltY_[i + 1] ? boltY_[i] : boltY_[i + 1];
      const float yb = boltY_[i] < boltY_[i + 1] ? boltY_[i + 1] : boltY_[i];
      if (yb < (float)y || ya >= (float)y1) continue;
      g.drawLine((int)boltX_[i], (int)boltY_[i], (int)boltX_[i + 1], (int)boltY_[i + 1], c);
      g.drawLine((int)boltX_[i] + 1, (int)boltY_[i], (int)boltX_[i + 1] + 1,
                 (int)boltY_[i + 1], c);
    }
  }
  if (overlayReady_) {
    // One ARGB4444 sprite row per screen row; only the strip's rows.
    g.setBlendMode(BlendMode::ALPHA);
    g.setAntialias(false);
    g.setOpacity(255);
    const Rect part{0, y, (int)width_, rows};
    g.drawImage(overlayTex_, part, part);
  } else {
    drawStatic(g);
  }
}

}  // namespace app
