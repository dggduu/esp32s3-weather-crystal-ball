#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

// Production board "基于 ESP32S3 的电子水晶球" (ESP32-S3R8, 8 MB flash,
// 8 MB octal PSRAM) + BOE 1.8" 360x360 ST77916 QSPI panel.
// Pin assignment from the EasyEDA netlist, verified by the board bring-up
// firmware in E:/project/esp32/test-helloworld:
//
//   LCD (ST77916 QSPI, 40 MHz, 22R series resistors):
//     GPIO15 -> LCD_SCK (QSPI clock)
//     GPIO13 -> LCD_D3
//     GPIO12 -> LCD_D2
//     GPIO11 -> LCD_D1
//     GPIO10 -> LCD_D0
//     GPIO14 -> LCD_CS
//     GPIO9  -> LCD_RST
//     GPIO7  -> LCD_BLK (Q1 NPN, active high)
//     GPIO8  -> LCD_IOVCC enable (Q2 P-MOS, ACTIVE LOW)
//
//   IMU LSM6DS3TR-C (I2C, 4.7k pull-ups R13/R14, SA0=GND -> 0x6A):
//     GPIO17 -> IMU_SDA
//     GPIO18 -> IMU_SCL
//     GPIO16 -> IMU_INT1 (reserved; current device polls over I2C)
//
//   TouchKey: copper pad U9 -> R25 510R -> GPIO6 (touch channel 6).
//
//   Audio MAX98357A (not used by the snowglobe app yet, pins reserved):
//     GPIO41 -> I2S_BCLK, GPIO42 -> I2S_LRCLK, GPIO40 -> I2S_DOUT
//     GPIO39 -> SD_MODE (high = L/2 + R/2 enabled)
//     GPIO1  -> PA_3V3 enable (Q3 P-MOS, ACTIVE LOW)
//
// There is no PCA9539 / IO expander on this board: CS, RST, BLK and the
// screen power enable are all driven directly by ESP32-S3 GPIOs.

#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "esp_adc/adc_oneshot.h"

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
// signals go through the GPIO matrix: 40 MHz is the reliable default.
#define BOARD_LCD_PCLK_HZ (40 * 1000 * 1000)

// LCD_LEDK switch Q1 is an NPN stage: high = backlight on.
#define BOARD_LCD_BLK_ON_LEVEL 1
// LCD_IOVCC is switched by P-MOSFET Q2 whose gate is on GPIO8:
// low = panel I/O rail on (differs from the dev board's active-high enable).
#define BOARD_SCR_PWR_EN_ON_LEVEL 0

// ===== IMU (LSM6DS3TR-C, I2C address 0x6A) =====
#define BOARD_IMU_SDA GPIO_NUM_17
#define BOARD_IMU_SCL GPIO_NUM_18
#define BOARD_IMU_INT GPIO_NUM_16
#define BOARD_IMU_I2C_HZ 400000

// IMU mounting orientation: signed raw sensor axis (+/-1..3 = +/-X/Y/Z) that
// points along the screen body frame (+X right, +Y up, +Z out of the screen).
// U6 sits on the PCB back and is rotated 90 deg CCW in board view:
// raw X -> screen up, raw Y -> screen right, raw -Z -> out of the screen.
#define BOARD_IMU_AXIS_X (-2)
#define BOARD_IMU_AXIS_Y (-1)
#define BOARD_IMU_AXIS_Z (-3)

// ===== Battery voltage sense =====
// VBAT -- R9 100k --+-- GPIO4 (BAT_ADC) -- R12 100k -- GND, C26 100nF.
// 1:1 divider -> VBAT = 2 x GPIO4 pin voltage. GPIO4 = ADC1_CH3; 12 dB
// attenuation covers up to ~3.1 V at the pin (4.2 V battery -> 2.1 V).
#define BOARD_BAT_ADC_UNIT ADC_UNIT_1
#define BOARD_BAT_ADC_CHANNEL ADC_CHANNEL_3
#define BOARD_BAT_ADC_ATTEN ADC_ATTEN_DB_12
#define BOARD_BAT_RATIO_X10 20
#define BOARD_BAT_SAMPLES 8

// ===== Audio (MAX98357A, reserved for future use) =====
#define BOARD_I2S_BCLK GPIO_NUM_41
#define BOARD_I2S_LRCLK GPIO_NUM_42
#define BOARD_I2S_DOUT GPIO_NUM_40
#define BOARD_I2S_SD_MODE GPIO_NUM_39
#define BOARD_I2S_PA_EN GPIO_NUM_1
#define BOARD_I2S_PA_EN_ON_LEVEL 0

// ===== Key (GPIO6 copper-foil TouchKey) =====
// Tuned with E:/project/esp32/project-test-s3-touch (tools/touch_tuner.py
// "导出参数 / 写入板级 board_config.h"): threshold/debounce are the hardware
// tuning values; long/long3s are the application's gesture timings.

#define BOARD_TOUCH_GPIO GPIO_NUM_6
#define BOARD_KEY_THRESHOLD 20
#define BOARD_KEY_DEBOUNCE_ACTIVE 1
#define BOARD_KEY_DEBOUNCE_INACTIVE 1
#define BOARD_KEY_LONG_MS 800
#define BOARD_KEY_LONG3S_MS 3000
#define BOARD_KEY_SHORT_MS 200

// ===== Panel geometry =====
#define BOARD_LCD_H_RES 360
#define BOARD_LCD_V_RES 360
#define BOARD_LCD_BPP 16

// Rows per DMA strip transfer (also used as the SPI bus max_transfer_sz).
#define BOARD_LCD_STRIP_ROWS 10

// Panel orientation (MADCTL). The production board mounts the panel in the
// unrotated orientation (0/0); set both to 1 if the image shows up rotated
// 180 degrees. (The old dev board used 1/1.) Keep in sync with
// board-selftest Kconfig TEST_LCD_MIRROR_X/Y.
#define BOARD_LCD_SWAP_XY 0
#define BOARD_LCD_MIRROR_X 1
#define BOARD_LCD_MIRROR_Y 1

#ifdef __cplusplus
}
#endif

#endif // BOARD_CONFIG_H
