/*
 * Board function test firmware for "基于 ESP32S3 的电子水晶球" (ESP32-S3R8).
 *
 * Independent tests selected in menuconfig (Board Function Tests):
 *   1. Wi-Fi antenna  (test_wifi.c)
 *   2. IMU LSM6DS3TR-C over I2C (test_imu.c)
 *   3. LCD ST77916 360x360 QSPI (test_lcd.c)
 *   4. I2S MAX98357A + speaker (test_i2s.c)
 *   5. TouchKey on GPIO6 (test_touch.c)
 *   6. Battery ADC on GPIO4, 1:1 divider (test_bat.c)
 *   7. HTTP client connectivity test (test_http.c)
 *   8. USB CDC device connectivity test (test_usb_cdc.c)
 */

#include <inttypes.h>
#include <stdio.h>

#include "sdkconfig.h"

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "test_board.h"

static const char *TAG = "APP";

static const char *result_str(esp_err_t err) __attribute__((unused));
static const char *result_str(esp_err_t err)
{
    return err == ESP_OK ? "PASS" : "FAIL";
}

#ifdef CONFIG_TEST_WIFI
#define TEST_WIFI_ON "on"
#else
#define TEST_WIFI_ON "off"
#endif
#ifdef CONFIG_TEST_IMU
#define TEST_IMU_ON "on"
#else
#define TEST_IMU_ON "off"
#endif
#ifdef CONFIG_TEST_LCD
#define TEST_LCD_ON "on"
#else
#define TEST_LCD_ON "off"
#endif
#ifdef CONFIG_TEST_I2S
#define TEST_I2S_ON "on"
#else
#define TEST_I2S_ON "off"
#endif
#ifdef CONFIG_TEST_TOUCH
#define TEST_TOUCH_ON "on"
#else
#define TEST_TOUCH_ON "off"
#endif
#ifdef CONFIG_TEST_BAT
#define TEST_BAT_ON "on"
#else
#define TEST_BAT_ON "off"
#endif
#ifdef CONFIG_TEST_HTTP
#define TEST_HTTP_ON "on"
#else
#define TEST_HTTP_ON "off"
#endif
#ifdef CONFIG_TEST_USB_CDC
#define TEST_USB_CDC_ON "on"
#else
#define TEST_USB_CDC_ON "off"
#endif
#if defined(CONFIG_TEST_I2S_MODE_COMM)
#define I2S_MODE_STR "comm"
#elif defined(CONFIG_TEST_I2S_MODE_TONE)
#define I2S_MODE_STR "tone"
#else
#define I2S_MODE_STR "-"
#endif

void app_main(void)
{
    printf("\n=====================================================\n");
    printf("  ESP32-S3 Board Function Test\n");
    printf("  Wi-Fi:%s  IMU:%s  LCD:%s  I2S:%s  TOUCH:%s  BAT:%s  HTTP:%s  USB_CDC:%s\n",
           TEST_WIFI_ON, TEST_IMU_ON, TEST_LCD_ON, TEST_I2S_ON, TEST_TOUCH_ON, TEST_BAT_ON,
           TEST_HTTP_ON, TEST_USB_CDC_ON);
    printf("=====================================================\n");

    esp_chip_info_t chip_info;
    uint32_t flash_size = 0;
    esp_chip_info(&chip_info);
    esp_flash_get_size(NULL, &flash_size);
    printf("chip: %s rev v%d.%d, %d core(s), %" PRIu32 "MB flash, free heap %" PRIu32 "\n",
           CONFIG_IDF_TARGET, chip_info.revision / 100, chip_info.revision % 100,
           chip_info.cores, flash_size / (1024 * 1024),
           (uint32_t)esp_get_free_heap_size());

    esp_err_t r_lcd = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_imu = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_i2s = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_wifi = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_touch = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_bat = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_http = ESP_ERR_NOT_SUPPORTED;
    esp_err_t r_usb_cdc = ESP_ERR_NOT_SUPPORTED;

#if CONFIG_TEST_LCD
    r_lcd = test_lcd_start();
#endif
#if CONFIG_TEST_IMU
    r_imu = test_imu_start();
#endif
#if CONFIG_TEST_I2S
    r_i2s = test_i2s_start();
#endif
#if CONFIG_TEST_WIFI
    r_wifi = test_wifi_start();
#endif
#if CONFIG_TEST_TOUCH
    r_touch = test_touch_start();
#endif
#if CONFIG_TEST_BAT
    r_bat = test_bat_start();
#endif
#if CONFIG_TEST_HTTP
    r_http = test_http_start();
#endif
#if CONFIG_TEST_USB_CDC
    r_usb_cdc = test_usb_cdc_start();
#endif

    printf("\n---------------- TEST SUMMARY ----------------\n");
#if CONFIG_TEST_LCD
    printf("  LCD   (ST77916 QSPI)    : %s\n", result_str(r_lcd));
#endif
#if CONFIG_TEST_IMU
    printf("  IMU   (LSM6DS3TR-C I2C) : %s\n", result_str(r_imu));
#endif
#if CONFIG_TEST_I2S
    printf("  I2S   (MAX98357A %-4s)  : %s\n", I2S_MODE_STR, result_str(r_i2s));
#endif
#if CONFIG_TEST_WIFI
    printf("  WIFI  (antenna scan)    : %s\n", result_str(r_wifi));
#endif
#if CONFIG_TEST_TOUCH
    printf("  TOUCH (GPIO%d touchkey)  : %s\n", CONFIG_TEST_TOUCH_CHANNEL, result_str(r_touch));
#endif
#if CONFIG_TEST_BAT
    printf("  BAT   (GPIO4 ADC 1:1)   : %s\n", result_str(r_bat));
#endif
#if CONFIG_TEST_HTTP
    printf("  HTTP  (client GET)      : %s\n", result_str(r_http));
#endif
#if CONFIG_TEST_USB_CDC
    printf("  USB_CDC (USJ device)    : %s\n", result_str(r_usb_cdc));
#endif
    printf("----------------------------------------------\n\n");

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        ESP_LOGI(TAG, "alive, uptime %" PRIu32 " s, free heap %" PRIu32 " B, min %" PRIu32 " B",
                 (uint32_t)(esp_timer_get_time() / 1000000),
                 (uint32_t)esp_get_free_heap_size(),
                 (uint32_t)esp_get_minimum_free_heap_size());
    }
}
