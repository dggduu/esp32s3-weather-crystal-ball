#ifndef IMU_DEVICE_HPP
#define IMU_DEVICE_HPP

// Generic IMU device: owns the I2C bus and a registry of sensor drivers.
//
// Usage (board bring-up):
//   imu::ImuDevice imu;
//   imu.add_driver(imu::mpu6050_driver());   // dev board MPU6050
//   // production board: imu.add_driver(imu::lsm6ds3trc_driver());
//   if (imu.init(I2C_NUM_0, GPIO_NUM_17, GPIO_NUM_18, 400000, cfg)) { ... }
//   imu::Sample sample;
//   if (imu.read(sample)) { ... }
//
// The caller talks only to ImuDevice/ImuDriver types; swapping MPU6050 for
// LSM6DS3TR-C only requires registering a different DriverDescriptor.

#include <cstdint>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "platform/imu_driver.hpp"
#include "platform/imu_types.hpp"

namespace imu {

class ImuDevice {
 public:
  static constexpr int MAX_DRIVERS = 4;

  ImuDevice() = default;
  ~ImuDevice();
  ImuDevice(const ImuDevice &) = delete;
  ImuDevice &operator=(const ImuDevice &) = delete;

  // Register a driver descriptor before init(). Returns false if the table is
  // full or the descriptor is invalid. Multiple drivers may be registered; init()
  // probes them in registration order.
  bool add_driver(const DriverDescriptor &desc);

  // Install the I2C master bus on the given pins and probe registered drivers.
  // Returns true when a driver was found and initialized. On failure, the bus
  // stays installed only if it was successfully set up; call deinit() to free.
  bool init(i2c_port_num_t port, gpio_num_t sda, gpio_num_t scl,
            uint32_t clk_hz, const Config &config);

  // Release driver and I2C bus resources.
  void deinit();

  // Read one sample and apply Config::axis mapping. Returns true on success.
  bool read(Sample &out);

  bool ready() const { return driver_ != nullptr; }
  const char *driver_name() const { return driver_ ? driver_->name() : "none"; }

 private:
  void apply_axis_mapping(Sample &s) const;

  DriverDescriptor drivers_[MAX_DRIVERS] = {};
  int driver_count_ = 0;

  ImuDriver *driver_ = nullptr;
  Config config_{};
  i2c_port_num_t port_ = I2C_NUM_0;
  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t dev_ = nullptr;
  bool bus_installed_ = false;
};

}  // namespace imu

#endif  // IMU_DEVICE_HPP
