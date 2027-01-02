#ifndef BSP_KEY_HPP
#define BSP_KEY_HPP

// Standard key API: converts the debounced pressed state reported by a
// platform::KeyDriver into application gesture events (SHORT / LONG / LONG3S /
// RELEASE). Hardware specific timing/threshold values come from the board's
// board_config.h and are passed in Config by the board runtime.

#include <cstdint>

namespace key {

enum Event : uint32_t {
  NONE = 0,
  SHORT = 1u << 0,
  LONG = 1u << 1,
  LONG3S = 1u << 2,
  RELEASE = 1u << 3,
};

struct Config {
  uint32_t threshold = 80;
  uint8_t debounce_active = 2;
  uint8_t debounce_inactive = 2;
  uint32_t long_ms = 800;
  uint32_t long3s_ms = 3000;
  uint32_t short_ms = 200;
};

class Key {
 public:
  const char *name() const;
  bool init(const Config &cfg);
  void poll();
  uint32_t takeEvents();
  bool pressed() const { return active_; }
  bool configureDeepSleepWakeup();

 private:
  Config cfg_{};
  bool active_ = false;
  bool wasActive_ = false;
  int64_t downUs_ = 0;
  bool firedLong_ = false;
  bool firedLong3s_ = false;
  uint32_t events_ = 0;
};

// The board's primary key instance (gesture state machine).
Key &primaryKey();

}  // namespace key

#endif  // BSP_KEY_HPP
