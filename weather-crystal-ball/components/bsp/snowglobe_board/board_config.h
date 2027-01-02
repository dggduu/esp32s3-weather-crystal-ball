#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

// ESP32-S3 minimal dev board + BOE 1.8" 360x360 ST77916 QSPI panel.
// Pin assignment follows the hardware schematic supplied by the user:
//
//   GPIO15 -> LCD_SCK (QSPI clock)
//   GPIO13 -> LCD_D3
//   GPIO12 -> LCD_D2
//   GPIO11 -> LCD_D1
//   GPIO10 -> LCD_D0
//   GPIO9  -> LCD_RST
//   GPIO8  -> PWR_SCR_EN (screen power rail enable)
//   GPIO7  -> LCD_BLC   (backlight enable)
//   GPIO14 -> LCD_CS
//
// There is no PCA9539 / IO expander on this board: CS, RST, BLC and the
// screen power enable are all driven directly by ESP32-S3 GPIOs.

#include "driver/gpio.h"
#include "driver/spi_common.h"

#ifdef __cplusplus
extern "C" {
#endif

// ===== LCD / QSPI =====
#define BOARD_LCD_HOST SPI2_HOST

#define BOARD_LCD_SCLK GPIO_NUM_15
#define BOARD_LCD_DATA0 GPIO_NUM_10 // LCD_D0 / MOSI
#define BOARD_LCD_DATA1 GPIO_NUM_11 // LCD_D1
#define BOARD_LCD_DATA2 GPIO_NUM_12 // LCD_D2 / WP
#define BOARD_LCD_DATA3 GPIO_NUM_13 // LCD_D3 / HD
#define BOARD_LCD_CS GPIO_NUM_14
#define BOARD_LCD_RST GPIO_NUM_9
#define BOARD_LCD_BLK GPIO_NUM_7
#define BOARD_SCR_PWR_EN GPIO_NUM_8

// QSPI pixel clock. These pins are not the ESP32-S3 SPI2 IO_MUX pins, so all
// signals go through the GPIO matrix: 40 MHz is the reliable default. After
// the panel works, 80 MHz can be tried (reduce back to 40 MHz if the picture
// shows snow / tearing, or if the Dupont leads are long).
#define BOARD_LCD_PCLK_HZ (40 * 1000 * 1000)

// Active-high on the BOE1.8 ST77916 module (vendor STM32 code sets BLC high
// and keeps it high). Flip here if a different batch uses an active-low BL.
#define BOARD_LCD_BLK_ON_LEVEL 1
#define BOARD_SCR_PWR_EN_ON_LEVEL 1

// ===== Key (GPIO6 copper-foil TouchKey) =====
// Gesture timings match the application; threshold/debounce can be tuned with
// E:/project/esp32/project-test-s3-touch and exported into these macros.
#define BOARD_KEY_THRESHOLD 80
#define BOARD_KEY_DEBOUNCE_ACTIVE 2
#define BOARD_KEY_DEBOUNCE_INACTIVE 2
#define BOARD_KEY_LONG_MS 800
#define BOARD_KEY_LONG3S_MS 3000
#define BOARD_KEY_SHORT_MS 200

// ===== IMU (LSM6DS3TR-C in production, MPU6050 for bring-up) =====
// Schematic: GPIO17 = IMU_SDA, GPIO18 = IMU_SCL (4.7k pull-ups R13/R14 to
// 3V3), GPIO16 = IMU_INT1 (reserved; current device polls over I2C).
#define BOARD_IMU_SDA GPIO_NUM_17
#define BOARD_IMU_SCL GPIO_NUM_18
#define BOARD_IMU_INT GPIO_NUM_16
#define BOARD_IMU_I2C_HZ 400000

// IMU mounting orientation: signed raw sensor axis (+/-1..3 = +/-X/Y/Z) that
// points along the screen body frame (+X right, +Y up, +Z out of the screen).
// MPU6050 breakout module: raw X -> screen right, raw Y -> screen up,
// raw Z -> out of the screen.
#define BOARD_IMU_AXIS_X 1
#define BOARD_IMU_AXIS_Y 2
#define BOARD_IMU_AXIS_Z 3

// ===== Panel geometry =====
#define BOARD_LCD_H_RES 360
#define BOARD_LCD_V_RES 360
#define BOARD_LCD_BPP 16

// Rows per DMA strip transfer (also used as the SPI bus max_transfer_sz).
#define BOARD_LCD_STRIP_ROWS 10

// Panel orientation (MADCTL). 180-degree rotation = mirror both axes.
// Set BOARD_LCD_MIRROR_X / Y to 0 for the unrotated orientation.
#define BOARD_LCD_SWAP_XY 0
#define BOARD_LCD_MIRROR_X 1
#define BOARD_LCD_MIRROR_Y 1

#ifdef __cplusplus
}
#endif

#endif // BOARD_CONFIG_H
