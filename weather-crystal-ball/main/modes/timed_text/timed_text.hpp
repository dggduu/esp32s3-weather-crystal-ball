#ifndef APP_TIMED_TEXT_HPP
#define APP_TIMED_TEXT_HPP

// Timed text reminders (CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT): user-configured
// daily time points (HH:MM) with a message each, stored in NVS and shown as a
// one-line banner at the matching local time once per day (no interval
// looping). Configured from the web page ("定时文字") or the Python CLI.
//
// The instance is shared by the render task (update()/activeBanner()) and the
// HTTP server task (get()/set()/triggerNext()/reloadFromResource()); all
// in-memory state is guarded by a short critical section (mux_), NVS/littlefs
// I/O happens outside the lock.

#include <cstddef>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "shapoco/gfx2d/graphics2d.hpp"

namespace app {

constexpr int TIMED_TEXT_MAX_ENTRIES = 8;
constexpr int TIMED_TEXT_MAX_BYTES = 96;

struct TimedTextEntry {
  uint8_t hour = 8;    // local hour 0..23
  uint8_t minute = 0;  // local minute 0..59
  char text[TIMED_TEXT_MAX_BYTES] = {};
};

struct TimedTextConfig {
  bool enabled = false;
  uint16_t durationSec = 8;  // seconds each reminder stays on screen
  int count = 0;
  TimedTextEntry entries[TIMED_TEXT_MAX_ENTRIES] = {};
};

class TimedText {
 public:
  bool init();
  void get(TimedTextConfig &out) const;
  bool set(const TimedTextConfig &cfg);
  // Load defaults from the active littlefs resource and clear the NVS override.
  bool reloadFromResource();
  // Manual "show next" trigger from the web page / CLI (cycles entries).
  void triggerNext();

  // Call once per frame from the app (in Main). Advances the active banner;
  // `hour`, `minute` and `dayKey` (YYYYMMDD) come from the local wall clock
  // (pass -1/-1/0 when the clock is not synchronized: no scheduled reminders
  // fire, but manual banners still finish). A matching entry fires once per
  // day; several entries at the same minute are queued and shown in order.
  void update(float dt, int hour, int minute, uint32_t dayKey);
  bool active() const;
  // Atomic snapshot of the banner currently on screen (text + timing) so a
  // concurrent set()/reload from the web task cannot tear the drawn string.
  bool activeBanner(char *textOut, size_t textCap, float &elapsed,
                    float &duration) const;

  bool enabled() const;
  int nextIndex() const;

 private:
  void lock() const { portENTER_CRITICAL(&mux_); }
  void unlock() const { portEXIT_CRITICAL(&mux_); }
  void load();
  void sanitize(TimedTextConfig &c) const;
  void startEntryLocked(int index);
  void enqueueLocked(int index);
  void resetRuntimeLocked();

  mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
  TimedTextConfig cfg_;
  bool loaded_ = false;
  int manualIdx_ = 0;
  bool active_ = false;
  int activeIdx_ = -1;
  float activeT_ = 0.0f;
  uint32_t lastFiredDay_[TIMED_TEXT_MAX_ENTRIES] = {};
  int pending_[TIMED_TEXT_MAX_ENTRIES] = {};
  int pendingCount_ = 0;
};

// Global instance shared by the app loop and the web module.
TimedText &timedText();

// One-line banner overlay drawn by the timed-text mode itself (no dependency
// on the optional text overlay mode).
void drawTimedTextBanner(shapoco::gfx2d::Graphics2D &g, int y, int rows,
                         int width, const char *text, float elapsed,
                         float duration);

}  // namespace app

#endif  // APP_TIMED_TEXT_HPP
