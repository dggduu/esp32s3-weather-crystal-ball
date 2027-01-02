#include "key.hpp"

#include "esp_timer.h"
#include "platform/key_driver.hpp"

namespace key {

const char *Key::name() const {
  platform::KeyDriver *drv = platform::keyDriver();
  return drv ? drv->name() : "none";
}

bool Key::init(const Config &cfg) {
  cfg_ = cfg;
  if (cfg_.long3s_ms < cfg_.long_ms) cfg_.long3s_ms = cfg_.long_ms;
  active_ = wasActive_ = false;
  firedLong_ = firedLong3s_ = false;
  events_ = NONE;
  platform::KeyDriver *drv = platform::keyDriver();
  if (!drv) return false;
  platform::KeyHardwareConfig hw{};
  hw.threshold = cfg_.threshold;
  hw.debounce_active = cfg_.debounce_active;
  hw.debounce_inactive = cfg_.debounce_inactive;
  hw.long_ms = cfg_.long_ms;
  hw.short_ms = cfg_.short_ms;
  return drv->init(hw);
}

void Key::poll() {
  platform::KeyDriver *drv = platform::keyDriver();
  if (!drv) return;
  const bool now = drv->samplePressed();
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

bool Key::configureDeepSleepWakeup() {
  platform::KeyDriver *drv = platform::keyDriver();
  return drv && drv->configureDeepSleepWakeup(cfg_.threshold);
}

Key &primaryKey() {
  static Key k;
  return k;
}

}  // namespace key
