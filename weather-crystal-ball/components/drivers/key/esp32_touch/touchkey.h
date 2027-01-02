/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "soc/soc_caps.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Copper foil electrode wired to GPIO6 */
#define TOUCHKEY_GPIO_NUM           (6)
/* ESP32-S3 maps touch channel N to GPIO N */
#define TOUCHKEY_TOUCH_CHANNEL      (6)

/* Absolute decision-domain threshold (~1.5% of the 5000 startup reference) */
#define TOUCHKEY_DEFAULT_THRESHOLD  (70U)
// iot_button long-press threshold (board.cpp uses touchkey status.active hold
// timing for app gestures; this value only affects the raw event log).
#define TOUCHKEY_DEFAULT_LONG_MS    (1000U)
// Short press decision window (single click is reported after release once
// this window has elapsed; 200 ms keeps the click response snappy).
#define TOUCHKEY_DEFAULT_SHORT_MS   (200U)

#define TOUCHKEY_MIN_THRESHOLD      (1U)
#define TOUCHKEY_MAX_THRESHOLD      (100000U)
#define TOUCHKEY_MIN_LONG_MS        (300U)
#define TOUCHKEY_MAX_LONG_MS        (10000U)
#define TOUCHKEY_MIN_SHORT_MS       (20U)
#define TOUCHKEY_MAX_SHORT_MS       (2000U)

#define TOUCHKEY_EVENT_RECORD_MAX   (16)

// One-shot gesture flags returned by touchkey_take_events() (cleared on read).
// Only single click and long press are used on this board (no double click).
typedef enum {
    TOUCHKEY_EVENT_SINGLE = 1u << 0, // BUTTON_SINGLE_CLICK
    TOUCHKEY_EVENT_LONG   = 1u << 1, // BUTTON_LONG_PRESS_START
} touchkey_event_mask_t;

typedef struct {
    bool active;
    uint32_t amplitude;
    uint32_t threshold;
    uint32_t long_press_ms;
    uint32_t short_press_ms;
    uint32_t raw[SOC_TOUCH_SAMPLE_CFG_NUM];
    uint32_t raw_num;
    uint32_t sample_period_ms;
    uint32_t press_count;
    uint32_t short_count;
    uint32_t long_count;
} touchkey_status_t;

typedef struct {
    uint32_t time_ms;
    int event;
    uint32_t press_ms;
} touchkey_event_record_t;

// Tuned hardware parameters (threshold / debounce frames / iot_button times).
// Pass NULL to touchkey_init_with_config() to use the defaults below.
typedef struct {
    uint32_t threshold;          // normalized counts (TOUCHKEY_DEFAULT_THRESHOLD)
    uint8_t debounce_active;     // FSM active frames 0..20
    uint8_t debounce_inactive;   // FSM inactive frames 0..20
    uint32_t long_press_ms;      // iot_button long press time
    uint32_t short_press_ms;     // iot_button short press window
} touchkey_config_t;

esp_err_t touchkey_init(void);
// Initialize with explicit parameters (values are clamped to the valid
// ranges). Invalid/unset fields fall back to the defaults.
esp_err_t touchkey_init_with_config(const touchkey_config_t *cfg);
void touchkey_poll(void);

// Atomically returns and clears the pending gesture flags
// (bitwise OR of touchkey_event_mask_t values).
uint32_t touchkey_take_events(void);

void touchkey_get_status(touchkey_status_t *out);

// Configure the TouchKey (touch channel 6) as the deep sleep wake-up source.
// Tears down the gesture stack/lowlevel driver and leaves the touch sensor
// scanning for deep sleep wake-up with the given active threshold (0 or out
// of range falls back to TOUCHKEY_DEFAULT_THRESHOLD). Call right before
// esp_deep_sleep_start(); the chip resets on wake, so the normal stack is
// re-created by touchkey_init*() after reboot.
esp_err_t touchkey_config_deep_sleep_wakeup(uint32_t threshold);
esp_err_t touchkey_set_threshold(uint32_t threshold);
esp_err_t touchkey_set_press_times(uint32_t long_ms, uint32_t short_ms);

void touchkey_reset_counters(void);
void touchkey_set_event_log_enabled(bool enabled);
bool touchkey_get_event_log_enabled(void);
void touchkey_clear_events(void);
size_t touchkey_copy_events(touchkey_event_record_t *out, size_t max_count);

void touchkey_monitor_set(bool enabled, uint32_t interval_ms);
bool touchkey_monitor_enabled(void);
uint32_t touchkey_monitor_interval_ms(void);

/* Machine-readable serial stream for the PC GUI: TKSTREAM,<t_ms>,<amp>,<thr>,<active>,<raw...> */
void touchkey_stream_set(bool enabled, uint32_t interval_ms);
bool touchkey_stream_enabled(void);
uint32_t touchkey_stream_interval_ms(void);

#ifdef __cplusplus
}
#endif
