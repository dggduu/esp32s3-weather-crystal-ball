#ifndef IMU_MPU6050_HPP
#define IMU_MPU6050_HPP

// MPU6050 driver descriptor (development board IMU).
// Register with ImuDevice::add_driver(imu::mpu6050_driver()).
// Talks to the sensor registers directly over I2C (no external component
// dependency) and only exposes the common LSM6DS3TR-C-compatible feature set.

#include "platform/imu_driver.hpp"

namespace imu {

const DriverDescriptor &mpu6050_driver();

}  // namespace imu

#endif  // IMU_MPU6050_HPP
