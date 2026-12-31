#ifndef IMU_MPU6050_HPP
#define IMU_MPU6050_HPP

// MPU6050 driver descriptor (development board IMU).
// Register with ImuDevice::add_driver(imu::mpu6050_driver()).
// Wraps the added espressif/mpu6050 component and only exposes the common
// LSM6DS3TR-C-compatible feature set.

#include "imu_driver.hpp"

namespace imu {

const DriverDescriptor &mpu6050_driver();

}  // namespace imu

#endif  // IMU_MPU6050_HPP
