/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: CC0-1.0
 */

#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "iot_button.h"
#include "touch_button.h"
#include "touch_button_sensor.h"
#include "touch_sensor_lowlevel.h"
#include "driver/touch_sens.h"
#include "touchkey.h"

static const char *TAG = "touchkey";

typedef struct {
    bool initialized;
    SemaphoreHandle_t lock;
    button_handle_t button;
    touch_button_handle_t debug_sensor;
    uint32_t threshold;
    uint32_t long_press_ms;
    uint32_t short_press_ms;
    uint8_t db_active;
    uint8_t db_inactive;
    uint32_t sample_cfg_num;
    uint32_t sample_period_ms;
    bool monitor_enabled;
    uint32_t monitor_interval_ms;
    int64_t next_monitor_us;
    bool stream_enabled;
    uint32_t stream_interval_ms;
    int64_t next_stream_us;
    touchkey_status_t status;
} touchkey_ctx_t;

static touchkey_ctx_t s_ctx;
static portMUX_TYPE s_counter_mux = portMUX_INITIALIZER_UNLOCKED;
static touchkey_event_record_t s_events[TOUCHKEY_EVENT_RECORD_MAX];
static uint8_t s_event_next;
static uint8_t s_event_count;
static uint8_t s_stream_event_pos;
static bool s_event_log_enabled = true;
static uint32_t s_press_count;
static uint32_t s_short_count;
static uint32_t s_long_count;
static uint32_t s_pending_events;

static void tk_record_event(button_event_t event, uint32_t press_ms)
{
    const char *name = iot_button_get_event_str(event);
    bool log = false;

    portENTER_CRITICAL(&s_counter_mux);
    if (event == BUTTON_PRESS_DOWN) {
        s_press_count++;
    } else if (event == BUTTON_SINGLE_CLICK) {
        s_short_count++;
        s_pending_events |= TOUCHKEY_EVENT_SINGLE;
    } else if (event == BUTTON_LONG_PRESS_START) {
        s_long_count++;
        s_pending_events |= TOUCHKEY_EVENT_LONG;
    }
    touchkey_event_record_t rec = {
        .time_ms = (uint32_t)(esp_timer_get_time() / 1000),
        .event = (int)event,
        .press_ms = press_ms,
    };
    s_events[s_event_next] = rec;
    s_event_next = (s_event_next + 1) % TOUCHKEY_EVENT_RECORD_MAX;
    if (s_event_count < TOUCHKEY_EVENT_RECORD_MAX) {
        s_event_count++;
    }
    log = s_event_log_enabled;
    portEXIT_CRITICAL(&s_counter_mux);

    if (log) {
        ESP_LOGI(TAG, "event: %s (pressed %" PRIu32 " ms)", name, press_ms);
    }
}

static void tk_button_event_cb(void *arg, void *usr_data)
{
    button_handle_t btn = (button_handle_t)arg;
    button_event_t event = iot_button_get_event(btn);
    uint32_t press_ms = 0;

    if (event != BUTTON_PRESS_DOWN && event != BUTTON_PRESS_REPEAT) {
        press_ms = iot_button_get_pressed_time(btn);
    }
    tk_record_event(event, press_ms);
}

static void tk_destroy_objects(void)
{
    if (s_ctx.button != NULL) {
        if (iot_button_stop() != ESP_OK) {
            ESP_LOGD(TAG, "button timer was not running");
        }
        iot_button_delete(s_ctx.button);
        s_ctx.button = NULL;
    }
    if (s_ctx.debug_sensor != NULL) {
        touch_button_sensor_delete(s_ctx.debug_sensor);
        s_ctx.debug_sensor = NULL;
    }
}

static esp_err_t tk_create_objects(void)
{
    uint32_t channels[1] = { TOUCHKEY_TOUCH_CHANNEL };
    uint32_t thresholds[1] = { s_ctx.threshold };
    esp_err_t ret = ESP_OK;

    touch_button_config_t sensor_cfg = {
        .channel_num = 1,
        .channel_list = channels,
        .thresholds = thresholds,
        .sample_period_ms = 0,
        .sample_cfg_num = 0,
        .debounce_active = s_ctx.db_active,
        .debounce_inactive = s_ctx.db_inactive,
        .skip_lowlevel_init = true,
    };
    ret = touch_button_sensor_create(&sensor_cfg, &s_ctx.debug_sensor, NULL, NULL);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "create debug touch sensor failed: %s", esp_err_to_name(ret));
        s_ctx.debug_sensor = NULL;
        return ret;
    }

    button_config_t button_cfg = {
        .long_press_time = (uint16_t)s_ctx.long_press_ms,
        .short_press_time = (uint16_t)s_ctx.short_press_ms,
    };
    button_touch_config_t touch_cfg = {
        .touch_channel = TOUCHKEY_TOUCH_CHANNEL,
        .channel_threshold = s_ctx.threshold,
        .skip_lowlevel_init = true,
    };
    ret = iot_button_new_touch_button_device(&button_cfg, &touch_cfg, &s_ctx.button);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "create touch button failed: %s", esp_err_to_name(ret));
        s_ctx.button = NULL;
        goto err;
    }

    const button_event_t events[] = {
        BUTTON_PRESS_DOWN,
        BUTTON_PRESS_UP,
        BUTTON_SINGLE_CLICK,
        BUTTON_LONG_PRESS_START,
        BUTTON_LONG_PRESS_UP,
    };
    for (size_t i = 0; i < sizeof(events) / sizeof(events[0]); i++) {
        ret = iot_button_register_cb(s_ctx.button, events[i], NULL, tk_button_event_cb, NULL);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "register button event %s failed: %s",
                     iot_button_get_event_str(events[i]), esp_err_to_name(ret));
            goto err;
        }
    }
    return ESP_OK;

err:
    if (s_ctx.button != NULL) {
        iot_button_delete(s_ctx.button);
        s_ctx.button = NULL;
    }
    if (s_ctx.debug_sensor != NULL) {
        touch_button_sensor_delete(s_ctx.debug_sensor);
        s_ctx.debug_sensor = NULL;
    }
    return ret;
}

static esp_err_t tk_reconfigure(uint32_t threshold, uint32_t long_ms, uint32_t short_ms)
{
    uint32_t old_threshold = s_ctx.threshold;
    uint32_t old_long = s_ctx.long_press_ms;
    uint32_t old_short = s_ctx.short_press_ms;

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    tk_destroy_objects();
    s_ctx.threshold = threshold;
    s_ctx.long_press_ms = long_ms;
    s_ctx.short_press_ms = short_ms;
    esp_err_t ret = tk_create_objects();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "reconfigure failed, restoring previous settings");
        s_ctx.threshold = old_threshold;
        s_ctx.long_press_ms = old_long;
        s_ctx.short_press_ms = old_short;
        esp_err_t rollback = tk_create_objects();
        if (rollback != ESP_OK) {
            ESP_LOGE(TAG, "rollback failed: %s", esp_err_to_name(rollback));
        }
    }
    xSemaphoreGive(s_ctx.lock);
    return ret;
}

esp_err_t touchkey_init_with_config(const touchkey_config_t *cfg)
{
    if (s_ctx.initialized) {
        return ESP_OK;
    }

    memset(&s_ctx, 0, sizeof(s_ctx));
    s_ctx.lock = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_ctx.lock != NULL, ESP_ERR_NO_MEM, TAG, "create lock failed");
    s_ctx.threshold = TOUCHKEY_DEFAULT_THRESHOLD;
    s_ctx.long_press_ms = TOUCHKEY_DEFAULT_LONG_MS;
    s_ctx.short_press_ms = TOUCHKEY_DEFAULT_SHORT_MS;
    s_ctx.db_active = 2;
    s_ctx.db_inactive = 2;
    if (cfg != NULL) {
        if (cfg->threshold >= TOUCHKEY_MIN_THRESHOLD && cfg->threshold <= TOUCHKEY_MAX_THRESHOLD) {
            s_ctx.threshold = cfg->threshold;
        }
        s_ctx.db_active = cfg->debounce_active > 20 ? 20 : cfg->debounce_active;
        s_ctx.db_inactive = cfg->debounce_inactive > 20 ? 20 : cfg->debounce_inactive;
        if (cfg->long_press_ms >= TOUCHKEY_MIN_LONG_MS && cfg->long_press_ms <= TOUCHKEY_MAX_LONG_MS) {
            s_ctx.long_press_ms = cfg->long_press_ms;
        }
        if (cfg->short_press_ms >= TOUCHKEY_MIN_SHORT_MS && cfg->short_press_ms <= TOUCHKEY_MAX_SHORT_MS) {
            s_ctx.short_press_ms = cfg->short_press_ms;
        }
    }
    s_ctx.monitor_interval_ms = 200;
    s_ctx.stream_interval_ms = 100;

    uint32_t channels[1] = { TOUCHKEY_TOUCH_CHANNEL };
    touch_lowlevel_config_t low_cfg = {
        .channel_num = 1,
        .channel_list = channels,
        .channel_type = NULL,
        .sample_period_ms = 0,
        .sample_cfg_num = 0,
    };
    esp_err_t ret = touch_sensor_lowlevel_create(&low_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "create touch lowlevel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* Performs startup alignment (~5000 reference): keep the copper foil untouched. */
    ret = touch_sensor_lowlevel_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "start touch lowlevel failed: %s", esp_err_to_name(ret));
        touch_sensor_lowlevel_delete();
        return ret;
    }

    touch_lowlevel_info_t info = { 0 };
    ret = touch_sensor_lowlevel_get_info(&info);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "get touch lowlevel info failed: %s", esp_err_to_name(ret));
        touch_sensor_lowlevel_stop();
        touch_sensor_lowlevel_delete();
        return ret;
    }
    s_ctx.sample_cfg_num = info.sample_cfg_num;
    s_ctx.sample_period_ms = info.sample_period_ms;

    ret = tk_create_objects();
    if (ret != ESP_OK) {
        touch_sensor_lowlevel_stop();
        touch_sensor_lowlevel_delete();
        return ret;
    }

    s_ctx.status.raw_num = s_ctx.sample_cfg_num;
    s_ctx.status.sample_period_ms = s_ctx.sample_period_ms;
    s_ctx.initialized = true;

    ESP_LOGI(TAG, "touchkey ready: GPIO%d / touch channel %d, threshold=%" PRIu32
             ", debounce=%u/%u, long=%" PRIu32 " ms, short=%" PRIu32 " ms, %" PRIu32
             " freq(s), %" PRIu32 " ms period",
             TOUCHKEY_GPIO_NUM, TOUCHKEY_TOUCH_CHANNEL, s_ctx.threshold,
             (unsigned)s_ctx.db_active, (unsigned)s_ctx.db_inactive,
             s_ctx.long_press_ms, s_ctx.short_press_ms,
             s_ctx.sample_cfg_num, s_ctx.sample_period_ms);
    return ESP_OK;
}

esp_err_t touchkey_init(void)
{
    return touchkey_init_with_config(NULL);
}

uint32_t touchkey_take_events(void)
{
    uint32_t events;
    portENTER_CRITICAL(&s_counter_mux);
    events = s_pending_events;
    s_pending_events = 0;
    portEXIT_CRITICAL(&s_counter_mux);
    return events;
}

void touchkey_poll(void)
{
    if (!s_ctx.initialized) {
        return;
    }

    if (xSemaphoreTake(s_ctx.lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        return;
    }

    if (s_ctx.debug_sensor != NULL) {
        if (touch_button_sensor_handle_events(s_ctx.debug_sensor) == ESP_OK) {
            uint32_t amplitude = 0;
            touch_state_t state = TOUCH_STATE_INACTIVE;
            if (touch_button_sensor_get_data(s_ctx.debug_sensor, TOUCHKEY_TOUCH_CHANNEL, &amplitude) == ESP_OK) {
                s_ctx.status.amplitude = amplitude;
            }
            if (touch_button_sensor_get_state(s_ctx.debug_sensor, TOUCHKEY_TOUCH_CHANNEL, &state) == ESP_OK) {
                s_ctx.status.active = (state == TOUCH_STATE_ACTIVE);
            }
        }
    }

    uint32_t raw[SOC_TOUCH_SAMPLE_CFG_NUM] = { 0 };
    if (touch_sensor_lowlevel_get_data(TOUCHKEY_TOUCH_CHANNEL, raw) == ESP_OK) {
        uint32_t copy_num = s_ctx.sample_cfg_num;
        if (copy_num > SOC_TOUCH_SAMPLE_CFG_NUM) {
            copy_num = SOC_TOUCH_SAMPLE_CFG_NUM;
        }
        memcpy(s_ctx.status.raw, raw, copy_num * sizeof(uint32_t));
        s_ctx.status.raw_num = copy_num;
    }
    s_ctx.status.threshold = s_ctx.threshold;
    s_ctx.status.long_press_ms = s_ctx.long_press_ms;
    s_ctx.status.short_press_ms = s_ctx.short_press_ms;
    s_ctx.status.sample_period_ms = s_ctx.sample_period_ms;

    bool monitor = s_ctx.monitor_enabled;
    uint32_t interval_ms = s_ctx.monitor_interval_ms;
    int64_t now_us = esp_timer_get_time();
    bool do_print = false;
    touchkey_status_t snapshot = s_ctx.status;
    if (monitor && now_us >= s_ctx.next_monitor_us) {
        do_print = true;
        s_ctx.next_monitor_us = now_us + (int64_t)interval_ms * 1000;
    }

    bool stream = s_ctx.stream_enabled;
    bool do_stream = false;
    if (stream && now_us >= s_ctx.next_stream_us) {
        do_stream = true;
        s_ctx.next_stream_us = now_us + (int64_t)s_ctx.stream_interval_ms * 1000;
    }

    touchkey_event_record_t pending[TOUCHKEY_EVENT_RECORD_MAX];
    size_t pending_num = 0;
    portENTER_CRITICAL(&s_counter_mux);
    if (stream) {
        while (s_stream_event_pos != s_event_next && pending_num < TOUCHKEY_EVENT_RECORD_MAX) {
            pending[pending_num++] = s_events[s_stream_event_pos];
            s_stream_event_pos = (s_stream_event_pos + 1) % TOUCHKEY_EVENT_RECORD_MAX;
        }
    } else {
        s_stream_event_pos = s_event_next;
    }
    portEXIT_CRITICAL(&s_counter_mux);
    xSemaphoreGive(s_ctx.lock);

    if (do_print) {
        printf("TK amp=%" PRIu32 " thr=%" PRIu32 " state=%s raw=",
               snapshot.amplitude, snapshot.threshold,
               snapshot.active ? "ACTIVE" : "INACTIVE");
        for (uint32_t i = 0; i < snapshot.raw_num; i++) {
            printf("%s%" PRIu32, i ? "," : "", snapshot.raw[i]);
        }
        printf("\n");
    }
    if (do_stream) {
        printf("TKSTREAM,%" PRIu32 ",%" PRIu32 ",%" PRIu32 ",%d",
               (uint32_t)(now_us / 1000), snapshot.amplitude, snapshot.threshold,
               snapshot.active ? 1 : 0);
        for (uint32_t i = 0; i < snapshot.raw_num; i++) {
            printf(",%" PRIu32, snapshot.raw[i]);
        }
        printf("\n");
    }
    for (size_t i = 0; i < pending_num; i++) {
        printf("TKEVENT,%" PRIu32 ",%s,%" PRIu32 "\n",
               pending[i].time_ms,
               iot_button_get_event_str((button_event_t)pending[i].event),
               pending[i].press_ms);
    }
}


/*
 * Reconfigure the touch sensor for deep sleep wake-up on the TouchKey
 * channel. The normal gesture stack (iot_button + touch_sensor_lowlevel) is
 * torn down first because the low-level component keeps its touch controller
 * handle private; a minimal controller/channel is then created directly with
 * the IDF driver, configured for deep sleep wake-up and left scanning so a
 * touch wakes the chip. The chip resets on wake, so no restore is needed.
 */
esp_err_t touchkey_config_deep_sleep_wakeup(uint32_t threshold)
{
    if (threshold < TOUCHKEY_MIN_THRESHOLD || threshold > TOUCHKEY_MAX_THRESHOLD) {
        threshold = TOUCHKEY_DEFAULT_THRESHOLD;
    }

    if (s_ctx.initialized) {
        tk_destroy_objects();
        s_ctx.initialized = false;
    }
    (void)touch_sensor_lowlevel_stop();
    (void)touch_sensor_lowlevel_delete();

    touch_sensor_sample_config_t sample_cfg[TOUCH_SAMPLE_CFG_NUM] = {
        TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(200, 0, 11),
    };
    touch_sensor_config_t sens_cfg =
        TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, sample_cfg);
    touch_sensor_handle_t sens = NULL;
    esp_err_t ret = touch_sensor_new_controller(&sens_cfg, &sens);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: new controller failed: %s", esp_err_to_name(ret));
        return ret;
    }

    touch_channel_config_t chan_cfg = {};
    chan_cfg.active_thresh[0] = threshold;
    chan_cfg.charge_speed = TOUCH_CHARGE_SPEED_7;
    chan_cfg.init_charge_volt = TOUCH_INIT_CHARGE_VOLT_FLOAT;
    touch_channel_handle_t chan = NULL;
    ret = touch_sensor_new_channel(sens, TOUCHKEY_TOUCH_CHANNEL, &chan_cfg, &chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: new channel failed: %s", esp_err_to_name(ret));
        touch_sensor_del_controller(sens);
        return ret;
    }

    touch_sensor_filter_config_t filter_cfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    ret = touch_sensor_config_filter(sens, &filter_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: config filter failed: %s", esp_err_to_name(ret));
        touch_sensor_del_channel(chan);
        touch_sensor_del_controller(sens);
        return ret;
    }

    /* Initial scanning establishes the channel benchmark before sleep. */
    ret = touch_sensor_enable(sens);
    if (ret == ESP_OK) {
        for (int i = 0; i < 3; i++) {
            ret = touch_sensor_trigger_oneshot_scanning(sens, 2000);
            if (ret != ESP_OK) break;
        }
        (void)touch_sensor_disable(sens);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: initial scan failed: %s", esp_err_to_name(ret));
        touch_sensor_del_channel(chan);
        touch_sensor_del_controller(sens);
        return ret;
    }

    touch_sleep_config_t slp_cfg =
        TOUCH_SENSOR_DEFAULT_DSLP_PD_CONFIG(chan, threshold);
    ret = touch_sensor_config_sleep_wakeup(sens, &slp_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: sleep wakeup config failed: %s", esp_err_to_name(ret));
        touch_sensor_del_channel(chan);
        touch_sensor_del_controller(sens);
        return ret;
    }

    ret = touch_sensor_enable(sens);
    if (ret == ESP_OK) {
        ret = touch_sensor_start_continuous_scanning(sens);
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wake: start scanning failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ESP_LOGI(TAG, "deep sleep wake-up ready: touch channel %d (GPIO%d), threshold=%" PRIu32,
             TOUCHKEY_TOUCH_CHANNEL, TOUCHKEY_GPIO_NUM, threshold);
    return ESP_OK;
}

void touchkey_get_status(touchkey_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!s_ctx.initialized) {
        return;
    }

    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    *out = s_ctx.status;
    out->threshold = s_ctx.threshold;
    out->long_press_ms = s_ctx.long_press_ms;
    out->short_press_ms = s_ctx.short_press_ms;
    out->sample_period_ms = s_ctx.sample_period_ms;
    xSemaphoreGive(s_ctx.lock);

    portENTER_CRITICAL(&s_counter_mux);
    out->press_count = s_press_count;
    out->short_count = s_short_count;
    out->long_count = s_long_count;
    portEXIT_CRITICAL(&s_counter_mux);
}

esp_err_t touchkey_set_threshold(uint32_t threshold)
{
    ESP_RETURN_ON_FALSE(s_ctx.initialized, ESP_ERR_INVALID_STATE, TAG, "touchkey not initialized");
    ESP_RETURN_ON_FALSE(threshold >= TOUCHKEY_MIN_THRESHOLD && threshold <= TOUCHKEY_MAX_THRESHOLD,
                        ESP_ERR_INVALID_ARG, TAG, "threshold must be %u..%u",
                        TOUCHKEY_MIN_THRESHOLD, TOUCHKEY_MAX_THRESHOLD);
    return tk_reconfigure(threshold, s_ctx.long_press_ms, s_ctx.short_press_ms);
}

esp_err_t touchkey_set_press_times(uint32_t long_ms, uint32_t short_ms)
{
    ESP_RETURN_ON_FALSE(s_ctx.initialized, ESP_ERR_INVALID_STATE, TAG, "touchkey not initialized");
    ESP_RETURN_ON_FALSE(long_ms >= TOUCHKEY_MIN_LONG_MS && long_ms <= TOUCHKEY_MAX_LONG_MS,
                        ESP_ERR_INVALID_ARG, TAG, "long press time must be %u..%u ms",
                        TOUCHKEY_MIN_LONG_MS, TOUCHKEY_MAX_LONG_MS);
    ESP_RETURN_ON_FALSE(short_ms >= TOUCHKEY_MIN_SHORT_MS && short_ms <= TOUCHKEY_MAX_SHORT_MS,
                        ESP_ERR_INVALID_ARG, TAG, "short press time must be %u..%u ms",
                        TOUCHKEY_MIN_SHORT_MS, TOUCHKEY_MAX_SHORT_MS);
    ESP_RETURN_ON_FALSE(long_ms > short_ms + 50, ESP_ERR_INVALID_ARG, TAG,
                        "long press time must exceed short press time by at least 50 ms");
    return tk_reconfigure(s_ctx.threshold, long_ms, short_ms);
}

void touchkey_reset_counters(void)
{
    portENTER_CRITICAL(&s_counter_mux);
    s_press_count = 0;
    s_short_count = 0;
    s_long_count = 0;
    portEXIT_CRITICAL(&s_counter_mux);
}

void touchkey_set_event_log_enabled(bool enabled)
{
    portENTER_CRITICAL(&s_counter_mux);
    s_event_log_enabled = enabled;
    portEXIT_CRITICAL(&s_counter_mux);
}

bool touchkey_get_event_log_enabled(void)
{
    bool enabled;
    portENTER_CRITICAL(&s_counter_mux);
    enabled = s_event_log_enabled;
    portEXIT_CRITICAL(&s_counter_mux);
    return enabled;
}

void touchkey_clear_events(void)
{
    portENTER_CRITICAL(&s_counter_mux);
    s_event_next = 0;
    s_event_count = 0;
    s_stream_event_pos = 0;
    portEXIT_CRITICAL(&s_counter_mux);
}

size_t touchkey_copy_events(touchkey_event_record_t *out, size_t max_count)
{
    if (out == NULL || max_count == 0) {
        return 0;
    }

    portENTER_CRITICAL(&s_counter_mux);
    size_t count = s_event_count;
    if (count > max_count) {
        count = max_count;
    }
    /* Skip the oldest records when the caller asks for fewer than stored */
    size_t skip = s_event_count - count;
    size_t start = (s_event_next + TOUCHKEY_EVENT_RECORD_MAX - s_event_count) % TOUCHKEY_EVENT_RECORD_MAX;
    for (size_t i = 0; i < count; i++) {
        out[i] = s_events[(start + skip + i) % TOUCHKEY_EVENT_RECORD_MAX];
    }
    portEXIT_CRITICAL(&s_counter_mux);
    return count;
}

void touchkey_monitor_set(bool enabled, uint32_t interval_ms)
{
    if (!s_ctx.initialized) {
        return;
    }
    if (interval_ms < 10) {
        interval_ms = 10;
    }
    if (interval_ms > 10000) {
        interval_ms = 10000;
    }
    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    s_ctx.monitor_enabled = enabled;
    if (interval_ms > 0) {
        s_ctx.monitor_interval_ms = interval_ms;
    }
    s_ctx.next_monitor_us = esp_timer_get_time() + (int64_t)s_ctx.monitor_interval_ms * 1000;
    xSemaphoreGive(s_ctx.lock);
}

bool touchkey_monitor_enabled(void)
{
    if (!s_ctx.initialized) {
        return false;
    }
    return s_ctx.monitor_enabled;
}

uint32_t touchkey_monitor_interval_ms(void)
{
    if (!s_ctx.initialized) {
        return 0;
    }
    return s_ctx.monitor_interval_ms;
}

void touchkey_stream_set(bool enabled, uint32_t interval_ms)
{
    if (!s_ctx.initialized) {
        return;
    }
    if (interval_ms < 10) {
        interval_ms = 10;
    }
    if (interval_ms > 5000) {
        interval_ms = 5000;
    }
    xSemaphoreTake(s_ctx.lock, portMAX_DELAY);
    s_ctx.stream_enabled = enabled;
    if (interval_ms > 0) {
        s_ctx.stream_interval_ms = interval_ms;
    }
    s_ctx.next_stream_us = esp_timer_get_time() + (int64_t)s_ctx.stream_interval_ms * 1000;
    portENTER_CRITICAL(&s_counter_mux);
    s_stream_event_pos = s_event_next;
    portEXIT_CRITICAL(&s_counter_mux);
    xSemaphoreGive(s_ctx.lock);
}

bool touchkey_stream_enabled(void)
{
    if (!s_ctx.initialized) {
        return false;
    }
    return s_ctx.stream_enabled;
}

uint32_t touchkey_stream_interval_ms(void)
{
    if (!s_ctx.initialized) {
        return 0;
    }
    return s_ctx.stream_interval_ms;
}
