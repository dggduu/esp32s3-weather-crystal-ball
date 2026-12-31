#ifndef APP_SEASONS_HPP
#define APP_SEASONS_HPP

// Four-season environment layer. A season changes the ground, snow cover,
// foliage tint, seasonal particles and the simulated weather sequence. It is
// independent of time of day and weather; the scene composes
// time -> season -> weather.

#include <cstdint>

#include "shapoco/gfx3d/gfx3d.hpp"

namespace app {

namespace g3 = shapoco::gfx3d;

enum class Season : uint8_t { Spring, Summer, Autumn, Winter, Count };

struct SeasonLook {
  float snowCover = 1.0f;  // 0 no snow .. 1 full winter snow
  float leafCover = 0.0f;  // ground leaf litter
  float petalRate = 0.0f;  // spring petal particles (0..1)
  float leafRate = 0.0f;   // autumn leaf particles (0..1)

  g3::colorf skyTint = {1.0f, 1.0f, 1.0f, 1.0f};
  g3::colorf lightTint = {1.0f, 1.0f, 1.0f, 1.0f};
  g3::colorf groundTint = {1.0f, 1.0f, 1.0f, 1.0f};
  g3::colorf foliageTint = {1.0f, 1.0f, 1.0f, 1.0f};

  g3::colorf grass = {0.30f, 0.55f, 0.28f, 1.0f};
  g3::colorf soil = {0.38f, 0.30f, 0.22f, 1.0f};
  g3::colorf leaf = {0.78f, 0.44f, 0.16f, 1.0f};

  float tempBase = -4.0f;  // for the simulated weather sequence
};

const SeasonLook &seasonLookFor(Season season);
SeasonLook lerpSeasonLook(const SeasonLook &a, const SeasonLook &b, float t);

const char *seasonName(Season season);
bool parseSeason(const char *name, Season &out);

}  // namespace app

#endif
