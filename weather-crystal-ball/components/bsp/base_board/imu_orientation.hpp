#ifndef IMU_ORIENTATION_HPP
#define IMU_ORIENTATION_HPP

// Compile-time IMU mounting orientation, defined per board in the selected
// board's board_config.h (BOARD_IMU_AXIS_X / _Y / _Z).
//
// Logical body frame B (right-handed, the screen frame at rest):
//   +X = screen right, +Y = screen up, +Z = out of the screen toward the viewer.
// The board picks, for each logical axis, the signed raw sensor axis that
// points along it:  +1/+2/+3 = raw +X/+Y/+Z,  -1/-2/-3 = raw -X/-Y/-Z.
// With R mapping raw sensor vectors to B (v_B = R * v_raw):
//   * the application sample frame is  s = -R * raw  (gravity direction in B),
//     implemented by imu::AxisMapping (invert when the board sign is +),
//   * the angular-rate frame needed by the orbit camera is  w_B = -det(R) * s,
//     i.e. the orbit mount is -det(R) * I (see app.cpp setup()).

#include <cstdint>

#include "platform/imu_types.hpp"

// Only the Kconfig-selected board folder is on the include path, so this
// resolves to that board's board_config.h.
#if __has_include("board_config.h")
#include "board_config.h"
#endif

// Fallback for builds outside the board layer (host tests): raw X/Y/Z aligned
// with B.
#ifndef BOARD_IMU_AXIS_X
#define BOARD_IMU_AXIS_X 1
#endif
#ifndef BOARD_IMU_AXIS_Y
#define BOARD_IMU_AXIS_Y 2
#endif
#ifndef BOARD_IMU_AXIS_Z
#define BOARD_IMU_AXIS_Z 3
#endif

namespace imu {

struct Orientation {
  uint8_t rawAxis[3];  // raw sensor axis index (0=X, 1=Y, 2=Z) for B x/y/z
  int8_t sign[3];      // B_i = sign[i] * raw[rawAxis[i]]
  int8_t det;          // determinant of R: +1 proper, -1 mirrored
  bool valid;          // false when the three config values are not a signed permutation
};

constexpr Orientation makeOrientation(int cfgX, int cfgY, int cfgZ) {
  Orientation o{};
  const int cfg[3] = {cfgX, cfgY, cfgZ};
  int axis[3] = {1, 2, 3};
  bool ok = true;
  for (int i = 0; i < 3; i++) {
    if (cfg[i] == 0 || cfg[i] < -3 || cfg[i] > 3) ok = false;
  }
  if (ok) {
    for (int i = 0; i < 3; i++) {
      axis[i] = cfg[i] > 0 ? cfg[i] : -cfg[i];
      o.sign[i] = cfg[i] > 0 ? 1 : -1;
    }
    if (axis[0] == axis[1] || axis[0] == axis[2] || axis[1] == axis[2]) ok = false;
  }
  if (!ok) {
    // Invalid selection: fall back to the default X/Y/Z alignment.
    axis[0] = 1; axis[1] = 2; axis[2] = 3;
    o.sign[0] = o.sign[1] = o.sign[2] = 1;
  }
  for (int i = 0; i < 3; i++) o.rawAxis[i] = (uint8_t)(axis[i] - 1);
  const int inversions = (axis[0] > axis[1] ? 1 : 0) + (axis[0] > axis[2] ? 1 : 0) +
                         (axis[1] > axis[2] ? 1 : 0);
  o.det = (int8_t)(((inversions & 1) ? -1 : 1) * o.sign[0] * o.sign[1] * o.sign[2]);
  o.valid = ok;
  return o;
}

// The mounting orientation defined by the active board's board_config.h.
constexpr Orientation kScreenOrientation = makeOrientation(
    BOARD_IMU_AXIS_X, BOARD_IMU_AXIS_Y, BOARD_IMU_AXIS_Z);

// imu::AxisMapping (applied by ImuDevice::read to accel and gyro alike) that
// turns raw sensor readings into the application's screen-frame samples:
//   sample = -R * raw   (accelerometer then points along gravity in frame B).
inline AxisMapping axisMappingForOrientation(const Orientation &o) {
  AxisMapping m;
  m.x = o.rawAxis[0];
  m.y = o.rawAxis[1];
  m.z = o.rawAxis[2];
  // out_i = -sign[i] * in[rawAxis[i]]: invert when sign is +1.
  m.invert_x = o.sign[0] > 0;
  m.invert_y = o.sign[1] > 0;
  m.invert_z = o.sign[2] > 0;
  return m;
}

}  // namespace imu

#endif  // IMU_ORIENTATION_HPP
