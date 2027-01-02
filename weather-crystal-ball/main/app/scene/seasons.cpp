#include "seasons.hpp"

#include <cstring>

namespace app {

namespace {

const SeasonLook kLooks[(int)Season::Count] = {
    // Spring: light green, melting snow, petals in the air.
    {
        0.35f, 0.00f, 0.80f, 0.00f,
        {0.94f, 1.00f, 1.05f, 1.0f},
        {1.00f, 0.99f, 0.96f, 1.0f},
        {0.98f, 1.00f, 0.94f, 1.0f},
        {0.92f, 1.05f, 0.94f, 1.0f},
        {0.34f, 0.58f, 0.28f, 1.0f},
        {0.38f, 0.31f, 0.23f, 1.0f},
        {0.78f, 0.44f, 0.16f, 1.0f},
        8.0f,
    },
    // Summer: strong green, warm light, no snow.
    {
        0.00f, 0.00f, 0.00f, 0.00f,
        {0.98f, 1.00f, 1.06f, 1.0f},
        {1.04f, 1.00f, 0.93f, 1.0f},
        {1.00f, 1.01f, 0.95f, 1.0f},
        {0.94f, 1.02f, 0.94f, 1.0f},
        {0.27f, 0.58f, 0.23f, 1.0f},
        {0.37f, 0.31f, 0.22f, 1.0f},
        {0.80f, 0.48f, 0.18f, 1.0f},
        22.0f,
    },
    // Autumn: yellow grass, leaf litter, golden light.
    {
        0.00f, 0.75f, 0.00f, 0.90f,
        {1.04f, 0.98f, 0.90f, 1.0f},
        {1.04f, 0.94f, 0.84f, 1.0f},
        {1.02f, 0.97f, 0.88f, 1.0f},
        {0.95f, 0.98f, 0.88f, 1.0f},
        {0.52f, 0.47f, 0.24f, 1.0f},
        {0.40f, 0.31f, 0.21f, 1.0f},
        {0.78f, 0.43f, 0.14f, 1.0f},
        12.0f,
    },
    // Winter: full snow, cool light.
    {
        1.00f, 0.00f, 0.00f, 0.00f,
        {0.94f, 0.98f, 1.06f, 1.0f},
        {0.96f, 0.98f, 1.04f, 1.0f},
        {0.98f, 1.00f, 1.04f, 1.0f},
        {0.92f, 0.98f, 1.00f, 1.0f},
        {0.34f, 0.54f, 0.30f, 1.0f},
        {0.36f, 0.30f, 0.23f, 1.0f},
        {0.78f, 0.44f, 0.16f, 1.0f},
        -4.0f,
    },
};

inline g3::colorf lerpCf(const g3::colorf &a, const g3::colorf &b, float t) {
  return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.0f};
}

}  // namespace

const SeasonLook &seasonLookFor(Season season) {
  const int i = (int)season;
  if (i < 0 || i >= (int)Season::Count) return kLooks[(int)Season::Winter];
  return kLooks[i];
}

SeasonLook lerpSeasonLook(const SeasonLook &a, const SeasonLook &b, float t) {
  SeasonLook r;
  r.snowCover = a.snowCover + (b.snowCover - a.snowCover) * t;
  r.leafCover = a.leafCover + (b.leafCover - a.leafCover) * t;
  r.petalRate = a.petalRate + (b.petalRate - a.petalRate) * t;
  r.leafRate = a.leafRate + (b.leafRate - a.leafRate) * t;
  r.skyTint = lerpCf(a.skyTint, b.skyTint, t);
  r.lightTint = lerpCf(a.lightTint, b.lightTint, t);
  r.groundTint = lerpCf(a.groundTint, b.groundTint, t);
  r.foliageTint = lerpCf(a.foliageTint, b.foliageTint, t);
  r.grass = lerpCf(a.grass, b.grass, t);
  r.soil = lerpCf(a.soil, b.soil, t);
  r.leaf = lerpCf(a.leaf, b.leaf, t);
  r.tempBase = a.tempBase + (b.tempBase - a.tempBase) * t;
  return r;
}

const char *seasonName(Season season) {
  switch (season) {
    case Season::Spring: return "spring";
    case Season::Summer: return "summer";
    case Season::Autumn: return "autumn";
    case Season::Winter: return "winter";
    default: return "winter";
  }
}

bool parseSeason(const char *name, Season &out) {
  if (!name) return false;
  static const struct {
    const char *name;
    Season season;
  } kNames[] = {
      {"spring", Season::Spring}, {"summer", Season::Summer},
      {"autumn", Season::Autumn}, {"fall", Season::Autumn},
      {"winter", Season::Winter},
  };
  for (const auto &e : kNames) {
    if (!std::strcmp(name, e.name)) {
      out = e.season;
      return true;
    }
  }
  return false;
}

}  // namespace app
