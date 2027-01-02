#ifndef PLATFORM_KEY_DRIVER_HPP
#define PLATFORM_KEY_DRIVER_HPP

// Portable key hardware driver interface (base class).
// A concrete key backend (drivers/key/esp32_touch) only reports the debounced
// pressed state; the standard gesture layer (board::key) sits above it in BSP.

#include <cstdint>

namespace platform {

struct KeyHardwareConfig {
  uint32_t threshold = 80;
  uint8_t debounce_active = 2;
  uint8_t debounce_inactive = 2;
  uint32_t long_ms = 800;
  uint32_t short_ms = 200;
};

class KeyDriver {
 public:
  virtual ~KeyDriver() = default;

  virtual const char *name() const = 0;
  virtual bool init(const KeyHardwareConfig &cfg) = 0;
  virtual bool samplePressed() = 0;
  // Optional: configure hardware as a deep-sleep wake source.
  virtual bool configureDeepSleepWakeup(uint32_t threshold) {
    (void)threshold;
    return false;
  }
};

KeyDriver *keyDriver();
void setKeyDriver(KeyDriver *drv);

}  // namespace platform

#endif  // PLATFORM_KEY_DRIVER_HPP
