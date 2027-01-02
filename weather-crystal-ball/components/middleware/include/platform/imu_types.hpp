#ifndef IMU_TYPES_HPP
#define IMU_TYPES_HPP

// Common IMU types for the device abstraction.
//
// The abstraction intentionally covers only what the production IMU
// (LSM6DS3TR-C) provides and the application needs: 3-axis accelerometer,
// 3-axis gyroscope, temperature and selectable full-scale ranges over I2C.
// MPU6050-only features (DMP, MotionDriver, aux I2C master, FIFO tricks,
// interrupt pin setup, ...) are deliberately not exposed.

#include <cstdint>

namespace imu {

// Accelerometer full-scale range (g). Both LSM6DS3TR-C and MPU6050 support
// these four ranges.
enum class AccelRange : uint8_t {
  G2 = 0,   // +/-2 g
  G4 = 1,   // +/-4 g
  G8 = 2,   // +/-8 g
  G16 = 3,  // +/-16 g
};

// Gyroscope full-scale range (dps). LSM6DS3TR-C also supports +/-125 dps,
// omitted here because MPU6050 does not; keeping only the common subset
// guarantees the application never depends on an LSM6DS3TR-C-only range.
enum class GyroRange : uint8_t {
  DPS250 = 0,   // +/-250 dps
  DPS500 = 1,   // +/-500 dps
  DPS1000 = 2,  // +/-1000 dps
  DPS2000 = 3,  // +/-2000 dps
};

// Maps sensor axes onto the board/application axes:
//   out_x = (inv_x ? -1 : +1) * in[map_x]
//   out_y = (inv_y ? -1 : +1) * in[map_y]
//   out_z = (inv_z ? -1 : +1) * in[map_z]
// The snowglobe application wants the in-plane gravity direction (x right,
// y down) so snow slides downhill. An accelerometer at rest reports proper
// acceleration (flat face-up -> +Z), i.e. the opposite of the gravity vector;
// the defaults therefore negate all axes. Adjust x/y/z or invert_* if the IMU
// is mounted rotated on the board.
struct AxisMapping {
  uint8_t x = 0;  // 0 = sensor X, 1 = sensor Y, 2 = sensor Z
  uint8_t y = 1;
  uint8_t z = 2;
  bool invert_x = true;
  bool invert_y = true;
  bool invert_z = true;
};

struct Config {
  AccelRange accel_range = AccelRange::G4;    // app shake threshold ~1.75 g
  GyroRange gyro_range = GyroRange::DPS500;   // shake threshold ~6 rad/s
  AxisMapping axis{};
};

// One IMU sample in SI-friendly application units.
struct Sample {
  float ax = 0.0f, ay = 0.0f, az = 0.0f;  // mapped accelerometer, g
  float gx = 0.0f, gy = 0.0f, gz = 0.0f;  // mapped gyroscope, rad/s
  float temperature_c = 0.0f;             // die temperature, deg C
  bool valid = false;
};

inline const char *to_string(AccelRange r) {
  switch (r) {
    case AccelRange::G2: return "+/-2g";
    case AccelRange::G4: return "+/-4g";
    case AccelRange::G8: return "+/-8g";
    case AccelRange::G16: return "+/-16g";
  }
  return "?";
}

inline const char *to_string(GyroRange r) {
  switch (r) {
    case GyroRange::DPS250: return "+/-250dps";
    case GyroRange::DPS500: return "+/-500dps";
    case GyroRange::DPS1000: return "+/-1000dps";
    case GyroRange::DPS2000: return "+/-2000dps";
  }
  return "?";
}

}  // namespace imu

#endif  // IMU_TYPES_HPP
