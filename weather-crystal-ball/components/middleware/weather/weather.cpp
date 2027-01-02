#include "weather.hpp"

#include <cmath>
#include <cstring>

namespace app {

namespace {

float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

struct SkyBase {
  float cloud, fog, snow, rain, lightning;
};

SkyBase baseFor(Sky sky) {
  switch (sky) {
    case Sky::Clear: return {0.12f, 0.00f, 0.00f, 0.00f, 0.00f};
    case Sky::PartlyCloudy: return {0.45f, 0.00f, 0.00f, 0.00f, 0.00f};
    case Sky::Cloudy: return {0.86f, 0.03f, 0.00f, 0.00f, 0.00f};
    case Sky::Fog: return {0.55f, 0.95f, 0.00f, 0.00f, 0.00f};
    case Sky::LightSnow: return {0.66f, 0.04f, 0.34f, 0.00f, 0.00f};
    case Sky::Snow: return {0.80f, 0.03f, 0.64f, 0.00f, 0.00f};
    case Sky::HeavySnow: return {0.95f, 0.06f, 0.96f, 0.00f, 0.00f};
    case Sky::Sleet: return {0.86f, 0.05f, 0.32f, 0.36f, 0.00f};
    case Sky::LightRain: return {0.68f, 0.06f, 0.00f, 0.28f, 0.00f};
    case Sky::Rain: return {0.88f, 0.10f, 0.00f, 0.60f, 0.00f};
    case Sky::HeavyRain: return {0.96f, 0.13f, 0.00f, 0.92f, 0.00f};
    case Sky::Thunder: return {0.99f, 0.12f, 0.00f, 1.00f, 1.00f};
  }
  return {0.80f, 0.03f, 0.64f, 0.00f, 0.00f};
}

float snowfallFor(const Weather &w, SkyBase base) {
  float s = base.snow;
  // Warm air melts what falls as snow; the melt water becomes rain.
  if (w.tempC > 1.5f) {
    s *= clampf(1.0f - (w.tempC - 1.5f) * 0.22f, 0.15f, 1.0f);
  }
  // Very cold air holds little moisture.
  if (w.tempC < -18.0f) s *= clampf(1.0f - (-18.0f - w.tempC) * 0.025f, 0.45f, 1.0f);
  // Above 90 % humidity the snow gets heavier.
  if (w.humidity > 0.9f) s *= 1.0f + clampf((w.humidity - 0.9f) * 4.0f, 0.0f, 0.25f);
  return clampf(s, 0.0f, 1.0f);
}

float gustFor(Sky sky, float windMps) {
  float g = 0.15f;
  switch (sky) {
    case Sky::Clear: g = 0.10f; break;
    case Sky::PartlyCloudy: g = 0.16f; break;
    case Sky::Cloudy: g = 0.24f; break;
    case Sky::Fog: g = 0.12f; break;
    case Sky::LightSnow: g = 0.30f; break;
    case Sky::Snow: g = 0.42f; break;
    case Sky::HeavySnow: g = 0.62f; break;
    case Sky::Sleet: g = 0.45f; break;
    case Sky::LightRain: g = 0.24f; break;
    case Sky::Rain: g = 0.36f; break;
    case Sky::HeavyRain: g = 0.58f; break;
    case Sky::Thunder: g = 0.85f; break;
  }
  return clampf(g + windMps * 0.03f, 0.0f, 1.0f);
}

float daylightFor(const Weather &w) {
  const float t = (float)(w.hour * 60 + w.minute);
  const float rise = (float)w.sunriseMin, set = (float)w.sunsetMin;
  const float ramp = 45.0f;
  const float up = clampf((t - (rise - ramp)) / ramp, 0.0f, 1.0f);
  const float down = clampf(((set + ramp) - t) / ramp, 0.0f, 1.0f);
  return clampf(up < down ? up : down, 0.0f, 1.0f);
}

}  // namespace

WeatherFx weatherToFx(const Weather &w) {
  const SkyBase base = baseFor(w.sky);
  WeatherFx fx;
  fx.snowfall = snowfallFor(w, base);
  fx.rainfall = clampf(base.rain, 0.0f, 1.0f);
  // Snow melted by warm air leaves a little extra rain.
  if (w.tempC > 1.5f && base.snow > 0.0f) {
    fx.rainfall = clampf(fx.rainfall + (base.snow - fx.snowfall) * 0.7f, 0.0f, 1.0f);
  }
  fx.cloud = clampf(base.cloud, 0.0f, 1.0f);
  fx.fog = clampf(base.fog * (w.humidity > 0.85f ? 1.0f : w.humidity / 0.85f), 0.0f, 1.0f);
  fx.lightning = clampf(base.lightning, 0.0f, 1.0f);
  // The wind blows toward windFromDeg + 180; screen x is east, y is south.
  const float toward = (w.windFromDeg + 180.0f) * 3.14159265f / 180.0f;
  // The drift of the flakes in the 360 px globe, with a little room so a
  // gale visibly leans the snow.
  const float speed = clampf(4.0f + w.windMps * 8.0f, 0.0f, 46.0f);
  fx.windX = std::cos(toward) * speed;
  fx.windY = std::sin(toward) * speed;
  fx.gust = gustFor(w.sky, w.windMps);
  fx.daylight = daylightFor(w);
  fx.precipitation = fx.snowfall > 0.02f || fx.rainfall > 0.02f;
  return fx;
}

Weather defaultWeather() {
  // Default before any network weather arrives: clear sunny daytime.
  Weather w;
  w.sky = Sky::Clear;
  w.tempC = 12.0f;
  w.humidity = 0.45f;
  w.windMps = 2.0f;
  w.windFromDeg = 250.0f;
  w.hour = 12;
  w.minute = 0;
  w.sunriseMin = 6 * 60;
  w.sunsetMin = 18 * 60;
  w.valid = true;
  return w;
}

const char *skyName(Sky s) {
  switch (s) {
    case Sky::Clear: return "clear";
    case Sky::PartlyCloudy: return "partly-cloudy";
    case Sky::Cloudy: return "cloudy";
    case Sky::Fog: return "fog";
    case Sky::LightSnow: return "light-snow";
    case Sky::Snow: return "snow";
    case Sky::HeavySnow: return "heavy-snow";
    case Sky::Sleet: return "sleet";
    case Sky::LightRain: return "light-rain";
    case Sky::Rain: return "rain";
    case Sky::HeavyRain: return "heavy-rain";
    case Sky::Thunder: return "thunder";
  }
  return "snow";
}

const char *skyNameCn(Sky s) {
  switch (s) {
    case Sky::Clear: return "晴";
    case Sky::PartlyCloudy: return "多云";
    case Sky::Cloudy: return "阴";
    case Sky::Fog: return "雾";
    case Sky::LightSnow: return "小雪";
    case Sky::Snow: return "雪";
    case Sky::HeavySnow: return "大雪";
    case Sky::Sleet: return "雨夹雪";
    case Sky::LightRain: return "小雨";
    case Sky::Rain: return "雨";
    case Sky::HeavyRain: return "大雨";
    case Sky::Thunder: return "雷暴";
  }
  return "雪";
}

// WMO weather code (Open-Meteo weather_code) -> Chinese description.
// Full table from the WMO 4677 / Open-Meteo documentation.
const char *wmoDescCn(int code) {
  switch (code) {
    case 0: return "晴";
    case 1: return "晴间多云";
    case 2: return "多云";
    case 3: return "阴";
    case 45: return "雾";
    case 48: return "雾凇";
    case 51: return "小毛毛雨";
    case 53: return "毛毛雨";
    case 55: return "大毛毛雨";
    case 56: return "冻毛毛雨";
    case 57: return "强冻毛毛雨";
    case 61: return "小雨";
    case 63: return "中雨";
    case 65: return "大雨";
    case 66: return "冻雨";
    case 67: return "强冻雨";
    case 71: return "小雪";
    case 73: return "中雪";
    case 75: return "大雪";
    case 77: return "雪粒";
    case 80: return "小阵雨";
    case 81: return "阵雨";
    case 82: return "强阵雨";
    case 85: return "小阵雪";
    case 86: return "大阵雪";
    case 95: return "雷阵雨";
    case 96: return "雷阵雨伴小冰雹";
    case 99: return "雷阵雨伴大冰雹";
    default: return "多云";
  }
}

bool parseSky(const char *name, Sky &out) {
  static const struct {
    const char *name;
    Sky sky;
  } kNames[] = {
      {"clear", Sky::Clear},        {"sunny", Sky::Clear},
      {"sun", Sky::Clear},          {"partly-cloudy", Sky::PartlyCloudy},
      {"partly", Sky::PartlyCloudy}, {"clouds", Sky::PartlyCloudy},
      {"cloudy", Sky::Cloudy},      {"overcast", Sky::Cloudy},
      {"cloud", Sky::Cloudy},       {"fog", Sky::Fog},
      {"foggy", Sky::Fog},          {"mist", Sky::Fog},
      {"haze", Sky::Fog},           {"light-snow", Sky::LightSnow},
      {"lightsnow", Sky::LightSnow}, {"snowy", Sky::Snow},
      {"snow", Sky::Snow},          {"heavy-snow", Sky::HeavySnow},
      {"heavysnow", Sky::HeavySnow}, {"storm", Sky::HeavySnow},
      {"sleet", Sky::Sleet},        {"light-rain", Sky::LightRain},
      {"lightrain", Sky::LightRain}, {"drizzle", Sky::LightRain},
      {"rain", Sky::Rain},          {"rainy", Sky::Rain},
      {"moderate-rain", Sky::Rain}, {"heavy-rain", Sky::HeavyRain},
      {"heavyrain", Sky::HeavyRain}, {"downpour", Sky::HeavyRain},
      {"thunder", Sky::Thunder},    {"thunderstorm", Sky::Thunder},
  };
  for (const auto &e : kNames) {
    if (!std::strcmp(name, e.name)) {
      out = e.sky;
      return true;
    }
  }
  return false;
}

}  // namespace app
