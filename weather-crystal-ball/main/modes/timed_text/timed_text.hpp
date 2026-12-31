#ifndef APP_TIMED_TEXT_HPP
#define APP_TIMED_TEXT_HPP

// Timed text messages (CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT): user-configured
// strings stored in NVS and shown periodically as a one-line banner over the
// scene. Configured from the web page ("定时文字") or the Python CLI.

#include <cstdint>

namespace app {

constexpr int TIMED_TEXT_MAX_MESSAGES = 8;
constexpr int TIMED_TEXT_MAX_BYTES = 96;

struct TimedTextConfig {
  bool enabled = false;
  uint16_t intervalMin = 10;  // minutes between messages
  uint16_t durationSec = 8;   // seconds each message stays on screen
  int count = 0;
  char messages[TIMED_TEXT_MAX_MESSAGES][TIMED_TEXT_MAX_BYTES] = {};
};

class TimedText {
 public:
  bool init();
  void get(TimedTextConfig &out) const;
  bool set(const TimedTextConfig &cfg);
  // Load defaults from the active littlefs resource and clear the NVS override.
  bool reloadFromResource();
  void triggerNext();

  // Call once per frame from the app (in Main). Shows the next message when
  // the interval elapsed, advances the active banner, hides it after duration.
  void update(float dt);
  bool active() const { return active_; }
  const char *activeText() const;
  float elapsed() const { return activeT_; }
  float duration() const { return (float)cfg_.durationSec; }

  bool enabled() const { return cfg_.enabled; }
  int nextIndex() const { return nextIdx_; }

 private:
  void load();
  void sanitize(TimedTextConfig &c) const;
  void showNext();

  TimedTextConfig cfg_;
  bool loaded_ = false;
  float sinceLast_ = 0.0f;
  int nextIdx_ = 0;
  bool active_ = false;
  float activeT_ = 0.0f;
  int activeIdx_ = 0;
};

// Global instance shared by the app loop and the web module.
TimedText &timedText();

}  // namespace app

#endif  // APP_TIMED_TEXT_HPP
