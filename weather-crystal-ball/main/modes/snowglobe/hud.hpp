#ifndef APP_HUD_HPP
#define APP_HUD_HPP

// Shadowed, background-free HUD over the snow globe for the round 360x360
// screen: selected city and clock centered at the top, the hourly forecast
// stacked vertically at the bottom with tight row spacing, and the city dots
// at the bottom edge. Text uses a dark drop shadow so the globe stays visible
// between the two groups. It is shown or hidden by a single click on the
// TouchKey and stays visible until toggled again. Cities and their
// hourly forecasts are fixed mock data for now; a real feed only has to
// replace the city table. Selecting a city also supplies that city's current
// weather to the globe (currentWeather()).
//
// Feature gating: the clock only exists with the Time feature; the city
// header, hourly rows, city dots and city switching only exist with the
// Weather feature (Snow-only / Weather disabled have no city UI at all and
// cannot switch cities; the remaining clock and battery are centered on the
// screen). Test mode draws the same city UI with its demo cities.
// The battery indicator is always available.
//
// The HUD is rasterized into a cached ARGB4444 band in off-screen memory and
// only rebuilt when its content changes (city slide, minute tick, show), so
// per-strip drawing is a single clipped image blit.

#include <cstdint>

#include "shapoco/gfx2d/graphics2d.hpp"
#include "weather.hpp"

namespace app {

class Hud {
 public:
  static constexpr int MAX_CITIES = 8;

  struct HourSlot {
    bool valid = false;
    int hour = 0;
    float tempC = 0.0f;
    Sky sky = Sky::Cloudy;
  };
  struct CitySlot {
    char id[12] = {};
    char name[40] = {};
    HourSlot hours[4] = {};
    Weather current;
    bool weatherValid = false;
  };

  // Once at start-up, for a screen of width x height pixels. Returns false
  // when the off-screen band cannot be allocated (the HUD is then skipped).
  bool init(int width, int height);

  // Once per frame: advances the slide/fade and the city switch animation
  // and refreshes the cached band. clockValid is false while the board clock
  // has not been set.
  void update(float dt, bool clockValid, int hour, int minute);

  // Draw one strip of the screen (the same strip app::draw() is drawing).
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows) const;

  // Battery indicator centered at the top: valid=false hides it (board without
  // battery sensing or reading not ready yet). volts is the measured VBAT.
  void setBattery(bool valid, float volts);

  bool visible() const { return open_; }
  void show();
  void hide();
  void toggle() {
    if (open_) hide();
    else show();
  }

  // Test mode: supply a fixed demo city list that is not overwritten by
  // city_store / weather cache and does not write city_store on switch. The
  // demo cities are drawn like normal weather-mode cities.
  void setTestCities(const CitySlot *slots, int n);

  // Switch city by dir (+1 next, -1 previous), wrapping around. No-op when
  // the Weather feature is off (Snow-only / Weather disabled have no city UI).
  void nextCity(int dir);
  const char *cityName() const;
  bool setCityByName(const char *name);
  int cityIndex() const { return city_; }

  // Weather of the selected city's current hour, with the HUD clock for
  // day/night; applied to the globe when the city changes.
  Weather currentWeather() const;

  bool ready() const { return ready_; }

 private:
  void rebuild();
  void drawHud(shapoco::gfx2d::Graphics2D &g);
  void clipArt(shapoco::gfx2d::Graphics2D &g, float x, float y, float w, float h);

  int width_ = 0, height_ = 0;
  float scale_ = 1.0f, cx_ = 0.0f, cy_ = 0.0f;
  int bandTopPx_ = 0, surfaceH_ = 0;
  bool ready_ = false;

  bool open_ = false;
  bool testMode_ = false;
  float progress_ = 0.0f;  // 0 hidden .. 1 shown

  // Dynamic city list + cached forecast from city_store / weather cache.
  CitySlot cities_[MAX_CITIES] = {};
  int count_ = 0;
  int city_ = 0;
  int cityFrom_ = 0;
  int cityDir_ = 1;
  float slideT_ = 1.0f;  // 0..1 city switch animation
  uint32_t cityRev_ = 0xFFFFFFFFu;
  uint32_t weatherRev_ = 0xFFFFFFFFu;
  void refreshCities();
  void refreshWeather();

  bool clockValid_ = false;
  int hour_ = 0, minute_ = 0;
  bool batValid_ = false;
  float batVolts_ = 0.0f;
  int batPct_ = -1;
  bool dirty_ = true;

  void *pixels_ = nullptr;
  void *arena_ = nullptr;
  shapoco::gfx2d::Graphics2D og_ = {};
  shapoco::gfx2d::Surface surf_ = {};
  shapoco::gfx2d::Texture tex_ = {};
  bool texReady_ = false;
};

}  // namespace app

#endif
