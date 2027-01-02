#include "esp32_touch_key.hpp"

#include "touchkey.h"

namespace drivers {
namespace {

class Esp32TouchKey final : public platform::KeyDriver {
 public:
  const char *name() const override { return "touchkey"; }

  bool init(const platform::KeyHardwareConfig &cfg) override {
    touchkey_config_t c = {};
    c.threshold = cfg.threshold;
    c.debounce_active = cfg.debounce_active;
    c.debounce_inactive = cfg.debounce_inactive;
    c.long_press_ms = cfg.long_ms;
    c.short_press_ms = cfg.short_ms;
    return touchkey_init_with_config(&c) == ESP_OK;
  }

  bool samplePressed() override {
    touchkey_poll();
    (void)touchkey_take_events();
    touchkey_status_t st = {};
    touchkey_get_status(&st);
    return st.active;
  }

  bool configureDeepSleepWakeup(uint32_t threshold) override {
    return touchkey_config_deep_sleep_wakeup(threshold) == ESP_OK;
  }
};

}  // namespace

platform::KeyDriver &esp32TouchKeyDriver() {
  static Esp32TouchKey k;
  return k;
}

}  // namespace drivers
