/*
 * Wi-Fi impact test for the GPIO4 TouchKey debug firmware.
 *
 * Lets you turn Wi-Fi on/off at runtime (without rebooting or recalibrating
 * the touch reference) and generate RF load, so the effect of Wi-Fi on the
 * touch amplitude / false triggers can be observed with the existing
 * "stream" / "wave" commands or measured with "wifi ab".
 *
 * Console command: wifi <on|off|status|scan|load|ab>
 *   wifi on                    start Wi-Fi STA (connect if SSID configured)
 *   wifi off                   stop Wi-Fi (RF off)
 *   wifi status                show state / IP / RSSI / load / counters
 *   wifi scan                  one blocking scan, print AP count + best RSSI
 *   wifi load off|scan|udp [period_ms]
 *                              generate RF load: periodic active scans or
 *                              periodic UDP broadcast packets
 *   wifi ab [off_ms] [on_ms] [cycles]
 *                              measure touch amplitude noise with Wi-Fi off
 *                              vs on (uses the currently selected load),
 *                              prints STATS phase=off/on lines
 */

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_console.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "nvs_flash.h"

#include "touch_debug.h"
#include "touch_wifi.h"

#define WIFI_LOAD_NONE 0
#define WIFI_LOAD_SCAN 1
#define WIFI_LOAD_UDP 2

#define WIFI_MAX_AP 16

static bool s_inited = false;      /* nvs/netif/event/wifi_init done */
static bool s_started = false;     /* esp_wifi_start() active */
static volatile bool s_connected = false;
static volatile int s_rssi = 0;
static volatile int s_reconnect_left = 0;
static volatile bool s_scanning = false;
static char s_ip[16] = "0.0.0.0";

static volatile int s_load_mode = WIFI_LOAD_NONE;
static volatile uint32_t s_load_period_ms = 20;
static volatile bool s_load_run = false;
static TaskHandle_t s_load_task = NULL;

static volatile uint32_t s_scan_count = 0;
static volatile uint32_t s_scan_aps = 0;
static volatile uint32_t s_tx_packets = 0;

static const char *load_name(int mode)
{
    switch (mode) {
    case WIFI_LOAD_SCAN: return "scan";
    case WIFI_LOAD_UDP:  return "udp";
    default:             return "off";
    }
}

static bool has_ssid(void)
{
    return strlen(CONFIG_TOUCH_WIFI_SSID) > 0;
}

/* ---------------- Wi-Fi events ---------------- */

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (has_ssid() && s_started && s_load_mode != WIFI_LOAD_SCAN) {
            s_reconnect_left = 3;
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        s_connected = false;
        if (s_started && has_ssid() && s_reconnect_left > 0 &&
            s_load_mode != WIFI_LOAD_SCAN && !s_scanning) {
            s_reconnect_left--;
            esp_wifi_connect();
        }
        printf("EVT wifi disconnected reason=%d\n", d ? d->reason : -1);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&e->ip_info.ip));
        s_connected = true;
        s_reconnect_left = 3;
        printf("EVT wifi got_ip ip=%s\n", s_ip);
    }
}

/* ---------------- RF load task ---------------- */

static void wifi_load_task(void *arg)
{
    (void)arg;
    int mode = s_load_mode;
    if (mode == WIFI_LOAD_UDP) {
        int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        int bcast = 1;
        setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));
        struct sockaddr_in dst = {
            .sin_family = AF_INET,
            .sin_port = htons(CONFIG_TOUCH_WIFI_UDP_PORT),
            .sin_addr.s_addr = htonl(INADDR_BROADCAST),
        };
        static uint8_t payload[1024];
        memset(payload, 0x5A, sizeof(payload));
        while (s_load_run) {
            if (sock >= 0 && s_started) {
                (void)sendto(sock, payload, sizeof(payload), 0,
                             (struct sockaddr *)&dst, sizeof(dst));
                s_tx_packets++;
            }
            vTaskDelay(pdMS_TO_TICKS(s_load_period_ms));
        }
        if (sock >= 0) {
            close(sock);
        }
    } else if (mode == WIFI_LOAD_SCAN) {
        while (s_load_run) {
            if (s_started) {
                wifi_scan_config_t sc = {
                    .ssid = NULL,
                    .bssid = NULL,
                    .channel = 0,
                    .show_hidden = false,
                    .scan_type = WIFI_SCAN_TYPE_ACTIVE,
                };
                if (esp_wifi_scan_start(&sc, true) == ESP_OK) {
                    uint16_t n = 0;
                    esp_wifi_scan_get_ap_num(&n);
                    s_scan_aps = n;
                    s_scan_count++;
                    /* Release the driver's scan result list: without this every
                     * scan leaks its AP records (only get_ap_records() or
                     * clear_ap_list() frees it). */
                    esp_wifi_clear_ap_list();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(s_load_period_ms));
        }
    }
    s_load_task = NULL;
    vTaskDelete(NULL);
}

static void wifi_load_stop(void)
{
    s_load_run = false;
    /* The task sleeps up to s_load_period_ms (Kconfig range up to 2000 ms)
     * between iterations: wait longer than one period, otherwise the caller
     * can restart the load while the old task is still alive and two load
     * tasks end up running at once. */
    const uint32_t wait_ms = s_load_period_ms + 500;
    for (uint32_t waited = 0; waited < wait_ms && s_load_task != NULL; waited += 10) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_load_task != NULL) {
        printf("WARN wifi load task did not stop in time\n");
    }
    s_load_mode = WIFI_LOAD_NONE;
}

static esp_err_t wifi_load_start(int mode, uint32_t period_ms)
{
    wifi_load_stop();
    if (mode == WIFI_LOAD_NONE) {
        printf("OK wifi load=off\n");
        return ESP_OK;
    }
    if (!s_started) {
        printf("ERR wifi is off, run 'wifi on' first\n");
        return ESP_ERR_INVALID_STATE;
    }
    if (period_ms < 5) {
        period_ms = 5;
    }
    s_load_mode = mode;
    s_load_period_ms = period_ms;
    s_load_run = true;
    if (xTaskCreate(wifi_load_task, "wifi_load", 3072, NULL, 5, &s_load_task) != pdPASS) {
        s_load_run = false;
        s_load_mode = WIFI_LOAD_NONE;
        printf("ERR wifi load task create failed\n");
        return ESP_ERR_NO_MEM;
    }
    printf("OK wifi load=%s period_ms=%" PRIu32 "\n", load_name(mode), period_ms);
    return ESP_OK;
}

/* ---------------- Wi-Fi on/off ---------------- */

static esp_err_t wifi_ensure_init(void)
{
    if (s_inited) {
        return ESP_OK;
    }
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return err;
    }
    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    if (esp_netif_create_default_wifi_sta() == NULL) {
        return ESP_FAIL;
    }
    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        return err;
    }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL);

    wifi_config_t wifi_cfg = {0};
    strlcpy((char *)wifi_cfg.sta.ssid, CONFIG_TOUCH_WIFI_SSID, sizeof(wifi_cfg.sta.ssid));
    strlcpy((char *)wifi_cfg.sta.password, CONFIG_TOUCH_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password));
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    wifi_cfg.sta.pmf_cfg.capable = true;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK) {
        err = esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg);
    }
    if (err != ESP_OK) {
        return err;
    }
    s_inited = true;
    return ESP_OK;
}

static esp_err_t wifi_do_on(void)
{
    if (s_started) {
        printf("OK wifi already on\n");
        return ESP_OK;
    }
    esp_err_t err = wifi_ensure_init();
    if (err != ESP_OK) {
        printf("ERR wifi init failed: %s\n", esp_err_to_name(err));
        return err;
    }
    s_reconnect_left = 3;
    err = esp_wifi_start();
    if (err != ESP_OK) {
        printf("ERR wifi start failed: %s\n", esp_err_to_name(err));
        return err;
    }
    s_started = true;
    printf("EVT wifi on\n");
    printf("OK wifi on ssid=%s connected=%d\n", has_ssid() ? CONFIG_TOUCH_WIFI_SSID : "(scan/idle)", 0);
    return ESP_OK;
}

static esp_err_t wifi_do_off(void)
{
    wifi_load_stop();
    if (s_started) {
        esp_wifi_stop();
        s_started = false;
    }
    s_connected = false;
    snprintf(s_ip, sizeof(s_ip), "0.0.0.0");
    printf("EVT wifi off\n");
    printf("OK wifi off\n");
    return ESP_OK;
}

static int wifi_scan_once(void)
{
    if (!s_started) {
        printf("ERR wifi is off, run 'wifi on' first\n");
        return -1;
    }
    wifi_scan_config_t sc = {
        .ssid = NULL,
        .bssid = NULL,
        .channel = 0,
        .show_hidden = false,
        .scan_type = WIFI_SCAN_TYPE_ACTIVE,
    };
    s_scanning = true;
    esp_err_t err = esp_wifi_scan_start(&sc, true);
    s_scanning = false;
    if (err != ESP_OK) {
        printf("ERR wifi scan failed: %s\n", esp_err_to_name(err));
        return -1;
    }
    uint16_t count = 0;
    esp_wifi_scan_get_ap_num(&count);
    wifi_ap_record_t *recs = calloc(WIFI_MAX_AP, sizeof(wifi_ap_record_t));
    if (!recs) {
        esp_wifi_clear_ap_list();
        return -1;
    }
    uint16_t n = WIFI_MAX_AP;
    esp_wifi_scan_get_ap_records(&n, recs);
    int8_t best = -127;
    for (int i = 0; i < n; i++) {
        if (recs[i].rssi > best) {
            best = recs[i].rssi;
        }
    }
    printf("OK wifi scan count=%u best_rssi=%d\n", count, (int)best);
    free(recs);
    /* If STA was connected before the scan, try to reconnect. */
    if (has_ssid() && !s_connected && s_reconnect_left > 0) {
        esp_wifi_connect();
    }
    return count;
}

/* ---------------- A/B noise measurement ---------------- */

static void measure_phase(const char *name, uint32_t ms)
{
    uint32_t samples = 0, sum = 0, max_amp = 0, min_amp = 0xFFFFFFFFu;
    uint32_t p0 = 0, p1 = 0, dummy = 0;
    touch_debug_read(NULL, NULL, NULL, &p0, NULL, NULL);
    uint32_t start = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
    while ((uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS) - start < ms) {
        uint32_t amp = 0;
        touch_debug_read(&amp, NULL, NULL, NULL, NULL, NULL);
        sum += amp;
        if (amp > max_amp) max_amp = amp;
        if (amp < min_amp) min_amp = amp;
        samples++;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    touch_debug_read(NULL, NULL, NULL, &p1, NULL, NULL);
    if (samples == 0) {
        min_amp = 0;
    }
    uint32_t avg = samples ? sum / samples : 0;
    (void)dummy;
    printf("STATS phase=%s ms=%" PRIu32 " samples=%" PRIu32 " amp_avg=%" PRIu32
           " amp_max=%" PRIu32 " amp_min=%" PRIu32 " presses=%" PRIu32 "\n",
           name, ms, samples, avg, max_amp, min_amp, p1 - p0);
    fflush(stdout);
}

static bool parse_u32_arg(const char *s, uint32_t *out)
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

/* ---------------- Console command ---------------- */

static void print_status(void)
{
    if (s_started && s_connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            s_rssi = ap.rssi;
        }
    }
    printf("OK wifi started=%d connected=%d ip=%s rssi=%d load=%s period_ms=%" PRIu32
           " scans=%" PRIu32 " scan_aps=%" PRIu32 " tx=%" PRIu32 "\n",
           s_started ? 1 : 0, s_connected ? 1 : 0, s_ip, s_rssi,
           load_name(s_load_mode), s_load_period_ms,
           s_scan_count, s_scan_aps, s_tx_packets);
}

static int cmd_wifi(int argc, char **argv)
{
    if (argc < 2) {
        print_status();
        return 0;
    }
    const char *sub = argv[1];
    if (strcmp(sub, "on") == 0) {
        return wifi_do_on() == ESP_OK ? 0 : 1;
    }
    if (strcmp(sub, "off") == 0) {
        wifi_do_off();
        return 0;
    }
    if (strcmp(sub, "status") == 0) {
        print_status();
        return 0;
    }
    if (strcmp(sub, "scan") == 0) {
        return wifi_scan_once() >= 0 ? 0 : 1;
    }
    if (strcmp(sub, "load") == 0) {
        if (argc < 3) {
            printf("OK wifi load=%s period_ms=%" PRIu32 " (usage: wifi load off|scan|udp [period_ms])\n",
                   load_name(s_load_mode), s_load_period_ms);
            return 0;
        }
        uint32_t period = 0;
        if (strcmp(argv[2], "off") == 0) {
            wifi_load_stop();
            printf("OK wifi load=off\n");
            return 0;
        }
        if (strcmp(argv[2], "scan") == 0) {
            period = argc >= 4 && parse_u32_arg(argv[3], &period) ? period : CONFIG_TOUCH_WIFI_SCAN_PERIOD_MS;
            return wifi_load_start(WIFI_LOAD_SCAN, period) == ESP_OK ? 0 : 1;
        }
        if (strcmp(argv[2], "udp") == 0) {
            period = argc >= 4 && parse_u32_arg(argv[3], &period) ? period : CONFIG_TOUCH_WIFI_UDP_PERIOD_MS;
            return wifi_load_start(WIFI_LOAD_UDP, period) == ESP_OK ? 0 : 1;
        }
        printf("ERR unknown load mode '%s' (expected off|scan|udp)\n", argv[2]);
        return 1;
    }
    if (strcmp(sub, "ab") == 0) {
        uint32_t off_ms = 5000, on_ms = 5000, cycles = 2;
        if (argc >= 3 && parse_u32_arg(argv[2], &off_ms) && off_ms < 200) off_ms = 200;
        if (argc >= 4 && parse_u32_arg(argv[3], &on_ms) && on_ms < 200) on_ms = 200;
        if (argc >= 5 && parse_u32_arg(argv[4], &cycles) && (cycles < 1 || cycles > 20)) cycles = 2;
        const int prev_load = s_load_mode;
        const uint32_t prev_period = s_load_period_ms;
        printf("OK wifi ab start off_ms=%" PRIu32 " on_ms=%" PRIu32 " cycles=%" PRIu32 " load=%s\n",
               off_ms, on_ms, cycles, load_name(prev_load));
        fflush(stdout);
        for (uint32_t c = 0; c < cycles; c++) {
            wifi_do_off();
            vTaskDelay(pdMS_TO_TICKS(100));
            measure_phase("off", off_ms);

            wifi_do_on();
            if (prev_load != WIFI_LOAD_NONE) {
                wifi_load_start(prev_load, prev_period);
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            measure_phase("on", on_ms);
        }
        printf("OK wifi ab done\n");
        return 0;
    }
    printf("ERR unknown subcommand '%s' (usage: wifi on|off|status|scan|load|ab)\n", sub);
    return 1;
}

/* ---------------- Public ---------------- */

void touch_wifi_init(void)
{
    /* Nothing to allocate up front; Wi-Fi is initialized lazily on "wifi on". */
    printf("OK wifi module ready (SSID=%s, auto_on=%d, default_load=%s)\n",
           has_ssid() ? CONFIG_TOUCH_WIFI_SSID : "(none)",
#if CONFIG_TOUCH_WIFI_AUTO_ON
           1,
#else
           0,
#endif
#if CONFIG_TOUCH_WIFI_DEFAULT_LOAD_SCAN
           "scan"
#elif CONFIG_TOUCH_WIFI_DEFAULT_LOAD_UDP
           "udp"
#else
           "off"
#endif
    );
}

void touch_wifi_register_commands(void)
{
    const esp_console_cmd_t cmd = {
        .command = "wifi",
        .help = "Wi-Fi impact test: wifi on|off|status|scan|load off|scan|udp [ms]|ab [off_ms] [on_ms] [cycles]",
        .hint = "[on|off|status|scan|load|ab]",
        .func = cmd_wifi,
    };
    esp_console_cmd_register(&cmd);
}

void touch_wifi_autostart(void)
{
#if CONFIG_TOUCH_WIFI_AUTO_ON
    if (wifi_do_on() == ESP_OK) {
        if (CONFIG_TOUCH_WIFI_DEFAULT_LOAD_SCAN) {
            wifi_load_start(WIFI_LOAD_SCAN, CONFIG_TOUCH_WIFI_SCAN_PERIOD_MS);
        } else if (CONFIG_TOUCH_WIFI_DEFAULT_LOAD_UDP) {
            wifi_load_start(WIFI_LOAD_UDP, CONFIG_TOUCH_WIFI_UDP_PERIOD_MS);
        }
    }
#endif
}
