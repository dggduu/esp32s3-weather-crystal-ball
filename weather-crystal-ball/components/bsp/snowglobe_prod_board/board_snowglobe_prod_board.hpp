#ifndef BOARD_SNOWGLOBE_PROD_BOARD_HPP
#define BOARD_SNOWGLOBE_PROD_BOARD_HPP

// Concrete board "snowglobe_prod_board": production "电子水晶球" board
// (ESP32-S3R8 + BOE 1.8" 360x360 ST77916 QSPI panel + GPIO6 copper-foil
// TouchKey + LSM6DS3TR-C IMU on I2C GPIO17/18).
// Selected by Kconfig SNOWGLOBE_BOARD_SNOWGLOBE_PROD_BOARD.

#include "base_board.hpp"

namespace board {

const BoardDescriptor &snowglobeProdBoardDescriptor();

}  // namespace board

#endif  // BOARD_SNOWGLOBE_PROD_BOARD_HPP
