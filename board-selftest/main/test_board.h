#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each test initializes its peripheral, prints results on the console and
 * keeps running in the background (prints samples / scans / tone). The return
 * value reports the initial bring-up result:
 *   ESP_OK        -> test started, PASS printed
 *   other esp_err -> bring-up failed, FAIL printed
 */

esp_err_t test_lcd_start(void);
esp_err_t test_imu_start(void);
esp_err_t test_i2s_start(void);
esp_err_t test_wifi_start(void);
esp_err_t test_touch_start(void);
esp_err_t test_bat_start(void);
esp_err_t test_http_start(void);
esp_err_t test_usb_cdc_start(void);

#ifdef __cplusplus
}
#endif
