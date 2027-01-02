#ifndef IMU_DRIVER_HPP
#define IMU_DRIVER_HPP

// Driver plugin interface for imu::ImuDevice.
//
// A concrete driver (mpu6050 now, lsm6ds3tr-c later) implements ImuDriver and
// exports a DriverDescriptor. Board startup registers descriptors with the
// device; the device probes the registered driver(s) on the I2C bus and uses
// the first one whose WHO_AM_I matches.

#include <cstdint>

#include "driver/i2c_master.h"
#include "imu_types.hpp"

namespace imu {

class ImuDriver {
 public:
  virtual ~ImuDriver() = default;

  // Short driver/chip name, e.g. "mpu6050" or "lsm6ds3tr-c".
  virtual const char *name() const = 0;

  // Read one sample. Axes in Sample are sensor-native (device applies
  // Config::axis afterwards). Returns false on I2C/communication failure.
  virtual bool read(Sample &out) = 0;
};

// Creates, probes and configures a driver on the given I2C device handle.
// Returns nullptr when the chip is not present or initialization fails.
using DriverFactory = ImuDriver *(*)(i2c_master_dev_handle_t dev,
                                     uint8_t address, const Config &config);

struct DriverDescriptor {
  const char *name;
  // Candidate 7-bit I2C addresses to probe; 0 marks an unused slot.
  uint8_t addresses[2];
  DriverFactory create;
};

}  // namespace imu

#endif  // IMU_DRIVER_HPP
