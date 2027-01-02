#ifndef APP_WEATHER_HPP
#define APP_WEATHER_HPP

// Weather for the snow globe. Weather is what a provider gives us (for now
// the simulated one in app.cpp, later a network service); WeatherFx is what
// the scene uses: snow and rain, cloud cover, fog, lightning, which way the
// wind blows and how gusty it is. The mapping lives in weather.cpp so a real
// feed only has to fill Weather.

#include <cstdint>

namespace app {

enum class Sky : uint8_t {
  Clear,
  PartlyCloudy,
  Cloudy,
  Fog,
  LightSnow,
  Snow,
  HeavySnow,
  Sleet,
  LightRain,
  Rain,
  HeavyRain,
  Thunder,
};

struct Weather {
  Sky sky = Sky::Snow;
  float tempC = -4.0f;
  float humidity = 0.82f;      // 0..1
  float windMps = 2.0f;        // sustained wind at 10 m
  float windFromDeg = 250.0f;  // meteorological: where the wind comes FROM
  int hour = 21, minute = 30;  // local time, for day/night
  int sunriseMin = 7 * 60 + 20;
  int sunsetMin = 17 * 60 + 10;
  int wmoCode = -1;            // raw Open-Meteo WMO weather code (-1 unknown)
  bool valid = false;          // false: nothing received yet
};

struct WeatherFx {
  float snowfall = 0.62f;  // 0..1 share of the snow particles in use
  float rainfall = 0.0f;   // 0..1 share of the rain streaks in use
  float cloud = 0.75f;     // 0..1 cloud cover (1: overcast)
  float fog = 0.03f;       // 0..1 haze/fog amount
  float lightning = 0.0f;  // 0..1 thunder activity (flash frequency)
  float windX = 0;         // mean drift of the precipitation in 360-space px/s
  float windY = 0;
  float gust = 0.35f;      // 0..1 turbulence
  float daylight = 0;      // 0 night .. 1 day
  bool precipitation = true;
};

WeatherFx weatherToFx(const Weather &w);
Weather defaultWeather();
const char *skyName(Sky s);
const char *skyNameCn(Sky s);
const char *wmoDescCn(int code);
bool parseSky(const char *name, Sky &out);

}  // namespace app

#endif
