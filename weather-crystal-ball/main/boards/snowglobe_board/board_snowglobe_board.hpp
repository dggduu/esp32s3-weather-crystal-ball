#ifndef BOARD_BOE18_MINI_HPP
#define BOARD_BOE18_MINI_HPP

// Concrete board "snowglobe_board": ESP32-S3 minimal dev board + BOE 1.8" 360x360 ST77916 QSPI
// panel + GPIO6 copper-foil TouchKey + MPU6050 IMU (I2C GPIO17/18).
// Selected by Kconfig SNOWGLOBE_BOARD_BOE18_MINI.

#include "board.hpp"

namespace board {

const BoardDescriptor &snowglobeBoardDescriptor();

}  // namespace board

#endif  // BOARD_BOE18_MINI_HPP
