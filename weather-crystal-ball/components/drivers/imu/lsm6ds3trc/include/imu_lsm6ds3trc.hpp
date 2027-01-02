#ifndef IMU_LSM6DS3TRC_HPP
#define IMU_LSM6DS3TRC_HPP

// LSM6DS3TR-C driver descriptor (production board IMU).
// Register with ImuDevice::add_driver(imu::lsm6ds3trc_driver()).

#include "platform/imu_driver.hpp"

namespace imu {

const DriverDescriptor &lsm6ds3trc_driver();

}  // namespace imu

#endif  // IMU_LSM6DS3TRC_HPP
