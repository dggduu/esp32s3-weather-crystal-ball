#ifndef BOARD_SCREEN_H
#define BOARD_SCREEN_H

// Minimal screen-only BSP for the BOE 1.8" 360x360 ST77916 QSPI panel on an
// ESP32-S3 minimal dev board (direct GPIO CS/RST/BLC/PWR_EN, no IO expander).
//
// Scope: LCD power, backlight, QSPI bus and panel init. No touch, audio,
// camera or filesystem support in this bring-up stage.

#include <stdbool.h>

#include "esp_err.h"
#include "esp_lcd_panel_ops.h"

#ifdef __cplusplus
extern "C" {
#endif

// Configure and power up the panel (PWR_SCR_EN, RST, backlight off).
// Call before board_screen_init().
esp_err_t board_screen_power_up(void);

// Backlight off and screen power rail disabled.
esp_err_t board_screen_power_down(void);

// Backlight on/off (polarity is set in board_config.h). Implemented as PWM
// duty 100% / 0%.
void board_screen_backlight_set(bool on);

// Backlight brightness in percent (0..100) via LEDC PWM on BOARD_LCD_BLK.
void board_screen_backlight_set_percent(int percent);

// Initialize the QSPI bus and the ST77916 panel using the vendor BOE1.8
// initialization sequence. Call after board_screen_power_up().
esp_err_t board_screen_init(esp_lcd_panel_handle_t *panel);

// Blocking draw: submits a rectangle and waits until the QSPI transfer has
// completed, so the caller may immediately reuse the pixel buffer.
// Pixel data is RGB565 big-endian (high byte first), i.e. byte-swapped on
// little-endian ESP32-S3 when stored as uint16_t.
esp_err_t board_screen_draw_bitmap(int x0, int y0, int x1, int y1,
                                 const void *pixels);

// Returns the panel handle created by board_screen_init().
esp_lcd_panel_handle_t board_screen_get_panel(void);

#ifdef __cplusplus
}
#endif

#endif // BOARD_SCREEN_H
