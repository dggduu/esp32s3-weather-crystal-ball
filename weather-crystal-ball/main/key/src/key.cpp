#include "key.hpp"

#include "esp_timer.h"

namespace key {

bool Key::init(const Config &cfg) {
  cfg_ = cfg;
  if (cfg_.long3s_ms < cfg_.long_ms) cfg_.long3s_ms = cfg_.long_ms;
  active_ = wasActive_ = false;
  firedLong_ = firedLong3s_ = false;
  events_ = NONE;
  return initHardware();
}

void Key::poll() {
  const bool now = samplePressed();
  const int64_t nowUs = esp_timer_get_time();
  if (now && !wasActive_) {
    downUs_ = nowUs;
    firedLong_ = false;
    firedLong3s_ = false;
  } else if (now && wasActive_) {
    const uint32_t holdMs = (uint32_t)((nowUs - downUs_) / 1000);
    if (!firedLong_ && holdMs >= cfg_.long_ms) {
      firedLong_ = true;
      events_ |= LONG;
    }
    if (!firedLong3s_ && holdMs >= cfg_.long3s_ms) {
      firedLong3s_ = true;
      events_ |= LONG3S;
    }
  } else if (!now && wasActive_) {
    const uint32_t holdMs = (uint32_t)((nowUs - downUs_) / 1000);
    events_ |= RELEASE;
    if (holdMs < cfg_.long_ms) events_ |= SHORT;
  }
  wasActive_ = now;
  active_ = now;
}

uint32_t Key::takeEvents() {
  const uint32_t ev = events_;
  events_ = NONE;
  return ev;
}

}  // namespace key
