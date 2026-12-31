// Battery voltage test: GPIO4 = ADC1 channel 3, 1:1 resistor divider.
//
// Board circuit (from EasyEDA schematic):
//   VBAT -- R9 100k --+-- GPIO4 (BAT_ADC) -- R12 100k -- GND, C26 100nF.
//   So VBAT = 2 x GPIO4 pin voltage (CONFIG_TEST_BAT_RATIO_X10 = 20).
//   ESP32-S3: GPIO4 = ADC1_CH3, 12 dB attenuation covers up to ~3.1 V
//   (battery 4.2 V -> 2.1 V at the pin).

#include "sdkconfig.h"

#if CONFIG_TEST_BAT

#include "test_board.h"

#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdbool.h>

static const char *TAG = "TEST_BAT";

#define BAT_ADC_UNIT  ADC_UNIT_1
#define BAT_ADC_CHAN  ADC_CHANNEL_3 /* GPIO4 */
#define BAT_ADC_ATTEN ADC_ATTEN_DB_12

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static bool s_calibrated;

static int read_raw_avg(void)
{
    int n = CONFIG_TEST_BAT_SAMPLES;
    int sum = 0, ok = 0;
    for (int i = 0; i < n; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc, BAT_ADC_CHAN, &raw) == ESP_OK) {
            sum += raw;
            ok++;
        }
    }
    return ok ? sum / ok : 0;
}

static int read_pin_mv(int raw)
{
    if (s_calibrated) {
        int mv = 0;
        if (adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
            return mv;
        }
    }
    /* Fallback: ~3.1 V full scale at 12 dB on 12-bit ADC. */
    return raw * 3100 / 4095;
}

static void bat_task(void *arg)
{
    (void)arg;
    for (;;) {
        int raw = read_raw_avg();
        int pin_mv = read_pin_mv(raw);
        int vbat_mv = pin_mv * CONFIG_TEST_BAT_RATIO_X10 / 10;
        ESP_LOGI(TAG, "VBAT=%d.%03d V (pin=%d mV, raw=%d)%s",
                 vbat_mv / 1000, vbat_mv % 1000, pin_mv, raw,
                 vbat_mv < 3300 ? "  [LOW <3.3V]" : "");
        vTaskDelay(pdMS_TO_TICKS(CONFIG_TEST_BAT_INTERVAL_MS));
    }
}

esp_err_t test_bat_start(void)
{
    ESP_LOGI(TAG, "=== Battery ADC test: GPIO4 / ADC1_CH3, ratio x%d/10 ===",
             CONFIG_TEST_BAT_RATIO_X10);

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = BAT_ADC_UNIT,
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: adc_oneshot_new_unit: %s", esp_err_to_name(err));
        return err;
    }
    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_oneshot_config_channel(s_adc, BAT_ADC_CHAN, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: adc_oneshot_config_channel: %s", esp_err_to_name(err));
        return err;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id = BAT_ADC_UNIT,
        .chan = BAT_ADC_CHAN,
        .atten = BAT_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali) == ESP_OK) {
        s_calibrated = true;
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!s_calibrated) {
        adc_cali_line_fitting_config_t cali_cfg = {
            .unit_id = BAT_ADC_UNIT,
            .atten = BAT_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        if (adc_cali_create_scheme_line_fitting(&cali_cfg, &s_cali) == ESP_OK) {
            s_calibrated = true;
        }
    }
#endif
    if (!s_calibrated) {
        ESP_LOGW(TAG, "no ADC calibration scheme, using raw scaling");
    }

    int raw = read_raw_avg();
    int pin_mv = read_pin_mv(raw);
    int vbat_mv = pin_mv * CONFIG_TEST_BAT_RATIO_X10 / 10;
    ESP_LOGI(TAG, "initial: raw=%d pin=%d mV -> VBAT=%d mV (cali=%d)",
             raw, pin_mv, vbat_mv, s_calibrated ? 1 : 0);
    if (raw == 0) {
        ESP_LOGE(TAG, "FAIL: ADC raw is 0 - check GPIO4 divider R9/R12");
        return ESP_ERR_INVALID_RESPONSE;
    }

    if (xTaskCreate(bat_task, "test_bat", 3072, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PASS: battery ADC running (1:1 divider, VBAT = 2 x pin)");
    return ESP_OK;
}

#endif /* CONFIG_TEST_BAT */
