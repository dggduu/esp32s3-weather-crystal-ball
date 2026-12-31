/*
 * SPDX-License-Identifier: CC0-1.0
 *
 * GPIO6 Copper-Foil TouchKey Debug Firmware
 * Engine: touch_button_sensor (espressif/touch_button dependency tree) + iot_button.
 * Wiring the two layers directly (same as espressif__touch_button/touch_button.c) gives
 * access to touch_button_sensor_get_data() (normalized amplitude in threshold units)
 * and allows live threshold/debounce recreation without resetting the board.
 *
 * Serial interface (UART0 console, 115200 8N1):
 *   - Interactive REPL prompt "touch> " with commands (type "help" for list).
 *   - Machine-parseable lines for PC tuner:
 *       CFG ch=<ch> th=<th> long=<ms> short=<ms> db_a=<n> db_i=<n>
 *       NOW amp=<n> raw=<n> state=<0|1>
 *       STATS press=<n> short=<n> long=<n> last_ms=<ms> max_amp=<n>
 *       DATA t=<ms> amp=<n> raw=<n> th=<th> state=<0|1>
 *       EVT down / EVT up duration=<ms> / EVT short duration=<ms> / EVT long_start
 *       OK ... / ERR ...
 */

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_err.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "esp_console.h"
#include "iot_button.h"
#include "button_interface.h"
#include "touch_button_sensor.h"
#include "touch_sensor_lowlevel.h"
#include "touch_debug.h"
#include "touch_wifi.h"

typedef struct {
    uint32_t channel;
    uint32_t threshold;
    uint16_t long_ms;
    uint16_t short_ms;
    uint32_t db_active;
    uint32_t db_inactive;
} touch_cfg_t;

static touch_cfg_t s_cfg = {
    .channel = CONFIG_TOUCH_BUTTON_CHANNEL,
    .threshold = CONFIG_TOUCH_BUTTON_THRESHOLD,
    .long_ms = CONFIG_TOUCH_BUTTON_LONG_PRESS_MS,
    .short_ms = CONFIG_TOUCH_BUTTON_SHORT_PRESS_MS,
    .db_active = 1,
    .db_inactive = 1,
};

static touch_button_handle_t s_sensor = NULL;
static button_handle_t s_button = NULL;
static bool s_timer_running = false;
static SemaphoreHandle_t s_lock = NULL;
/* Serializes access to the touch_button_sensor handle: the iot_button timer
 * task polls it (bridge_get_key_level) while the console/stream task reads
 * amplitude and state. Always taken inside s_lock, never the other way. */
static SemaphoreHandle_t s_sensor_lock = NULL;

static volatile uint32_t s_max_amp = 0;
static volatile uint32_t s_press_start_ms = 0;
static volatile uint32_t s_press_duration_ms = 0;
static volatile uint32_t s_cnt_press = 0;
static volatile uint32_t s_cnt_short = 0;
static volatile uint32_t s_cnt_long = 0;

static volatile bool s_stream_on = false;
static volatile uint32_t s_stream_period_ms = 20;
static volatile bool s_wave_on = false;

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* --- raw helpers: caller must hold s_sensor_lock --- */
static int button_state_active_raw(void)
{
    touch_state_t state = TOUCH_STATE_INACTIVE;
    if (!s_sensor) {
        return 0;
    }
    if (touch_button_sensor_get_state(s_sensor, s_cfg.channel, &state) != ESP_OK) {
        return 0;
    }
    return state == TOUCH_STATE_ACTIVE ? 1 : 0;
}

static uint32_t read_amplitude_raw(uint32_t *out_raw)
{
    uint32_t amp = 0;
    if (s_sensor) {
        (void)touch_button_sensor_get_data(s_sensor, s_cfg.channel, &amp);
    }
    if (out_raw) {
        uint32_t raw[4] = {0};
        if (touch_sensor_lowlevel_get_data(s_cfg.channel, raw) == ESP_OK) {
            *out_raw = raw[0];
        } else {
            *out_raw = 0;
        }
    }
    return amp;
}

/* --- locked wrappers for the console / stream task --- */
static int button_state_active(void)
{
    if (s_sensor_lock) {
        xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
    }
    const int st = button_state_active_raw();
    if (s_sensor_lock) {
        xSemaphoreGive(s_sensor_lock);
    }
    return st;
}

static uint32_t read_amplitude(uint32_t *out_raw)
{
    if (s_sensor_lock) {
        xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
    }
    const uint32_t amp = read_amplitude_raw(out_raw);
    if (s_sensor_lock) {
        xSemaphoreGive(s_sensor_lock);
    }
    return amp;
}

/* ---------------- Button event callbacks ---------------- */

static void on_press_down(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    s_press_start_ms = now_ms();
    s_cnt_press++;
    printf("EVT down t=%" PRIu32 "\n", s_press_start_ms);
}

static void on_press_up(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    s_press_duration_ms = now_ms() - s_press_start_ms;
    printf("EVT up duration=%" PRIu32 "\n", s_press_duration_ms);
}

static void on_short_press(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    s_cnt_short++;
    printf("EVT short duration=%" PRIu32 "\n", s_press_duration_ms);
}

static void on_long_press_start(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    s_cnt_long++;
    printf("EVT long_start duration=%" PRIu32 "\n", iot_button_get_pressed_time((button_handle_t)btn));
}

/* ---------------- Bridge driver (mirrors espressif__touch_button) ---------------- */

static uint8_t bridge_get_key_level(button_driver_t *drv)
{
    (void)drv;
    if (!s_sensor_lock) {
        return BUTTON_INACTIVE;
    }
    xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
    int active = 0;
    if (s_sensor && touch_button_sensor_handle_events(s_sensor) == ESP_OK) {
        const uint32_t amp = read_amplitude_raw(NULL);
        if (amp > s_max_amp) {
            s_max_amp = amp;
        }
        active = button_state_active_raw();
    }
    xSemaphoreGive(s_sensor_lock);
    return active ? BUTTON_ACTIVE : BUTTON_INACTIVE;
}

static esp_err_t bridge_del(button_driver_t *drv)
{
    (void)drv;
    if (!s_sensor_lock) {
        return ESP_OK;
    }
    xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
    esp_err_t ret = ESP_OK;
    if (s_sensor) {
        ret = touch_button_sensor_delete(s_sensor);
        s_sensor = NULL;
    }
    xSemaphoreGive(s_sensor_lock);
    return ret;
}

static button_driver_t s_driver = {
    .enable_power_save = false,
    .get_key_level = bridge_get_key_level,
    .enter_power_save = NULL,
    .exit_power_save = NULL,
    .get_gpio_num = NULL,
    .del = bridge_del,
};

static void register_button_callbacks(void)
{
    (void)iot_button_register_cb(s_button, BUTTON_PRESS_DOWN, NULL, on_press_down, NULL);
    (void)iot_button_register_cb(s_button, BUTTON_PRESS_UP, NULL, on_press_up, NULL);
    (void)iot_button_register_cb(s_button, BUTTON_SINGLE_CLICK, NULL, on_short_press, NULL);
    button_event_args_t args = {
        .long_press.press_time = s_cfg.long_ms,
    };
    (void)iot_button_register_cb(s_button, BUTTON_LONG_PRESS_START, &args, on_long_press_start, NULL);
}

/* Must be called with s_lock held and button timer stopped (or not running). */
static esp_err_t create_sensor_and_button(void)
{
    uint32_t ch = s_cfg.channel;
    uint32_t th = s_cfg.threshold;
    touch_button_config_t sensor_cfg = {
        .channel_num = 1,
        .channel_list = &ch,
        .thresholds = &th,
        .sample_period_ms = 0,
        .sample_cfg_num = 0,
        .debounce_active = s_cfg.db_active,
        .debounce_inactive = s_cfg.db_inactive,
        .skip_lowlevel_init = true, /* lowlevel already running & calibrated once */
    };
    xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
    esp_err_t ret = touch_button_sensor_create(&sensor_cfg, &s_sensor, NULL, NULL);
    if (ret != ESP_OK) {
        s_sensor = NULL;
        xSemaphoreGive(s_sensor_lock);
        return ret;
    }
    xSemaphoreGive(s_sensor_lock);

    button_config_t btn_cfg = {
        .long_press_time = s_cfg.long_ms,
        .short_press_time = s_cfg.short_ms,
    };
    ret = iot_button_create(&btn_cfg, &s_driver, &s_button);
    if (ret != ESP_OK) {
        xSemaphoreTake(s_sensor_lock, portMAX_DELAY);
        if (s_sensor) {
            touch_button_sensor_delete(s_sensor);
            s_sensor = NULL;
        }
        xSemaphoreGive(s_sensor_lock);
        return ret;
    }
    s_timer_running = true;
    register_button_callbacks();
    return ESP_OK;
}

static esp_err_t recreate_sensor_and_button(void)
{
    if (s_timer_running) {
        (void)iot_button_stop();
        s_timer_running = false;
    }
    if (s_button) {
        (void)iot_button_delete(s_button);
        s_button = NULL;
    }
    return create_sensor_and_button();
}

/* Full hardware reference recalibration to ~5000 counts */
static esp_err_t recalibrate_lowlevel(void)
{
    if (s_timer_running) {
        (void)iot_button_stop();
        s_timer_running = false;
    }
    if (s_button) {
        (void)iot_button_delete(s_button);
        s_button = NULL;
    }
    (void)touch_sensor_lowlevel_stop();
    (void)touch_sensor_lowlevel_delete();

    uint32_t ch = s_cfg.channel;
    touch_lowlevel_config_t ll_cfg = {
        .channel_num = 1,
        .channel_list = &ch,
        .channel_type = NULL,
        .sample_period_ms = 0,
        .sample_cfg_num = 0,
#if SOC_TOUCH_SUPPORT_PROX_SENSING
        .proximity_count = 0,
#endif
    };
    esp_err_t ret = touch_sensor_lowlevel_create(&ll_cfg);
    if (ret != ESP_OK) {
        return ret;
    }
    ret = touch_sensor_lowlevel_start();
    if (ret != ESP_OK) {
        (void)touch_sensor_lowlevel_delete();
        return ret;
    }
    return create_sensor_and_button();
}

/* ---------------- Helper output ---------------- */

void touch_debug_read(uint32_t *amp, uint32_t *raw, int *state,
                      uint32_t *presses, uint32_t *short_cnt, uint32_t *long_cnt)
{
    uint32_t a = 0, r = 0;
    int st = 0;
    if (s_lock) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (s_sensor) {
            a = read_amplitude(&r);
            st = button_state_active();
        }
        xSemaphoreGive(s_lock);
    }
    if (amp) *amp = a;
    if (raw) *raw = r;
    if (state) *state = st;
    if (presses) *presses = s_cnt_press;
    if (short_cnt) *short_cnt = s_cnt_short;
    if (long_cnt) *long_cnt = s_cnt_long;
}

static void print_cfg_now(void)
{
    printf("CFG ch=%" PRIu32 " th=%" PRIu32 " long=%u short=%u db_a=%" PRIu32 " db_i=%" PRIu32 "\n",
           s_cfg.channel, s_cfg.threshold, s_cfg.long_ms, s_cfg.short_ms,
           s_cfg.db_active, s_cfg.db_inactive);
}

static void print_stats_now(void)
{
    uint32_t raw = 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint32_t amp = read_amplitude(&raw);
    int state = button_state_active();
    xSemaphoreGive(s_lock);
    printf("NOW amp=%" PRIu32 " raw=%" PRIu32 " state=%d\n", amp, raw, state);
    printf("STATS press=%" PRIu32 " short=%" PRIu32 " long=%" PRIu32 " last_ms=%" PRIu32 " max_amp=%" PRIu32 "\n",
           s_cnt_press, s_cnt_short, s_cnt_long, s_press_duration_ms, s_max_amp);
}

/* ---------------- Console commands ---------------- */

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s || *s == '-') {
        return false;
    }
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0') {
        return false;
    }
    *out = (uint32_t)v;
    return true;
}

static int cmd_info(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    print_cfg_now();
    print_stats_now();
    return 0;
}

static int cmd_threshold(int argc, char **argv)
{
    if (argc < 2) {
        printf("OK threshold=%" PRIu32 " (usage: threshold <1..10000>)\n", s_cfg.threshold);
        return 0;
    }
    uint32_t val = 0;
    if (!parse_u32(argv[1], &val) || val < 1 || val > 10000) {
        printf("ERR invalid threshold (expected 1..10000)\n");
        return 1;
    }
    uint32_t old = s_cfg.threshold;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_cfg.threshold = val;
    esp_err_t ret = recreate_sensor_and_button();
    if (ret != ESP_OK) {
        s_cfg.threshold = old;
        (void)recreate_sensor_and_button();
        xSemaphoreGive(s_lock);
        printf("ERR threshold apply failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    xSemaphoreGive(s_lock);
    printf("OK threshold=%" PRIu32 "\n", s_cfg.threshold);
    print_cfg_now();
    return 0;
}

static int cmd_long(int argc, char **argv)
{
    if (argc < 2) {
        printf("OK long=%u (usage: long <200..10000> ms)\n", s_cfg.long_ms);
        return 0;
    }
    uint32_t val = 0;
    if (!parse_u32(argv[1], &val) || val < 200 || val > 10000) {
        printf("ERR invalid long_ms (expected 200..10000)\n");
        return 1;
    }
    uint32_t eff = (val / 5U) * 5U; /* CONFIG_BUTTON_PERIOD_TIME_MS = 5 */
    if (eff <= s_cfg.short_ms) {
        printf("ERR long_ms must be greater than short_ms (%u)\n", s_cfg.short_ms);
        return 1;
    }

    /* IMPORTANT: iot_button.c matches BUTTON_LONG_PRESS_START callbacks by
     * stored press_time == long_press_ticks * TICKS_INTERVAL. Updating param
     * alone leaves old event_args stale, so re-register the callback too. */
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_button) {
        xSemaphoreGive(s_lock);
        printf("ERR touch button not ready (run 'cal' to rebuild)\n");
        return 1;
    }
    (void)iot_button_set_param(s_button, BUTTON_LONG_PRESS_TIME_MS, (void *)(intptr_t)eff);
    (void)iot_button_unregister_cb(s_button, BUTTON_LONG_PRESS_START, NULL);
    button_event_args_t args = { .long_press.press_time = (uint16_t)eff };
    esp_err_t ret = iot_button_register_cb(s_button, BUTTON_LONG_PRESS_START, &args, on_long_press_start, NULL);
    if (ret != ESP_OK) {
        xSemaphoreGive(s_lock);
        printf("ERR set long failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    s_cfg.long_ms = (uint16_t)eff;
    xSemaphoreGive(s_lock);
    printf("OK long=%u\n", s_cfg.long_ms);
    print_cfg_now();
    return 0;
}

static int cmd_short(int argc, char **argv)
{
    if (argc < 2) {
        printf("OK short=%u (usage: short <50..800> ms)\n", s_cfg.short_ms);
        return 0;
    }
    uint32_t val = 0;
    if (!parse_u32(argv[1], &val) || val < 50 || val > 800) {
        printf("ERR invalid short_ms (expected 50..800, must be < long_ms)\n");
        return 1;
    }
    uint32_t eff = (val / 5U) * 5U;
    if (eff >= s_cfg.long_ms) {
        printf("ERR short_ms must be smaller than long_ms (%u)\n", s_cfg.long_ms);
        return 1;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (!s_button) {
        xSemaphoreGive(s_lock);
        printf("ERR touch button not ready (run 'cal' to rebuild)\n");
        return 1;
    }
    (void)iot_button_set_param(s_button, BUTTON_SHORT_PRESS_TIME_MS, (void *)(intptr_t)eff);
    s_cfg.short_ms = (uint16_t)eff;
    xSemaphoreGive(s_lock);
    printf("OK short=%u (confirm window after release; long threshold is long_ms)\n", s_cfg.short_ms);
    print_cfg_now();
    return 0;
}

static int cmd_debounce(int argc, char **argv)
{
    uint32_t a = 0, in = 0;
    if (argc >= 3) {
        if (!parse_u32(argv[1], &a) || !parse_u32(argv[2], &in) || a > 20 || in > 20) {
            printf("ERR invalid debounce frames (expected 0..20)\n");
            return 1;
        }
        uint32_t old_a = s_cfg.db_active, old_i = s_cfg.db_inactive;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_cfg.db_active = a;
        s_cfg.db_inactive = in;
        esp_err_t ret = recreate_sensor_and_button();
        if (ret != ESP_OK) {
            s_cfg.db_active = old_a;
            s_cfg.db_inactive = old_i;
            (void)recreate_sensor_and_button();
            xSemaphoreGive(s_lock);
            printf("ERR debounce apply failed: %s\n", esp_err_to_name(ret));
            return 1;
        }
        xSemaphoreGive(s_lock);
        printf("OK db_a=%" PRIu32 " db_i=%" PRIu32 "\n", s_cfg.db_active, s_cfg.db_inactive);
        print_cfg_now();
    } else {
        printf("OK db_a=%" PRIu32 " db_i=%" PRIu32 " (usage: debounce <active_frames 0..20> <inactive_frames 0..20>)\n",
               s_cfg.db_active, s_cfg.db_inactive);
    }
    return 0;
}

static int cmd_cal(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("WARN recalibrating touch reference, KEEP COPPER FOIL UNTOUCHED...\n");
    fflush(stdout);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    esp_err_t ret = recalibrate_lowlevel();
    xSemaphoreGive(s_lock);
    if (ret != ESP_OK) {
        printf("ERR calibration failed: %s\n", esp_err_to_name(ret));
        return 1;
    }
    s_max_amp = 0;
    printf("OK cal done\n");
    print_cfg_now();
    return 0;
}

static int cmd_stats_reset(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    s_cnt_press = 0;
    s_cnt_short = 0;
    s_cnt_long = 0;
    s_max_amp = 0;
    s_press_duration_ms = 0;
    printf("OK stats reset\n");
    return 0;
}

static int cmd_stream(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        s_stream_on = false;
        printf("\nOK stream=off\n");
        return 0;
    }
    uint32_t period = 20;
    if (argc >= 2) {
        if (!parse_u32(argv[1], &period) || period < 5 || period > 2000) {
            printf("ERR invalid stream period (expected 5..2000 ms, or 'stream stop')\n");
            return 1;
        }
    }
    s_stream_period_ms = period;
    s_wave_on = false; /* mutually exclusive output modes */
    s_stream_on = true;
    printf("\nOK stream=on period_ms=%" PRIu32 " format='DATA t=... amp=... raw=... th=... state=...'\n", period);
    return 0;
}

static int cmd_wave(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "stop") == 0) {
        s_wave_on = false;
        printf("\r\nOK wave=off\n");
        return 0;
    }
    s_stream_on = false; /* mutually exclusive output modes */
    s_wave_on = true;
    printf("\nOK wave=on (ASCII sparkline refreshing on one line, 'wave stop' to stop)\n");
    return 0;
}

/* ---------------- Background stream / ASCII waveform task ---------------- */

static void stream_task(void *arg)
{
    (void)arg;
    uint32_t history[60] = {0};
    int hist_len = 0;
    static const char ramp[] = " .:-=+*#%@"; /* 10 levels */

    while (1) {
        if (s_stream_on) {
            uint32_t period = s_stream_period_ms;
            vTaskDelay(pdMS_TO_TICKS(period));
            xSemaphoreTake(s_lock, portMAX_DELAY);
            uint32_t raw = 0;
            uint32_t amp = s_sensor ? read_amplitude(&raw) : 0;
            int st = s_sensor ? button_state_active() : 0;
            uint32_t th = s_cfg.threshold;
            xSemaphoreGive(s_lock);
            printf("DATA t=%" PRIu32 " amp=%" PRIu32 " raw=%" PRIu32 " th=%" PRIu32 " state=%d\n",
                   now_ms(), amp, raw, th, st);
        } else if (s_wave_on) {
            vTaskDelay(pdMS_TO_TICKS(50)); /* 20 fps terminal refresh */
            xSemaphoreTake(s_lock, portMAX_DELAY);
            uint32_t amp = s_sensor ? read_amplitude(NULL) : 0;
            int st = s_sensor ? button_state_active() : 0;
            uint32_t th = s_cfg.threshold;
            xSemaphoreGive(s_lock);

            if (hist_len < 60) {
                history[hist_len++] = amp;
            } else {
                memmove(history, history + 1, 59 * sizeof(uint32_t));
                history[59] = amp;
            }
            uint32_t scale = th * 2U + 1U;
            for (int i = 0; i < hist_len; i++) {
                if (history[i] > scale) {
                    scale = history[i];
                }
            }
            char bar[61];
            for (int i = 0; i < 60; i++) {
                if (i < 60 - hist_len) {
                    bar[i] = ' ';
                } else {
                    uint32_t v = history[i - (60 - hist_len)];
                    uint32_t lvl = (scale > 0) ? (v * 9U / scale) : 0;
                    bar[i] = ramp[lvl > 9 ? 9 : lvl];
                }
            }
            bar[60] = '\0';
            printf("\r\x1b[K[CH%lu] amp=%4lu th=%4lu st=%d scale=%4lu |%s|",
                   (unsigned long)s_cfg.channel, (unsigned long)amp, (unsigned long)th,
                   st, (unsigned long)scale, bar);
            fflush(stdout);
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

/* ---------------- Console bootstrap ---------------- */

static void register_commands(void)
{
    const esp_console_cmd_t cmds[] = {
        {
            .command = "info",
            .help = "Show current config (CFG), live amplitude (NOW) and counters (STATS)",
            .hint = NULL,
            .func = cmd_info,
        },
        {
            .command = "threshold",
            .help = "Get or set touch threshold: threshold <1..10000> (live, no board reset)",
            .hint = "<val>",
            .func = cmd_threshold,
        },
        {
            .command = "long",
            .help = "Get or set long press trigger time in ms: long <200..10000>",
            .hint = "<ms>",
            .func = cmd_long,
        },
        {
            .command = "short",
            .help = "Get or set short press confirm/multi-click window after release: short <50..800>",
            .hint = "<ms>",
            .func = cmd_short,
        },
        {
            .command = "debounce",
            .help = "Set FSM debounce frames: debounce <active 0..20> <inactive 0..20>",
            .hint = "<active> <inactive>",
            .func = cmd_debounce,
        },
        {
            .command = "cal",
            .help = "Recalibrate hardware touch reference (~5000 counts). Keep foil untouched!",
            .hint = NULL,
            .func = cmd_cal,
        },
        {
            .command = "stats_reset",
            .help = "Reset press/long/short counters and max amplitude",
            .hint = NULL,
            .func = cmd_stats_reset,
        },
        {
            .command = "stream",
            .help = "Stream DATA lines for oscilloscope: stream [period_ms=20] | stream stop",
            .hint = "[ms|stop]",
            .func = cmd_stream,
        },
        {
            .command = "wave",
            .help = "Show live ASCII waveform in this serial terminal: wave | wave stop",
            .hint = NULL,
            .func = cmd_wave,
        },
    };
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
    }
    ESP_ERROR_CHECK(esp_console_register_help_command());
    touch_wifi_register_commands();
}

static void start_console_repl(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
    repl_cfg.prompt = "touch> ";
    repl_cfg.max_cmdline_length = 128;
    esp_console_dev_uart_config_t uart_cfg = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();

    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_cfg, &repl_cfg, &repl));
    register_commands();
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

void app_main(void)
{
    s_lock = xSemaphoreCreateMutex();
    s_sensor_lock = xSemaphoreCreateMutex();
    configASSERT(s_lock != NULL && s_sensor_lock != NULL);

    printf("\n");
    printf("TouchKey GPIO6 Debug Console\n");
    printf("Keep the copper foil UNTOUCHED during initial hardware calibration (~1s)...\n");
    fflush(stdout);

    /* Own lowlevel once so threshold/debounce tuning later only recreates the FSM
     * and never re-runs the 5000-count hardware alignment. */
    uint32_t ch = s_cfg.channel;
    touch_lowlevel_config_t ll_cfg = {
        .channel_num = 1,
        .channel_list = &ch,
        .channel_type = NULL,
        .sample_period_ms = 0,
        .sample_cfg_num = 0,
#if SOC_TOUCH_SUPPORT_PROX_SENSING
        .proximity_count = 0,
#endif
    };
    ESP_ERROR_CHECK(touch_sensor_lowlevel_create(&ll_cfg));
    ESP_ERROR_CHECK(touch_sensor_lowlevel_start());
    ESP_ERROR_CHECK(create_sensor_and_button());


    xTaskCreate(stream_task, "tk_stream", 4096, NULL, 4, NULL);
    touch_wifi_init();
    start_console_repl();
    touch_wifi_autostart();

    printf("Touch button ready: ch=%" PRIu32 " th=%" PRIu32 " long=%u short=%u. Type 'help' for commands.\n",
           s_cfg.channel, s_cfg.threshold, s_cfg.long_ms, s_cfg.short_ms);
    print_cfg_now();
}
