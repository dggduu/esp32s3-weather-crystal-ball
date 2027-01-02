// Minimal development board "snowglobe_board":
//   ESP32-S3 dev board + BOE 1.8" 360x360 ST77916 QSPI panel
//   + GPIO6 copper-foil TouchKey (components/drivers/key/esp32_touch)
//   + MPU6050 IMU breakout on I2C GPIO17/18
//
// The shared board runtime (display strip pipeline, frame loop, touch keys,
// IMU task, backlight/standby) lives in board::BspBoard (components/bsp/base_board/bsp_board.*).
// This file only describes what differs on this setup: its identity and the
// IMU sensor driver; there is no battery divider on the dev board.

#include "board_snowglobe_board.hpp"

#include "board_config.h"
#include "bsp_board.hpp"
#include "esp32_touch_key.hpp"
#include "platform/display_driver.hpp"
#include "platform/key_driver.hpp"
#include "st77916_display.hpp"
#include "imu_mpu6050.hpp"

namespace board {
namespace {

class SnowglobeBoard final : public BspBoard {
 public:
  const char *id() const override { return "snowglobe_board"; }
  const char *title() const override {
    return "Snowglobe Board (ESP32-S3 + BOE1.8 ST77916 + TouchKey + MPU6050)";
  }

 protected:
  // IMU breakout soldered on this setup: MPU6050.
  bool addImuDriver(imu::ImuDevice &dev) override {
    return dev.add_driver(imu::mpu6050_driver());
  }
};

}  // namespace


namespace {

drivers::St77916Display &boardDisplay() {
  static const drivers::St77916Config cfg = [] {
    drivers::St77916Config c;
    c.host = BOARD_LCD_HOST;
    c.sclk = BOARD_LCD_SCLK;
    c.d0 = BOARD_LCD_DATA0;
    c.d1 = BOARD_LCD_DATA1;
    c.d2 = BOARD_LCD_DATA2;
    c.d3 = BOARD_LCD_DATA3;
    c.cs = BOARD_LCD_CS;
    c.rst = BOARD_LCD_RST;
    c.bl = BOARD_LCD_BLK;
    c.pwr_en = BOARD_SCR_PWR_EN;
    c.pclk_hz = BOARD_LCD_PCLK_HZ;
    c.width = BOARD_LCD_H_RES;
    c.height = BOARD_LCD_V_RES;
    c.strip_rows = BOARD_LCD_STRIP_ROWS;
    c.blk_on_level = BOARD_LCD_BLK_ON_LEVEL;
    c.pwr_on_level = BOARD_SCR_PWR_EN_ON_LEVEL;
    c.swap_xy = BOARD_LCD_SWAP_XY;
    c.mirror_x = BOARD_LCD_MIRROR_X;
    c.mirror_y = BOARD_LCD_MIRROR_Y;
    return c;
  }();
  static drivers::St77916Display d(cfg);
  return d;
}

}  // namespace

const BoardDescriptor &snowglobeBoardDescriptor() {
  static const BoardDescriptor desc = {
      "snowglobe_board",
      "Snowglobe Board (ESP32-S3 + BOE1.8 ST77916 + TouchKey + MPU6050)",
      []() -> BaseBoard * { return new SnowglobeBoard(); }};
  return desc;
}

void registerSelectedBoard() {
  platform::setDisplay(&boardDisplay());
  platform::setKeyDriver(&drivers::esp32TouchKeyDriver());
  registerBoard(snowglobeBoardDescriptor());
}

}  // namespace board
