// USB CDC (USB-Serial-JTAG device port) connectivity test.
//
// On boot: installs the USB-Serial-JTAG driver, waits for the host to
// enumerate/connect (SOF packets received), then optionally echoes received
// bytes back to the host and prints RX/TX statistics periodically.
// PASS: driver installed and host connection detected.

#include "sdkconfig.h"

#if CONFIG_TEST_USB_CDC

#include "test_board.h"

#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <inttypes.h>
#include <string.h>

static const char *TAG = "TEST_USB_CDC";

static void usb_cdc_task(void *arg)
{
    (void)arg;
    bool pass_logged = false;

    if (!usb_serial_jtag_is_connected()) {
        ESP_LOGI(TAG, "waiting for USB host connection (up to %d s) ...",
                 CONFIG_TEST_USB_CDC_CONNECT_TIMEOUT_SEC);
    }
    TickType_t start = xTaskGetTickCount();
    while (!usb_serial_jtag_is_connected()) {
        if (CONFIG_TEST_USB_CDC_CONNECT_TIMEOUT_SEC > 0 &&
            (xTaskGetTickCount() - start) >= pdMS_TO_TICKS(CONFIG_TEST_USB_CDC_CONNECT_TIMEOUT_SEC * 1000)) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    if (usb_serial_jtag_is_connected()) {
        ESP_LOGI(TAG, "PASS: USB CDC connected to host (SOF received)");
        pass_logged = true;
    } else {
        ESP_LOGE(TAG, "FAIL: no USB host detected within %d s - check USB cable/connector and GPIO19/20",
                 CONFIG_TEST_USB_CDC_CONNECT_TIMEOUT_SEC);
    }

    uint8_t buf[64];
    uint32_t rx_total = 0, tx_total = 0;
    TickType_t last_stat = xTaskGetTickCount();
    bool was_connected = usb_serial_jtag_is_connected();

    for (;;) {
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), pdMS_TO_TICKS(100));
        if (n > 0) {
            rx_total += (uint32_t)n;
#if CONFIG_TEST_USB_CDC_ECHO
            int w = usb_serial_jtag_write_bytes(buf, (size_t)n, pdMS_TO_TICKS(100));
            if (w > 0) {
                tx_total += (uint32_t)w;
            }
            usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(100));
#endif
        }

        bool connected = usb_serial_jtag_is_connected();
        if (connected != was_connected) {
            if (connected) {
                ESP_LOGI(TAG, "USB host connected");
                if (!pass_logged) {
                    ESP_LOGI(TAG, "PASS: USB CDC connected to host (SOF received)");
                    pass_logged = true;
                }
            } else {
                ESP_LOGW(TAG, "USB host disconnected");
            }
            was_connected = connected;
        }

        if ((xTaskGetTickCount() - last_stat) >= pdMS_TO_TICKS(CONFIG_TEST_USB_CDC_STAT_INTERVAL_SEC * 1000)) {
            last_stat = xTaskGetTickCount();
            ESP_LOGI(TAG, "connected=%d rx=%" PRIu32 " B tx=%" PRIu32 " B",
                     connected ? 1 : 0, rx_total, tx_total);
        }
    }
}

esp_err_t test_usb_cdc_start(void)
{
    ESP_LOGI(TAG, "=== USB CDC test (USB-Serial-JTAG device) ===");

    if (usb_serial_jtag_is_driver_installed()) {
        ESP_LOGW(TAG, "driver already installed, reusing it");
    } else {
        usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
        cfg.tx_buffer_size = CONFIG_TEST_USB_CDC_TX_BUFFER;
        cfg.rx_buffer_size = CONFIG_TEST_USB_CDC_RX_BUFFER;
        esp_err_t err = usb_serial_jtag_driver_install(&cfg);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "FAIL: usb_serial_jtag_driver_install: %s", esp_err_to_name(err));
            return err;
        }
    }

    if (xTaskCreate(usb_cdc_task, "test_usb_cdc", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PASS: USB CDC driver installed, task running");
    return ESP_OK;
}

#endif /* CONFIG_TEST_USB_CDC */
