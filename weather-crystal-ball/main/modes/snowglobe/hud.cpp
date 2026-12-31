#include "hud.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include "app.hpp"
#include "city_store.hpp"
#include "features.hpp"
#include "sarasa_fonts.hpp"
#include "shapoco/gfx2d/font.hpp"
#include "weather_service.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

constexpr float PI = 3.14159265358979f;

// The same Kconfig feature switches the app uses; the HUD only draws the
// parts that are enabled. City name, hourly rows and city dots all belong to
// the weather feature: Snow-only / Weather disabled builds have no city UI
// (a real-city header and dots are only meaningful with weather data).
constexpr bool kHudShowWeather = CONFIG_SNOWGLOBE_FEATURE_WEATHER;
constexpr bool kHudShowTime = CONFIG_SNOWGLOBE_FEATURE_TIME;

inline Color rgba(uint32_t rgb, int a) {
  return makeColor((int)((rgb >> 16) & 255), (int)((rgb >> 8) & 255), (int)(rgb & 255), a);
}
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float ease(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * (2.0f - t);  // ease out
}

struct Scratch {
  uint8_t ops[64];
  float coords[256];
  vg::PathBuilder b{ops, 64, coords, 256};
};

// Layout in the 360x360 art space of the round screen. There is no panel
// background: text and icons sit directly on the globe with a dark drop
// shadow. City and clock are centered at the top, the four hourly rows are
// centered at the bottom with tight spacing, leaving the middle of the globe
// visible. The city dots sit at the bottom edge.
constexpr float ART = 360.0f;
constexpr float BAND_TOP = 30.0f;  // top of the cached band
constexpr float CX = 180.0f;
constexpr float CY = 180.0f;

// The lens crops the outer rim of the panel, so the HUD is pulled toward the
// screen center while keeping fonts and row spacing unchanged. The original
// layout was slightly asymmetric (battery top 148 px above center, city-dot
// glow 155 px below), so the bottom inset is 7 px larger to leave equal 60 px
// margins at both ends and keep the whole HUD vertically centered.
constexpr float HUD_INSET_TOP = 28.0f;
constexpr float HUD_INSET_BOTTOM = 35.0f;

constexpr float BATTERY_Y = 32.0f + HUD_INSET_TOP;
constexpr float HEADER_Y = 55.0f + HUD_INSET_TOP;
constexpr float CLOCK_Y = 87.0f + HUD_INSET_TOP;
constexpr float ROW_FIRST_Y = 222.0f - HUD_INSET_BOTTOM;
constexpr float ROW_STEP = 26.0f;
// The four row columns are centered around CX (widest hour/temp ink bounds).
constexpr float ROW_HOUR_X = 115.0f;
constexpr float ROW_ICON_X = 156.0f;
constexpr float ROW_COND_X = 199.0f;
constexpr float ROW_TEMP_X = 248.0f;
constexpr float DOTS_Y = 330.0f - HUD_INSET_BOTTOM;
constexpr float SLIDE_SPAN = 236.0f;

// Without the weather feature there is no city block, so the remaining clock
// and battery are centered as one block on the screen.
constexpr float CENTERED_BATTERY_Y = 145.5f;
constexpr float CENTERED_CLOCK_Y = 200.5f;

constexpr uint32_t kShadowRGB = 0x00030a;
constexpr int kShadowAlpha = 200;

const Font kFontBody = &fonts::Sarasa12;
const Font kFontBig = &fonts::Sarasa27;

// Mock city data (no network yet). Each city carries an hourly forecast,
// starting with the current hour; the first hour is also the weather that
// is fed into the globe when the city is selected.
const char *skyShortName(Sky s) {
  // Chinese short condition label shown in each hourly row (Sarasa GB2312).
  return skyNameCn(s);
}

// --- Vector drawing helpers -------------------------------------------------

void strokeSegment(Graphics2D &g, float x0, float y0, float x1, float y1, float width,
                   Color c) {
  Scratch s;
  s.b.moveTo(x0, y0).lineTo(x1, y1);
  g.setStrokeBrush(vg::solidBrush(c));
  g.setStrokeStyle(vg::strokeStyle(width, vg::LineCap::ROUND, vg::LineJoin::ROUND));
  g.strokePath(s.b.path());
}

void drawTextCentered(Graphics2D &g, Font font, Color c, float cx, float cy,
                      const char *str) {
  g.setFont(font);
  g.setTextColor(c);
  const TextMetrics m = g.textMetrics(str);
  const int x = (int)std::lround(cx - 0.5f * (float)m.inkWidth - (float)m.inkX);
  const int y = (int)std::lround(cy - 0.5f * (float)m.inkHeight - (float)m.inkY);
  g.drawString(x, y, str);
}

// --- City indicator dots ----------------------------------------------------

void drawDots(Graphics2D &g, int active, int count) {
  if (count <= 0) return;
  const float step = count > 5 ? 8.5f : 10.0f;
  const float startX = CX - 0.5f * step * (float)(count - 1);
  for (int i = 0; i < count; i++) {
    const float x = startX + step * (float)i;
    if (i == active) {
      g.fillCircle({x, DOTS_Y}, 5.2f, rgba(0xffd98a, 44));
      g.fillCircle({x + 0.8f, DOTS_Y + 0.8f}, 3.0f, rgba(kShadowRGB, 150));
      g.fillCircle({x, DOTS_Y}, 3.0f, rgba(0xffe3a6, 235));
    } else {
      g.fillCircle({x + 0.8f, DOTS_Y + 0.8f}, 1.8f, rgba(kShadowRGB, 130));
      g.fillCircle({x, DOTS_Y}, 1.8f, rgba(0xdce9f8, 150));
    }
  }
}

// --- Weather icons (clean, transparent single-layer glyphs) -----------------
//
// Icons are drawn directly on the globe as single-layer, opaque glyphs: no
// panel, no outer border, no dark outline. Only the shape itself is painted, so
// the globe shows through everywhere else and the icon stays crisp and clean.
// Bright, saturated colors keep them legible over the dark night sky and the
// blue-grey snow/roofs.

void drawCloudShape(Graphics2D &g, float cx, float cy, float s, Color fill, Color shade) {
  g.fillCircle({cx - 5.2f * s, cy + 0.8f * s}, 4.0f * s, fill);
  g.fillCircle({cx - 0.8f * s, cy - 1.8f * s}, 5.1f * s, fill);
  g.fillCircle({cx + 4.4f * s, cy + 0.6f * s}, 4.0f * s, fill);
  g.fillRoundRect(RectF{cx - 9.0f * s, cy + 0.2f * s, 18.0f * s, 4.6f * s}, 2.3f * s, fill);
  g.fillRoundRect(RectF{cx - 6.0f * s, cy + 2.5f * s, 12.0f * s, 1.9f * s}, 0.95f * s, shade);
}

void drawCloudIcon(Graphics2D &g, float cx, float cy, float s, Color fill, Color shade) {
  drawCloudShape(g, cx, cy, s, fill, shade);
}

void drawDotIcon(Graphics2D &g, float cx, float cy, float r) {
  g.fillCircle({cx, cy}, r, rgba(0xffffff, 255));
}

void drawSunIcon(Graphics2D &g, float cx, float cy, float r) {
  const Color core = rgba(0xffdf4a, 255);
  const Color hi = rgba(0xfff7c2, 255);
  const Color rays = rgba(0xffc93a, 255);
  for (int i = 0; i < 8; i++) {
    const float a = PI * 0.25f * (float)i + PI * 0.125f;
    const float r0 = r * 1.34f, r1 = r * 1.86f;
    strokeSegment(g, cx + std::cos(a) * r0, cy + std::sin(a) * r0,
                  cx + std::cos(a) * r1, cy + std::sin(a) * r1, 1.7f, rays);
  }
  g.fillCircle({cx, cy}, r, core);
  g.fillCircle({cx - r * 0.28f, cy - r * 0.28f}, r * 0.42f, hi);
}

void drawDropIcon(Graphics2D &g, float x, float y, float len) {
  const float x1 = x - len * 0.40f, y1 = y + len;
  strokeSegment(g, x, y, x1, y1, 2.1f, rgba(0x5cc8ff, 255));
  strokeSegment(g, x - len * 0.10f, y + len * 0.25f, x1 + len * 0.10f, y + len * 0.75f,
                0.6f, rgba(0xdff5ff, 235));
}

struct FlakeSpec {
  float x, y, r;
};

void drawFlakes(Graphics2D &g, const FlakeSpec *fs, int n) {
  const Color c = rgba(0xffffff, 255);
  for (int f = 0; f < n; f++) {
    for (int i = 0; i < 3; i++) {
      const float a = PI * (float)i / 3.0f;
      const float dx = std::cos(a) * fs[f].r, dy = std::sin(a) * fs[f].r;
      strokeSegment(g, fs[f].x - dx, fs[f].y - dy, fs[f].x + dx, fs[f].y + dy, 1.35f, c);
    }
    g.fillCircle({fs[f].x, fs[f].y}, 1.1f, c);
  }
}

void drawFogIcon(Graphics2D &g, float cx, float cy) {
  const Color c = rgba(0xcfeeff, 255);
  const float y0 = cy - 7.5f, gap = 5.0f;
  const float half[4] = {7.0f, 9.0f, 8.0f, 5.0f};
  const float off[4] = {-0.5f, 0.0f, -1.0f, 0.0f};
  for (int i = 0; i < 4; i++) {
    const float y = y0 + gap * (float)i;
    strokeSegment(g, cx + off[i] - half[i], y, cx + off[i] + half[i], y, 1.6f, c);
  }
}

void drawBoltIcon(Graphics2D &g, float cx, float cy) {
  Scratch s;
  s.b.moveTo(cx + 1.9f, cy + 1.6f)
      .lineTo(cx - 2.4f, cy + 6.2f)
      .lineTo(cx + 0.7f, cy + 6.2f)
      .lineTo(cx - 1.6f, cy + 10.6f);
  g.setStrokeBrush(vg::solidBrush(rgba(0xffd23f, 255)));
  g.setStrokeStyle(vg::strokeStyle(2.3f, vg::LineCap::ROUND, vg::LineJoin::ROUND));
  g.strokePath(s.b.path());
}

void drawWeatherIcon(Graphics2D &g, Sky sky, float cx, float cy) {
  const Color cloudFill = rgba(0xffffff, 255);
  const Color cloudShade = rgba(0xa9c9ec, 255);
  switch (sky) {
    case Sky::Clear:
      drawSunIcon(g, cx, cy, 4.5f);
      return;
    case Sky::PartlyCloudy:
      drawSunIcon(g, cx + 4.2f, cy - 4.0f, 2.9f);
      drawCloudIcon(g, cx - 1.8f, cy + 2.6f, 0.82f, cloudFill, cloudShade);
      return;
    case Sky::Cloudy:
      drawCloudIcon(g, cx, cy, 0.98f, cloudFill, cloudShade);
      return;
    case Sky::Fog:
      drawFogIcon(g, cx, cy);
      return;
    case Sky::LightSnow:
      drawCloudIcon(g, cx, cy - 3.4f, 0.86f, cloudFill, cloudShade);
      drawDotIcon(g, cx - 2.6f, cy + 4.6f, 1.5f);
      drawDotIcon(g, cx + 3.2f, cy + 6.8f, 1.2f);
      return;
    case Sky::Snow: {
      drawCloudIcon(g, cx, cy - 3.6f, 0.86f, cloudFill, cloudShade);
      const FlakeSpec fs[] = {{cx - 3.2f, cy + 5.4f, 2.0f}, {cx + 3.6f, cy + 7.2f, 1.6f}};
      drawFlakes(g, fs, 2);
      return;
    }
    case Sky::HeavySnow: {
      drawCloudIcon(g, cx, cy - 4.0f, 0.84f, cloudFill, cloudShade);
      const FlakeSpec fs[] = {{cx - 5.4f, cy + 5.0f, 1.5f},
                              {cx, cy + 7.4f, 1.5f},
                              {cx + 5.4f, cy + 5.0f, 1.5f}};
      drawFlakes(g, fs, 3);
      return;
    }
    case Sky::Sleet: {
      drawCloudIcon(g, cx, cy - 3.4f, 0.86f, cloudFill, cloudShade);
      drawDropIcon(g, cx - 2.8f, cy + 3.1f, 4.4f);
      const FlakeSpec fs[] = {{cx + 3.8f, cy + 6.0f, 1.7f}};
      drawFlakes(g, fs, 1);
      return;
    }
    case Sky::LightRain:
      drawCloudIcon(g, cx, cy - 3.4f, 0.86f, cloudFill, cloudShade);
      drawDropIcon(g, cx + 1.0f, cy + 2.9f, 5.0f);
      return;
    case Sky::Rain:
      drawCloudIcon(g, cx, cy - 3.4f, 0.86f, cloudFill, cloudShade);
      drawDropIcon(g, cx - 3.8f, cy + 2.9f, 5.0f);
      drawDropIcon(g, cx + 3.8f, cy + 2.9f, 5.0f);
      return;
    case Sky::HeavyRain:
      drawCloudIcon(g, cx, cy - 3.8f, 0.84f, cloudFill, cloudShade);
      drawDropIcon(g, cx - 6.2f, cy + 2.8f, 5.2f);
      drawDropIcon(g, cx + 0.0f, cy + 3.1f, 5.4f);
      drawDropIcon(g, cx + 6.2f, cy + 2.8f, 5.2f);
      return;
    case Sky::Thunder:
      drawCloudIcon(g, cx, cy - 4.4f, 0.84f, cloudFill, cloudShade);
      drawBoltIcon(g, cx, cy);
      return;
  }
}

// --- Dynamic content --------------------------------------------------------

// City name with the warm location dot, the whole block centered on CX.
void drawCityName(Graphics2D &g, const Hud::CitySlot &city, float dx) {
  g.setFont(kFontBody);
  const char *label = city.name[0] ? city.name : "--";
  const TextMetrics m = g.textMetrics(label);
  const float dotR = 4.4f;
  const float gap = 7.0f;
  const float blockW = dotR * 2.0f + gap + (float)m.inkWidth;
  const float x0 = CX + dx - blockW * 0.5f;
  const float cy = HEADER_Y;
  g.fillCircle({x0 + dotR, cy}, dotR, rgba(0xffd98a, 34));
  g.fillCircle({x0 + dotR, cy}, 2.1f, rgba(0xffe3a6, 235));
  g.setTextColor(rgba(0xf3f9ff, 255));
  const int tx = (int)std::lround(x0 + dotR * 2.0f + gap - (float)m.inkX);
  const int ty = (int)std::lround(cy - 0.5f * (float)m.inkHeight - (float)m.inkY);
  g.drawString(tx, ty, label);
}

// Battery indicator centered horizontally (percentage label + icon as one
// block centered on CX) with its icon top at by.
void drawBatteryIndicator(Graphics2D &g, int pct, float volts, float by) {
  (void)volts;
  constexpr float BW = 20.0f, BH = 11.0f;
  const float BY = by;
  const float BAT_CY = BY + BH * 0.5f;
  constexpr float GAP = 5.0f;
  constexpr float CAP_W = 3.2f;
  const Color outline = rgba(0xf3f9ff, 235);
  const bool low = pct <= 15;
  const Color fill = low ? rgba(0xff6b5a, 255)
                         : (pct <= 35 ? rgba(0xffc65a, 255) : rgba(0xa8f0b0, 245));

  char buf[8];
  std::snprintf(buf, sizeof(buf), "%d%%", pct);
  g.setFont(kFontBody);
  const TextMetrics m = g.textMetrics(buf);
  const float textW = (float)m.inkWidth;
  const float totalW = textW + GAP + BW + CAP_W;
  const float x0 = CX - totalW * 0.5f;
  const float BX = x0 + textW + GAP;

  Scratch s;
  s.b.roundRect(BX, BY, BW, BH, 2.4f, 2.4f);
  g.setStrokeBrush(vg::solidBrush(outline));
  g.setStrokeStyle(vg::strokeStyle(1.6f, vg::LineCap::ROUND, vg::LineJoin::ROUND));
  g.strokePath(s.b.path());
  g.fillRoundRect(RectF{BX + BW + 0.8f, BAT_CY - 2.6f, 2.4f, 5.2f}, 0.9f,
                  outline);
  const float innerX = BX + 2.2f, innerY = BY + 2.2f;
  const float innerW = BW - 4.4f, innerH = BH - 4.4f;
  const float fw = innerW * (float)pct / 100.0f;
  if (fw >= 0.8f) g.fillRoundRect(RectF{innerX, innerY, fw, innerH}, 1.0f, fill);

  g.setTextColor(low ? rgba(0xff8a7a, 255) : rgba(0xf3f9ff, 255));
  const int tx = (int)std::lround(x0 - (float)m.inkX);
  const int ty = (int)std::lround(BAT_CY - 0.5f * (float)m.inkHeight - (float)m.inkY);
  g.drawString(tx, ty, buf);
}

// One hourly forecast row, four columns centered around CX:
// hour | weather icon | condition | temperature.
void drawHourRow(Graphics2D &g, float dx, float cy, const Hud::HourSlot &f) {
  char buf[16];
  if (f.valid) {
    const int h24 = ((f.hour % 24) + 24) % 24;
    std::snprintf(buf, sizeof(buf), "%02d:00", h24);
  } else {
    std::snprintf(buf, sizeof(buf), "--:--");
  }
  drawTextCentered(g, kFontBody, rgba(0xa8c2dd, 255), ROW_HOUR_X + dx, cy, buf);
  drawWeatherIcon(g, f.valid ? f.sky : Sky::Cloudy, ROW_ICON_X + dx, cy);
  drawTextCentered(g, kFontBody, rgba(0xe3eefb, 245), ROW_COND_X + dx, cy,
                   f.valid ? skyShortName(f.sky) : "--");
  if (f.valid) {
    std::snprintf(buf, sizeof(buf), "%d C", (int)std::lround(f.tempC));
  } else {
    std::snprintf(buf, sizeof(buf), "-- C");
  }
  drawTextCentered(g, kFontBody, rgba(0xf7fbff, 255), ROW_TEMP_X + dx, cy, buf);
}

void fillDefaultWeather(Hud::CitySlot &city) {
  const Weather w = defaultWeather();
  city.current = w;
  for (int k = 0; k < 4; k++) {
    Hud::HourSlot &h = city.hours[k];
    h.valid = true;
    h.hour = (w.hour + k) % 24;
    h.tempC = w.tempC;
    h.sky = w.sky;
  }
}

// City header and the four hourly rows stacked underneath; dx slides the whole
// block horizontally during a city change.
void drawCityBlock(Graphics2D &g, const Hud::CitySlot &city, float dx) {
  drawCityName(g, city, dx);
  if (kHudShowWeather) {
    for (int i = 0; i < 4; i++) {
      const float y = ROW_FIRST_Y + ROW_STEP * (float)i;
      drawHourRow(g, dx, y, city.hours[i]);
    }
  }
}

}  // namespace

// --- Hud --------------------------------------------------------------------

bool Hud::init(int width, int height) {
  width_ = width;
  height_ = height;
  scale_ = std::fmin((float)width, (float)height) / ART;
  cx_ = (float)width * 0.5f;
  cy_ = (float)height * 0.5f;
  bandTopPx_ = (int)std::lround(cy_ + (BAND_TOP - 180.0f) * scale_);
  const int bandBottomPx =
      (int)std::lround(cy_ + (360.0f - 180.0f) * scale_);
  surfaceH_ = bandBottomPx - bandTopPx_;
  if (surfaceH_ <= 0 || width_ <= 0) return false;

  pixels_ = platform::alloc((size_t)width_ * (size_t)surfaceH_ * 2u,
                            platform::Memory::LARGE);
  const size_t arenaBytes = Graphics2D::arenaBytes(32768);
  arena_ = platform::alloc(arenaBytes, platform::Memory::LARGE);
  if (!pixels_ || !arena_ || !og_.init(arena_, arenaBytes)) return false;
  surf_ = Surface{PixelFormat::ARGB4444, (int16_t)width_, (int16_t)surfaceH_,
                  (uint32_t)(width_ * 2), pixels_};
  tex_ = surf_.asTexture();
  texReady_ = true;
  dirty_ = true;
  ready_ = true;
  refreshCities();
  refreshWeather();
  return true;
}

void Hud::show() {
  if (!ready_ || open_) return;
  open_ = true;
  dirty_ = true;
}

void Hud::hide() {
  if (!open_) return;
  open_ = false;
  if (slideT_ < 1.0f) {
    slideT_ = 1.0f;
    dirty_ = true;
  }
}

void Hud::setTestCities(const CitySlot *slots, int n) {
  testMode_ = true;
  int cnt = n < MAX_CITIES ? n : MAX_CITIES;
  if (cnt < 0) cnt = 0;
  for (int i = 0; i < MAX_CITIES; i++) {
    cities_[i] = (i < cnt) ? slots[i] : CitySlot{};
  }
  count_ = cnt;
  city_ = 0;
  cityFrom_ = 0;
  cityDir_ = 1;
  slideT_ = 1.0f;
  cityRev_ = city::revision();
  weatherRev_ = weather::cacheRevision();
  dirty_ = true;
}

void Hud::refreshCities() {
  if (testMode_) {
    cityRev_ = city::revision();
    return;
  }
  cityRev_ = city::revision();
  if (!kHudShowWeather) {
    // Snow-only / Weather disabled: there is no city UI and no city weather,
    // so keep the city list empty instead of loading city_store defaults.
    for (int i = 0; i < MAX_CITIES; i++) cities_[i] = CitySlot{};
    count_ = 0;
    city_ = cityFrom_ = 0;
    return;
  }
  city::Snapshot snap;
  city::snapshot(snap);
  bool listChanged = (snap.count != count_);
  if (!listChanged) {
    for (int i = 0; i < count_; i++) {
      if (std::strcmp(cities_[i].id, snap.cities[i].id) ||
          std::strcmp(cities_[i].name, snap.cities[i].name)) {
        listChanged = true;
        break;
      }
    }
  }
  for (int i = 0; i < snap.count && i < MAX_CITIES; i++) {
    const bool same = i < count_ && !std::strcmp(cities_[i].id, snap.cities[i].id);
    if (!same) {
      cities_[i] = CitySlot{};
    }
    std::snprintf(cities_[i].id, sizeof(cities_[i].id), "%s", snap.cities[i].id);
    std::snprintf(cities_[i].name, sizeof(cities_[i].name), "%s", snap.cities[i].name);
  }
  for (int i = snap.count; i < MAX_CITIES; i++) cities_[i] = CitySlot{};
  count_ = snap.count > MAX_CITIES ? MAX_CITIES : snap.count;

  const int newSel = (snap.count > 0) ? (snap.selected < count_ ? snap.selected : 0) : 0;
  if (newSel != city_) {
    cityFrom_ = city_;
    cityDir_ = newSel > city_ ? 1 : -1;
    city_ = newSel;
    slideT_ = 0.0f;
    dirty_ = true;
  }
  if (count_ <= 0) city_ = cityFrom_ = 0;
  if (city_ >= count_) city_ = count_ > 0 ? count_ - 1 : 0;
  if (cityFrom_ >= count_) cityFrom_ = city_;
  if (listChanged) dirty_ = true;
  refreshWeather();
}

void Hud::refreshWeather() {
  if (testMode_) {
    weatherRev_ = weather::cacheRevision();
    return;
  }
  weatherRev_ = weather::cacheRevision();
  if (!kHudShowWeather) {
    // The weather feature is compiled out: no cache lookups, just the
    // built-in defaults (the forecast rows are hidden anyway).
    for (int i = 0; i < count_; i++) fillDefaultWeather(cities_[i]);
    return;
  }
  for (int i = 0; i < count_; i++) {
    CitySlot &c = cities_[i];
    weather::Report r;
    if (weather::cacheGet(c.id, r) && r.valid) {
      c.current = r.current;
      c.weatherValid = true;
      for (int k = 0; k < 4; k++) {
        if (k < r.hourlyCount) {
          c.hours[k].valid = true;
          c.hours[k].hour = r.hourly[k].hour;
          c.hours[k].tempC = r.hourly[k].tempC;
          c.hours[k].sky = r.hourly[k].sky;
        } else {
          c.hours[k] = HourSlot{};
        }
      }
    } else {
      c.weatherValid = false;
      fillDefaultWeather(c);
    }
  }
  dirty_ = true;
}

void Hud::nextCity(int dir) {
  if (!ready_ || !kHudShowWeather || count_ <= 1) return;
  const int step = dir < 0 ? -1 : 1;
  cityFrom_ = city_;
  cityDir_ = step;
  city_ = (city_ + step + count_) % count_;
  slideT_ = 0.0f;
  dirty_ = true;
  if (!testMode_) city::select(cities_[city_].id);
}

const char *Hud::cityName() const {
  if (!kHudShowWeather || city_ < 0 || city_ >= count_) return "";
  return cities_[city_].name;
}

bool Hud::setCityByName(const char *name) {
  if (!name || !kHudShowWeather) return false;
  for (int i = 0; i < count_; i++) {
    if (!strcasecmp(name, cities_[i].name)) {
      if (i != city_) {
        cityFrom_ = city_;
        cityDir_ = i > city_ ? 1 : -1;
        city_ = i;
        slideT_ = 0.0f;
        dirty_ = true;
        if (!testMode_) city::select(cities_[i].id);
      }
      return true;
    }
  }
  return false;
}

Weather Hud::currentWeather() const {
  Weather w;
  if (kHudShowWeather && count_ > 0 && city_ >= 0 && city_ < count_ &&
      cities_[city_].weatherValid) {
    w = cities_[city_].current;
  } else {
    w = defaultWeather();
  }
  if (clockValid_) {
    w.hour = ((hour_ % 24) + 24) % 24;
    w.minute = ((minute_ % 60) + 60) % 60;
  }
  w.valid = true;
  return w;
}

void Hud::setBattery(bool valid, float volts) {
  if (!ready_) return;
  const int pct = valid ? batteryPercent(volts) : -1;
  if (valid == batValid_ && pct == batPct_ && volts == batVolts_) return;
  batValid_ = valid;
  batVolts_ = volts;
  batPct_ = pct;
  dirty_ = true;
}

void Hud::update(float dt, bool clockValid, int hour, int minute) {
  if (!ready_) return;
  if (dt < 0.0f) dt = 0.0f;
  if (dt > 0.1f) dt = 0.1f;

  const uint32_t cr = city::revision();
  if (cr != cityRev_) refreshCities();
  const uint32_t wr = weather::cacheRevision();
  if (wr != weatherRev_) refreshWeather();

  if (clockValid != clockValid_ || (clockValid && (hour != hour_ || minute != minute_))) {
    clockValid_ = clockValid;
    hour_ = hour;
    minute_ = minute;
    dirty_ = true;
  }

  constexpr float SHOW_SECONDS = 0.26f;
  const float target = open_ ? 1.0f : 0.0f;
  const float step = dt / SHOW_SECONDS;
  if (progress_ < target) progress_ = std::fmin(target, progress_ + step);
  else if (progress_ > target) progress_ = std::fmax(target, progress_ - step);

  if (slideT_ < 1.0f) {
    slideT_ = std::fmin(1.0f, slideT_ + dt / 0.24f);
    dirty_ = true;
  }

  if (dirty_ && (open_ || progress_ > 0.0f)) rebuild();
}

void Hud::rebuild() {
  if (!texReady_) return;
  Graphics2D &g = og_;
  g.setTarget(surf_);
  g.resetClipRect();
  g.resetTransform();
  g.clear(rgba(0x000000, 0));
  g.translate(cx_ - 180.0f * scale_, cy_ - 180.0f * scale_ - (float)bandTopPx_);
  g.scale(scale_);
  g.setAntialias(true);
  g.setBlendMode(BlendMode::ALPHA);
  g.setOpacity(255);
  g.clearTextEffects();
  drawHud(g);
  dirty_ = false;
}

void Hud::clipArt(Graphics2D &g, float x, float y, float w, float h) {
  const float tx = cx_ - 180.0f * scale_;
  const float ty = cy_ - 180.0f * scale_ - (float)bandTopPx_;
  const int x0 = (int)std::floor(x * scale_ + tx);
  const int y0 = (int)std::floor(y * scale_ + ty);
  const int x1 = (int)std::ceil((x + w) * scale_ + tx);
  const int y1 = (int)std::ceil((y + h) * scale_ + ty);
  g.setClipRect(x0, y0, x1 - x0, y1 - y0);
}

// Large centered clock: the 27 px font scaled up so the time reads clearly
// from across the room; the drop shadow scales with it.
void drawClockCentered(Graphics2D &g, const char *tbuf, Color shadow, float cy) {
  constexpr float CLOCK_SCALE = 1.4f;
  g.setFont(kFontBig);
  g.setTextColor(rgba(0xf7fbff, 255));
  const TextMetrics m = g.textMetrics(tbuf);
  g.pushState();
  g.translate(CX, cy);
  g.scale(CLOCK_SCALE);
  g.setTextShadow(shadow, 2, 2);
  const int x = (int)std::lround(-0.5f * (float)m.inkWidth - (float)m.inkX);
  const int y = (int)std::lround(-0.5f * (float)m.inkHeight - (float)m.inkY);
  g.drawString(x, y, tbuf);
  g.popState();
}

void Hud::drawHud(Graphics2D &g) {
  // Dark drop shadow under every text instead of a panel background.
  const Color shadow = rgba(kShadowRGB, kShadowAlpha);
  g.setTextShadow(shadow, 1, 1);

  // The city block (header, hourly rows, dots) exists whenever the Weather
  // feature is enabled, including test mode (which supplies demo cities).
  // Without it (Snow-only / Weather disabled) the remaining clock and battery
  // are centered on the screen instead of sitting at the top.
  const bool showCityUi = kHudShowWeather;
  const bool showBattery = batValid_ && batPct_ >= 0;
  const bool showClock = kHudShowTime;
  const float batteryY = showCityUi ? BATTERY_Y
                                    : (showClock ? CENTERED_BATTERY_Y : CY - 5.5f);
  const float clockY = showCityUi ? CLOCK_Y
                                  : (showBattery ? CENTERED_CLOCK_Y : CY);

  // Clock centered under the city header (does not change when swiping cities).
  // The Time Kconfig switch removes it at build time.
  if (showClock) {
    char tbuf[8];
    if (clockValid_) {
      std::snprintf(tbuf, sizeof(tbuf), "%02d:%02d", hour_ % 24, minute_ % 60);
    } else {
      std::snprintf(tbuf, sizeof(tbuf), "--:--");
    }
    drawClockCentered(g, tbuf, shadow, clockY);
    g.setTextShadow(shadow, 1, 1);
  }

  // Battery indicator (base feature; hidden when the board has no battery).
  if (showBattery) drawBatteryIndicator(g, batPct_, batVolts_, batteryY);

  // City header + hourly rows at the bottom, sliding when switching cities.
  // Without the weather feature (Snow-only / Weather disabled) there is no
  // city UI at all: no header, no forecast rows, no city dots. Test mode uses
  // demo cities, so it draws the same city block as normal weather mode.
  if (showCityUi) {
    if (count_ <= 0) {
      CitySlot fallback;
      fillDefaultWeather(fallback);
      drawCityBlock(g, fallback, 0.0f);
      g.clearTextEffects();
      return;
    }
    auto cityAt = [this](int i) -> const CitySlot & {
      if (i < 0) i = 0;
      return cities_[i % MAX_CITIES];
    };
    const int sel = city_ >= 0 && city_ < count_ ? city_ : 0;

    if (slideT_ >= 1.0f || count_ <= 1) {
      drawCityBlock(g, cityAt(sel), 0.0f);
    } else {
      const float t = ease(slideT_);
      const float dir = (float)cityDir_;
      const int from = cityFrom_ >= 0 && cityFrom_ < count_ ? cityFrom_ : sel;
      const CitySlot &oldC = cityAt(from);
      const CitySlot &newC = cityAt(sel);

      g.pushState();
      clipArt(g, 88.0f, 38.0f, 184.0f, 276.0f);
      drawCityBlock(g, oldC, -dir * t * SLIDE_SPAN);
      drawCityBlock(g, newC, dir * (1.0f - t) * SLIDE_SPAN);
      g.popState();
    }

    drawDots(g, sel, count_);
  }
  g.clearTextEffects();
}

void Hud::draw(Graphics2D &g, int y, int rows) const {
  if (!ready_ || !texReady_ || progress_ <= 0.0f) return;
  const float e = ease(progress_);
  const int dy = bandTopPx_ + (int)std::lround((1.0f - e) * (float)surfaceH_);
  int y0 = y < dy ? dy : y;
  const int yEnd = y + rows;
  int y1 = yEnd < dy + surfaceH_ ? yEnd : dy + surfaceH_;
  if (y1 > height_) y1 = height_;
  if (y1 <= y0) return;
  const int sy = y0 - dy;
  g.setBlendMode(BlendMode::ALPHA);
  g.setAntialias(false);
  g.setOpacity((int)clampf(e * 255.0f + 0.5f, 0.0f, 255.0f));
  g.drawImage(tex_, Rect{0, y0, width_, y1 - y0}, Rect{0, sy, width_, y1 - y0});
  g.setOpacity(255);
}

}  // namespace app
