#include "key_touchkey.hpp"

#include "touchkey.h"

namespace key {
namespace {

class TouchKeyKey final : public Key {
 public:
  const char *name() const override { return "touchkey"; }

 protected:
  bool initHardware() override {
    touchkey_config_t c = {};
    c.threshold = config().threshold;
    c.debounce_active = config().debounce_active;
    c.debounce_inactive = config().debounce_inactive;
    c.long_press_ms = config().long_ms;
    c.short_press_ms = config().short_ms;  // iot_button click window; gestures use key::Key
    return touchkey_init_with_config(&c) == ESP_OK;
  }

  bool samplePressed() override {
    touchkey_poll();
    (void)touchkey_take_events();  // ignore iot_button flags; use FSM state
    touchkey_status_t st = {};
    touchkey_get_status(&st);
    return st.active;
  }
};

TouchKeyKey &instance() {
  static TouchKeyKey k;
  return k;
}

}  // namespace

Key &touchKey() { return instance(); }

}  // namespace key
