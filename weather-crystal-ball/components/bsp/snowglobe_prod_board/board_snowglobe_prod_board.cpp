// Production board "snowglobe_prod_board" (电子水晶球):
//   ESP32-S3R8 + BOE 1.8" 360x360 ST77916 QSPI panel
//   + GPIO6 copper-foil TouchKey (components/drivers/key/esp32_touch)
//   + LSM6DS3TR-C IMU on I2C GPIO17/18
//   + VBAT divider on GPIO4 (ADC1 channel 3)
//
// The shared board runtime (display strip pipeline, frame loop, touch keys,
// IMU task, backlight/standby) lives in board::BspBoard (components/bsp/base_board/bsp_board.*).
// This file only describes what differs on this PCB: its identity, the IMU
// sensor driver and the battery voltage measurement.

#include "board_snowglobe_prod_board.hpp"
#include "snow_log.hpp"

#include <cstdio>

#include "board_config.h"
#include "bsp_board.hpp"
#include "esp32_touch_key.hpp"
#include "platform/display_driver.hpp"
#include "platform/key_driver.hpp"
#include "st77916_display.hpp"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "imu_lsm6ds3trc.hpp"

namespace board {
namespace {

class SnowglobeProdBoard final : public BspBoard {
 public:
  const char *id() const override { return "snowglobe_prod_board"; }
  const char *title() const override {
    return "Snowglobe Prod Board (ESP32-S3R8 + BOE1.8 ST77916 + TouchKey + "
           "LSM6DS3TR-C)";
  }

  // Battery sense: GPIO4 / ADC1_CH3, 1:1 divider (VBAT = 2 x pin voltage).
  bool batteryVoltage(float &volts) override {
    if (!initBattery()) return false;
    int sum = 0, ok = 0;
    for (int i = 0; i < BOARD_BAT_SAMPLES; i++) {
      int raw = 0;
      if (adc_oneshot_read(batAdc_, BOARD_BAT_ADC_CHANNEL, &raw) == ESP_OK) {
        sum += raw;
        ok++;
      }
    }
    if (ok == 0) return false;
    const int raw = sum / ok;
    int pinMv = 0;
    if (!batCali_ || adc_cali_raw_to_voltage(batCali_, raw, &pinMv) != ESP_OK) {
      pinMv = raw * 3100 / 4095;  // fallback: ~3.1 V full scale at 12 dB
    }
    volts = (float)pinMv * (float)BOARD_BAT_RATIO_X10 / 10.0f / 1000.0f;
    return true;
  }

 protected:
  // IMU soldered on this board: LSM6DS3TR-C at I2C 0x6A.
  bool addImuDriver(imu::ImuDevice &dev) override {
    return dev.add_driver(imu::lsm6ds3trc_driver());
  }

 private:
  bool initBattery() {
    if (batInit_) return batOk_;
    batInit_ = true;
    adc_oneshot_unit_init_cfg_t unitCfg = {};
    unitCfg.unit_id = BOARD_BAT_ADC_UNIT;
    if (adc_oneshot_new_unit(&unitCfg, &batAdc_) != ESP_OK) {
      SNOW_LOG("board: battery ADC unit init failed\n");
      return false;
    }
    adc_oneshot_chan_cfg_t chanCfg = {};
    chanCfg.atten = BOARD_BAT_ADC_ATTEN;
    chanCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_oneshot_config_channel(batAdc_, BOARD_BAT_ADC_CHANNEL, &chanCfg) !=
        ESP_OK) {
      SNOW_LOG("board: battery ADC channel init failed\n");
      return false;
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t curveCfg = {};
    curveCfg.unit_id = BOARD_BAT_ADC_UNIT;
    curveCfg.chan = BOARD_BAT_ADC_CHANNEL;
    curveCfg.atten = BOARD_BAT_ADC_ATTEN;
    curveCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_curve_fitting(&curveCfg, &batCali_) == ESP_OK) {
      batCaliOk_ = true;
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!batCaliOk_) {
      adc_cali_line_fitting_config_t lineCfg = {};
      lineCfg.unit_id = BOARD_BAT_ADC_UNIT;
      lineCfg.atten = BOARD_BAT_ADC_ATTEN;
      lineCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
      if (adc_cali_create_scheme_line_fitting(&lineCfg, &batCali_) == ESP_OK) {
        batCaliOk_ = true;
      }
    }
#endif
    if (!batCaliOk_) {
      SNOW_LOG(
          "board: battery ADC calibration unavailable, using raw scaling\n");
    }
    batOk_ = true;
    return true;
  }

  adc_oneshot_unit_handle_t batAdc_ = nullptr;
  adc_cali_handle_t batCali_ = nullptr;
  bool batInit_ = false;
  bool batOk_ = false;
  bool batCaliOk_ = false;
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

const BoardDescriptor &snowglobeProdBoardDescriptor() {
  static const BoardDescriptor desc = {
      "snowglobe_prod_board",
      "Snowglobe Prod Board (ESP32-S3R8 + BOE1.8 ST77916 + TouchKey + "
      "LSM6DS3TR-C)",
      []() -> BaseBoard * { return new SnowglobeProdBoard(); }};
  return desc;
}

void registerSelectedBoard() {
  platform::setDisplay(&boardDisplay());
  platform::setKeyDriver(&drivers::esp32TouchKeyDriver());
  registerBoard(snowglobeProdBoardDescriptor());
}

}  // namespace board
