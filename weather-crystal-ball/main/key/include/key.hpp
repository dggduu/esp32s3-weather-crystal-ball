#ifndef KEY_HPP
#define KEY_HPP

// Generic key (button / touch pad) abstraction.
//
// A key backend (e.g. the GPIO6 copper-foil TouchKey in main/keys/touchkey/)
// only reports the debounced raw pressed state; this layer turns it into the
// application's gesture events with board-tuned timing:
//   SHORT   released after < long_ms
//   LONG    held >= long_ms (fires once per press)
//   LONG3S  held >= long3s_ms (fires once per press)
//   RELEASE always on release
//
// Tuned hardware parameters (threshold, debounce frames) and gesture timings
// live in the active board's board_config.h (BOARD_KEY_*), so the board layer
// is the only place that knows the key hardware and its calibration.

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
  uint32_t threshold = 80;         // normalized counts (backend specific)
  uint8_t debounce_active = 2;     // FSM frames
  uint8_t debounce_inactive = 2;   // FSM frames
  uint32_t long_ms = 800;          // long press trigger
  uint32_t long3s_ms = 3000;       // very-long press trigger
  uint32_t short_ms = 200;         // backend click-confirm window (iot_button)
};

class Key {
 public:
  virtual ~Key() = default;

  // Backend name, e.g. "touchkey".
  virtual const char *name() const = 0;

  // Initialize the hardware with the tuned configuration. Returns false on
  // failure; poll()/takeEvents() stay safe no-ops afterwards.
  bool init(const Config &cfg);

  // Sample the hardware and update the gesture state. Call once per frame.
  void poll();

  // Atomically return and clear the pending Event bits.
  uint32_t takeEvents();

  // Debounced pressed state from the last poll().
  bool pressed() const { return active_; }

 protected:
  const Config &config() const { return cfg_; }
  // Backend hooks.
  virtual bool initHardware() = 0;
  virtual bool samplePressed() = 0;

 private:
  Config cfg_{};
  bool active_ = false;
  bool wasActive_ = false;
  int64_t downUs_ = 0;
  bool firedLong_ = false;
  bool firedLong3s_ = false;
  uint32_t events_ = 0;
};

}  // namespace key

#endif  // KEY_HPP
