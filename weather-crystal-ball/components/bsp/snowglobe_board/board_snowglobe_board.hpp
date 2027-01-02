#ifndef BOARD_SNOWGLOBE_BOARD_HPP
#define BOARD_SNOWGLOBE_BOARD_HPP

// Concrete board "snowglobe_board": minimal ESP32-S3 dev board + BOE 1.8"
// 360x360 ST77916 QSPI panel + GPIO6 copper-foil TouchKey + MPU6050 IMU.
// Selected by Kconfig SNOWGLOBE_BOARD_SNOWGLOBE_BOARD (bring-up setup).

#include "base_board.hpp"

namespace board {

const BoardDescriptor &snowglobeBoardDescriptor();

}  // namespace board

#endif  // BOARD_SNOWGLOBE_BOARD_HPP
