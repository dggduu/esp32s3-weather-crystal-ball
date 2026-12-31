# Seasons

The scene composes three independent layers:

```
TimeLook (time of day) -> seasonApply() -> weatherLook() -> final TimeLook
```

- `seasons.hpp/.cpp`: `Season` (Spring, Summer, Autumn, Winter), `SeasonLook`
  palettes, snow cover, leaf cover, particle rates and the simulated-weather
  temperature base.
- `snowglobe.cpp`: `seasonFx_` is interpolated over ~4.5 s; it tints the sky,
  light, ground and foliage, scales tree/drift snow, drives the seasonal
  particles and is passed to `Model::build()` as `snowCover`.
- Ground: four 128x128 seasonal pictures are generated once into PSRAM. The
  active picture (fast internal RAM, `texPixels_`) is blended from the two
  neighbours during a season change; once the fade ends the blending stops.
- Models: `Model::build(..., snowCover)` can omit roof/chimney snow when
  `snowCover <= 0.5` (house and tree do).
- Weather simulation: `simulatedWeather()` picks a season-specific sequence
  and uses `SeasonLook::tempBase`.
- Control: `season spring|summer|autumn|winter|next` command,
  `app::setSeason()`, or a horizontal swipe on the touch screen (right = next,
  left = previous). A tap still cycles the time of day.
- Test mode (`CONFIG_SNOWGLOBE_TEST_MODE`): Kconfig choice
  `SNOWGLOBE_TEST_SEASON_SPRING/SUMMER/AUTUMN/WINTER` (default Winter) picks
  the season shown at boot. `app::setup()` applies it with
  `globe.setSeason(..., true)`; the `season` command still works at runtime.
