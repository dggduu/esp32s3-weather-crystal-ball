// Wi-Fi antenna test: scan nearby APs (RSSI), optionally connect to an AP.
//
// The PCB antenna path is E1 -> C1/L1/L2 matching network -> ESP32-S3 LNA_IN.
// A working antenna shows nearby APs with reasonable RSSI; covering the
// antenna with a hand / metal should visibly drop the strongest RSSI.

#include "sdkconfig.h"

#if CONFIG_TEST_WIFI

#include "test_board.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "TEST_WIFI";

#define MAX_AP_SCAN 20
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

static EventGroupHandle_t s_wifi_events;
static esp_netif_t *s_sta_netif;
static int s_retry;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* Connection is started explicitly by wifi_task after the scan. */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "STA disconnected, reason=%d", d ? d->reason : -1);
        if (d && d->reason == WIFI_REASON_NO_AP_FOUND) {
            ESP_LOGW(TAG, "reason 201 = NO_AP_FOUND: SSID \"%s\" not seen on 2.4 GHz "
                     "(SSID is case-sensitive, check it against the scan list above)",
                     CONFIG_TEST_WIFI_SSID);
        }
        if (s_retry < 3) {
            s_retry++;
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(s_wifi_events, WIFI_FAIL_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP: " IPSTR " gateway: " IPSTR, IP2STR(&e->ip_info.ip),
                 IP2STR(&e->ip_info.gw));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static bool do_scan(void)
{
    wifi_scan_config_t scan_cfg = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = true,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "scan start failed: %s", esp_err_to_name(err));
        return false;
    }

    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    wifi_ap_record_t *records = calloc(MAX_AP_SCAN, sizeof(wifi_ap_record_t));
    if (!records) {
        return false;
    }
    uint16_t n = MAX_AP_SCAN;
    err = esp_wifi_scan_get_ap_records(&n, records);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "get ap records failed: %s", esp_err_to_name(err));
        free(records);
        return false;
    }

    /* Sort by RSSI descending (simple selection sort, n <= 20). */
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (records[j].rssi > records[i].rssi) {
                wifi_ap_record_t t = records[i];
                records[i] = records[j];
                records[j] = t;
            }
        }
    }

    int8_t best = -127;
    if (n > 0) best = records[0].rssi;
    ESP_LOGI(TAG, "scan done: %u AP(s) found (shown %u), strongest RSSI=%d dBm",
             count, n, best);
    for (int i = 0; i < n; i++) {
        const wifi_ap_record_t *r = &records[i];
        ESP_LOGI(TAG, "  #%02d  RSSI=%4d dBm  ch=%2d  auth=%d  ssid=%.32s",
                 i + 1, r->rssi, r->primary, r->authmode, (const char *)r->ssid);
    }
    free(records);
    return n > 0;
}

static void wifi_task(void *arg)
{
    (void)arg;
    bool has_ssid = strlen(CONFIG_TEST_WIFI_SSID) > 0;

    if (!do_scan()) {
        ESP_LOGE(TAG, "FAIL: no AP found - check antenna (E1/C1/L1/L2) or RF path");
    } else {
        ESP_LOGI(TAG, "PASS: antenna receives Wi-Fi beacons");
    }

    if (has_ssid) {
        ESP_LOGI(TAG, "connecting to SSID \"%s\" (password %s) ...",
                 CONFIG_TEST_WIFI_SSID,
                 strlen(CONFIG_TEST_WIFI_PASSWORD) ? "set" : "empty/open");
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
        s_retry = 0;
        esp_wifi_connect();
        EventBits_t bits = xEventGroupWaitBits(s_wifi_events,
                                               WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                               pdFALSE, pdFALSE,
                                               pdMS_TO_TICKS(CONFIG_TEST_WIFI_CONNECT_TIMEOUT_SEC * 1000));
        if (bits & WIFI_CONNECTED_BIT) {
            ESP_LOGI(TAG, "PASS: connected to \"%s\"", CONFIG_TEST_WIFI_SSID);
            for (;;) {
                wifi_ap_record_t ap;
                if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                    ESP_LOGI(TAG, "connected: RSSI=%d dBm, ch=%d", ap.rssi, ap.primary);
                }
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
        } else {
            ESP_LOGE(TAG, "FAIL: could not connect to \"%s\" within %d s",
                     CONFIG_TEST_WIFI_SSID, CONFIG_TEST_WIFI_CONNECT_TIMEOUT_SEC);
        }
        vTaskDelete(NULL);
        return;
    }

    if (CONFIG_TEST_WIFI_SCAN_INTERVAL_SEC == 0) {
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_TEST_WIFI_SCAN_INTERVAL_SEC * 1000));
        do_scan();
    }
}

esp_err_t test_wifi_start(void)
{
    ESP_LOGI(TAG, "=== Wi-Fi test: STA scan%s ===",
             strlen(CONFIG_TEST_WIFI_SSID) ? " + connect" : " only");

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: nvs_flash_init: %s", esp_err_to_name(err));
        return err;
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    (void)s_sta_netif;

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: esp_wifi_init: %s", esp_err_to_name(err));
        return err;
    }

    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                               wifi_event_handler, NULL));

    wifi_config_t wifi_cfg = {0};
    strlcpy((char *)wifi_cfg.sta.ssid, CONFIG_TEST_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, CONFIG_TEST_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = strlen(CONFIG_TEST_WIFI_PASSWORD) ? WIFI_AUTH_WPA2_PSK
                                                                         : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: esp_wifi_start: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(wifi_task, "test_wifi", 4096, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PASS: Wi-Fi driver started, scan task running");
    return ESP_OK;
}

#endif /* CONFIG_TEST_WIFI */
