// TouchKey test: capacitive touch pad on GPIO6.
//
// Board wiring (from EasyEDA schematic):
//   U9 "Touch-插件" pad -> R25 510R -> GPIO6 (ESP32-S3 touch channel 6).
//
// Uses the ESP-IDF touch sensor driver (driver/touch_sens.h). After the
// initial scan the benchmark is read and the channel active threshold is
// calibrated to benchmark * CONFIG_TEST_TOUCH_THRESHOLD_PERMILLE / 1000.
// The task prints benchmark / smooth / delta and PRESSED / RELEASED events.

#include "sdkconfig.h"

#if CONFIG_TEST_TOUCH

#include "test_board.h"

#include "driver/touch_sens.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>

static const char *TAG = "TEST_TOUCH";

#define TOUCH_CHAN_ID CONFIG_TEST_TOUCH_CHANNEL

static touch_sensor_handle_t s_sens;
static touch_channel_handle_t s_chan;
static volatile bool s_pressed;
static volatile uint32_t s_press_count;
static volatile uint32_t s_release_count;

static bool on_active_cb(touch_sensor_handle_t sens, const touch_active_event_data_t *event,
                         void *user_ctx)
{
    (void)sens;
    (void)user_ctx;
    if (event->chan_id == TOUCH_CHAN_ID) {
        s_pressed = true;
        s_press_count++;
    }
    return false;
}

static bool on_inactive_cb(touch_sensor_handle_t sens, const touch_inactive_event_data_t *event,
                           void *user_ctx)
{
    (void)sens;
    (void)user_ctx;
    if (event->chan_id == TOUCH_CHAN_ID) {
        s_pressed = false;
        s_release_count++;
    }
    return false;
}

static void touch_task(void *arg)
{
    (void)arg;
    bool was_pressed = false;
    for (;;) {
        uint32_t smooth = 0, benchmark = 0;
        esp_err_t err = touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_SMOOTH, &smooth);
        if (err == ESP_OK) {
            touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &benchmark);
        }
        bool pressed = s_pressed;
        if (pressed != was_pressed) {
            if (pressed) {
                ESP_LOGI(TAG, ">>> PRESSED  (t=%" PRIu32 " ms, presses=%" PRIu32 ")",
                         (uint32_t)(esp_timer_get_time() / 1000), s_press_count);
            } else {
                ESP_LOGI(TAG, "<<< RELEASED (t=%" PRIu32 " ms, releases=%" PRIu32 ")",
                         (uint32_t)(esp_timer_get_time() / 1000), s_release_count);
            }
            was_pressed = pressed;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "read smooth data failed: %s", esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "ch%d benchmark=%" PRIu32 " smooth=%" PRIu32 " delta=%" PRId32
                     " pressed=%d presses=%" PRIu32 " releases=%" PRIu32,
                     TOUCH_CHAN_ID, benchmark, smooth,
                     (int32_t)(smooth - benchmark), pressed ? 1 : 0,
                     s_press_count, s_release_count);
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_TEST_TOUCH_PRINT_INTERVAL_MS));
    }
}

esp_err_t test_touch_start(void)
{
    ESP_LOGI(TAG, "=== TouchKey test: GPIO%d / touch CH%d ===",
             CONFIG_TEST_TOUCH_CHANNEL, TOUCH_CHAN_ID);

    /* Default V2 (ESP32-S3) sample configuration. */
    touch_sensor_sample_config_t sample_cfg[TOUCH_SAMPLE_CFG_NUM] = {
        TOUCH_SENSOR_V2_DEFAULT_SAMPLE_CONFIG(500, TOUCH_VOLT_LIM_L_0V5, TOUCH_VOLT_LIM_H_2V2),
    };
    touch_sensor_config_t sens_cfg =
        TOUCH_SENSOR_DEFAULT_BASIC_CONFIG(1, sample_cfg);
    esp_err_t err = touch_sensor_new_controller(&sens_cfg, &s_sens);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_new_controller: %s", esp_err_to_name(err));
        return err;
    }

    /* Initial estimated threshold; replaced after benchmark calibration. */
    touch_channel_config_t chan_cfg = {
        .active_thresh = {1000},
        .charge_speed = TOUCH_CHARGE_SPEED_7,
        .init_charge_volt = TOUCH_INIT_CHARGE_VOLT_DEFAULT,
    };
    err = touch_sensor_new_channel(s_sens, TOUCH_CHAN_ID, &chan_cfg, &s_chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_new_channel: %s", esp_err_to_name(err));
        return err;
    }
    touch_chan_info_t info = {};
    if (touch_sensor_get_channel_info(s_chan, &info) == ESP_OK) {
        ESP_LOGI(TAG, "channel %d mapped to GPIO%d", TOUCH_CHAN_ID, info.chan_gpio);
    }

    touch_sensor_filter_config_t filter_cfg = TOUCH_SENSOR_DEFAULT_FILTER_CONFIG();
    err = touch_sensor_config_filter(s_sens, &filter_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_config_filter: %s", esp_err_to_name(err));
        return err;
    }

    /* Initial scan: enable, scan a few times to settle benchmark, disable. */
    err = touch_sensor_enable(s_sens);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_enable: %s", esp_err_to_name(err));
        return err;
    }
    for (int i = 0; i < 3; i++) {
        err = touch_sensor_trigger_oneshot_scanning(s_sens, 2000);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "FAIL: initial scan %d: %s", i + 1, esp_err_to_name(err));
            return err;
        }
    }
    touch_sensor_disable(s_sens);

    uint32_t benchmark = 0;
    err = touch_channel_read_data(s_chan, TOUCH_CHAN_DATA_TYPE_BENCHMARK, &benchmark);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: read benchmark: %s", esp_err_to_name(err));
        return err;
    }
    uint32_t thresh = benchmark * CONFIG_TEST_TOUCH_THRESHOLD_PERMILLE / 1000;
    if (thresh < 10) {
        thresh = 10;
    }
    if (benchmark == 0) {
        ESP_LOGW(TAG, "benchmark is 0 - pad may be floating or not connected");
    }
    ESP_LOGI(TAG, "initial benchmark=%" PRIu32 ", active_thresh=%" PRIu32
             " (%d per-mille)", benchmark, thresh, CONFIG_TEST_TOUCH_THRESHOLD_PERMILLE);

    touch_channel_config_t cal_cfg = chan_cfg;
    cal_cfg.active_thresh[0] = thresh;
    err = touch_sensor_reconfig_channel(s_chan, &cal_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_reconfig_channel: %s", esp_err_to_name(err));
        return err;
    }

    touch_event_callbacks_t cbs = {
        .on_active = on_active_cb,
        .on_inactive = on_inactive_cb,
    };
    err = touch_sensor_register_callbacks(s_sens, &cbs, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_register_callbacks: %s", esp_err_to_name(err));
        return err;
    }

    err = touch_sensor_enable(s_sens);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_enable: %s", esp_err_to_name(err));
        return err;
    }
    err = touch_sensor_start_continuous_scanning(s_sens);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: touch_sensor_start_continuous_scanning: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(touch_task, "test_touch", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "PASS: touch controller running on CH%d, touch the pad to test",
             TOUCH_CHAN_ID);
    return ESP_OK;
}

#endif /* CONFIG_TEST_TOUCH */
