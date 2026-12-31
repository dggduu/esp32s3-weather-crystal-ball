// HTTP client connectivity test.
//
// On boot: connect to the Wi-Fi AP configured in menuconfig, then issue an
// HTTP(S) GET request to the URL configured in menuconfig and report the
// status code, content length and a snippet of the response body.
// PASS: TCP/TLS connection succeeds and an HTTP response is received.

#include "sdkconfig.h"

#if CONFIG_TEST_HTTP

#include "test_board.h"

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <stdlib.h>
#include <string.h>

static const char *TAG = "TEST_HTTP";

#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
#define HTTP_BODY_SNIPPET 256

static EventGroupHandle_t s_wifi_events;
static int s_retry;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "STA disconnected, reason=%d", d ? d->reason : -1);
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

typedef struct {
    char buf[HTTP_BODY_SNIPPET + 1];
    int len;
    int total;
} http_body_t;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    http_body_t *body = (http_body_t *)evt->user_data;
    switch (evt->event_id) {
    case HTTP_EVENT_ON_DATA:
        if (body && evt->data_len > 0) {
            int copy = HTTP_BODY_SNIPPET - body->len;
            if (copy > evt->data_len) copy = evt->data_len;
            if (copy > 0) {
                memcpy(body->buf + body->len, evt->data, copy);
                body->len += copy;
                body->buf[body->len] = '\0';
            }
            body->total += evt->data_len;
        }
        break;
    default:
        break;
    }
    return ESP_OK;
}

static esp_err_t http_get_once(void)
{
    http_body_t *body = calloc(1, sizeof(http_body_t));
    if (!body) {
        return ESP_ERR_NO_MEM;
    }

    bool is_https = strncmp(CONFIG_TEST_HTTP_URL, "https://", 8) == 0;
    esp_http_client_config_t cfg = {
        .url = CONFIG_TEST_HTTP_URL,
        .method = HTTP_METHOD_GET,
        .timeout_ms = CONFIG_TEST_HTTP_TIMEOUT_SEC * 1000,
        .event_handler = http_event_handler,
        .user_data = body,
        .buffer_size = 1024,
#if CONFIG_TEST_HTTP_TLS_VERIFY
        .crt_bundle_attach = is_https ? esp_crt_bundle_attach : NULL,
#else
        .crt_bundle_attach = NULL,
        .skip_cert_common_name_check = true,
#endif
    };

    ESP_LOGI(TAG, "GET %s (timeout %d s)", CONFIG_TEST_HTTP_URL, CONFIG_TEST_HTTP_TIMEOUT_SEC);
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        free(body);
        return ESP_FAIL;
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "request failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        free(body);
        return err;
    }

    int status = esp_http_client_get_status_code(client);
    int64_t content_len = esp_http_client_get_content_length(client);
    ESP_LOGI(TAG, "HTTP status=%d content_length=%lld received=%d bytes",
             status, (long long)content_len, body->total);
    if (body->len > 0) {
        ESP_LOGI(TAG, "body: %s", body->buf);
    }
    esp_http_client_cleanup(client);
    free(body);
    return (status >= 200 && status < 400) ? ESP_OK : ESP_FAIL;
}

static void http_task(void *arg)
{
    (void)arg;

    if (strlen(CONFIG_TEST_HTTP_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "FAIL: no Wi-Fi SSID configured (menuconfig -> Board Function Tests -> HTTP client test)");
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "connecting to SSID \"%s\" ...", CONFIG_TEST_HTTP_WIFI_SSID);
    xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT);
    s_retry = 0;
    esp_wifi_connect();
    EventBits_t bits = xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                           pdFALSE, pdFALSE,
                                           pdMS_TO_TICKS(CONFIG_TEST_HTTP_WIFI_TIMEOUT_SEC * 1000));
    if (!(bits & WIFI_CONNECTED_BIT)) {
        ESP_LOGE(TAG, "FAIL: Wi-Fi connect to \"%s\" failed within %d s",
                 CONFIG_TEST_HTTP_WIFI_SSID, CONFIG_TEST_HTTP_WIFI_TIMEOUT_SEC);
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "Wi-Fi connected");

    for (;;) {
        if (http_get_once() == ESP_OK) {
            ESP_LOGI(TAG, "PASS: %s reachable", CONFIG_TEST_HTTP_URL);
        } else {
            ESP_LOGE(TAG, "FAIL: %s unreachable", CONFIG_TEST_HTTP_URL);
        }
        if (CONFIG_TEST_HTTP_INTERVAL_SEC == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_TEST_HTTP_INTERVAL_SEC * 1000));
    }
    vTaskDelete(NULL);
}

esp_err_t test_http_start(void)
{
    ESP_LOGI(TAG, "=== HTTP client test: %s ===", CONFIG_TEST_HTTP_URL);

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
    esp_netif_create_default_wifi_sta();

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
    strlcpy((char *)wifi_cfg.sta.ssid, CONFIG_TEST_HTTP_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, CONFIG_TEST_HTTP_WIFI_PASSWORD,
            sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = strlen(CONFIG_TEST_HTTP_WIFI_PASSWORD) ? WIFI_AUTH_WPA2_PSK
                                                                              : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: esp_wifi_start: %s", esp_err_to_name(err));
        return err;
    }

    if (xTaskCreate(http_task, "test_http", 6144, NULL, 4, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PASS: Wi-Fi started, HTTP test task running");
    return ESP_OK;
}

#endif /* CONFIG_TEST_HTTP */
