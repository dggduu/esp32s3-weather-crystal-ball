// LCD bring-up test: BOE1.8 360x360 ST77916 over QSPI (ESP32-S3).
//
// Board wiring (from EasyEDA schematic "基于 ESP32S3 的电子水晶球"):
//   SCLK=GPIO15, D0=GPIO10, D1=GPIO11, D2=GPIO12, D3=GPIO13, CS=GPIO14,
//   RST=GPIO9, BLK=GPIO7 (Q1 NPN, active high),
//   LCD_IOVCC enable = GPIO8 (Q2 P-MOS, active low).
// 2V8 panel analog rail comes from U7 (always on when 3V3 present).

#include "sdkconfig.h"

#if CONFIG_TEST_LCD

#include "test_board.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <string.h>

static const char *TAG = "TEST_LCD";

#define LCD_H_RES 360
#define LCD_V_RES 360
#define LCD_STRIP_ROWS 10

#include "boe18_st77916_init.inc"

static SemaphoreHandle_t s_color_done = NULL;

static bool IRAM_ATTR color_trans_done_cb(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx)
{
    (void)io;
    (void)edata;
    (void)user_ctx;
    BaseType_t woken = pdFALSE;
    if (s_color_done) {
        xSemaphoreGiveFromISR(s_color_done, &woken);
    }
    return woken == pdTRUE;
}

static void gpio_output(int pin, int level)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&cfg));
    gpio_set_level((gpio_num_t)pin, level);
}

esp_err_t test_lcd_start(void)
{
    ESP_LOGI(TAG, "=== LCD test: ST77916 %dx%d QSPI ===", LCD_H_RES, LCD_V_RES);
    ESP_LOGI(TAG, "pins: SCLK=%d D0=%d D1=%d D2=%d D3=%d CS=%d RST=%d BL=%d PWR_EN=%d",
             CONFIG_TEST_LCD_SCLK_GPIO, CONFIG_TEST_LCD_D0_GPIO,
             CONFIG_TEST_LCD_D1_GPIO, CONFIG_TEST_LCD_D2_GPIO,
             CONFIG_TEST_LCD_D3_GPIO, CONFIG_TEST_LCD_CS_GPIO,
             CONFIG_TEST_LCD_RST_GPIO, CONFIG_TEST_LCD_BL_GPIO,
             CONFIG_TEST_LCD_PWR_EN_GPIO);

    const int pwr_on = CONFIG_TEST_LCD_PWR_EN_ACTIVE_LOW ? 0 : 1;

    if (!s_color_done) {
        s_color_done = xSemaphoreCreateBinary();
        if (!s_color_done) {
            ESP_LOGE(TAG, "FAIL: no memory for semaphore");
            return ESP_ERR_NO_MEM;
        }
    }

    /* Power-up sequence: backlight off, hold reset, enable IOVCC, release. */
    gpio_output(CONFIG_TEST_LCD_BL_GPIO, 0);
    gpio_output(CONFIG_TEST_LCD_RST_GPIO, 0);
    gpio_output(CONFIG_TEST_LCD_PWR_EN_GPIO, pwr_on);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level((gpio_num_t)CONFIG_TEST_LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(120));

    spi_bus_config_t buscfg = {
        .mosi_io_num = CONFIG_TEST_LCD_D0_GPIO,
        .miso_io_num = CONFIG_TEST_LCD_D1_GPIO,
        .sclk_io_num = CONFIG_TEST_LCD_SCLK_GPIO,
        .quadwp_io_num = CONFIG_TEST_LCD_D2_GPIO,
        .quadhd_io_num = CONFIG_TEST_LCD_D3_GPIO,
        .max_transfer_sz = LCD_H_RES * LCD_STRIP_ROWS * sizeof(uint16_t),
    };
    esp_err_t err = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: spi_bus_initialize: %s", esp_err_to_name(err));
        return err;
    }

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = CONFIG_TEST_LCD_CS_GPIO,
        .dc_gpio_num = GPIO_NUM_NC,
        .spi_mode = 0,
        .pclk_hz = CONFIG_TEST_LCD_PCLK_MHZ * 1000 * 1000,
        .trans_queue_depth = 4,
        .on_color_trans_done = color_trans_done_cb,
        .user_ctx = NULL,
        .lcd_cmd_bits = 32,
        .lcd_param_bits = 8,
        .flags = {
            .quad_mode = 1,
        },
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST,
                                   &io_cfg, &io_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: esp_lcd_new_panel_io_spi: %s", esp_err_to_name(err));
        return err;
    }

    st77916_vendor_config_t vendor = {
        .init_cmds = boe18_st77916_init_cmds,
        .init_cmds_size = sizeof(boe18_st77916_init_cmds) /
                          sizeof(st77916_lcd_init_cmd_t),
        .flags = {
            .use_qspi_interface = 1,
        },
    };
    esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = CONFIG_TEST_LCD_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
        .flags = {
            .reset_active_high = 0,
        },
        .vendor_config = &vendor,
    };
    esp_lcd_panel_handle_t panel = NULL;
    err = esp_lcd_new_panel_st77916(io_handle, &panel_cfg, &panel);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: esp_lcd_new_panel_st77916: %s", esp_err_to_name(err));
        return err;
    }

#ifdef CONFIG_TEST_LCD_SWAP_XY
    const bool swap_xy = true;
#else
    const bool swap_xy = false;
#endif
#ifdef CONFIG_TEST_LCD_MIRROR_X
    const bool mirror_x = true;
#else
    const bool mirror_x = false;
#endif
#ifdef CONFIG_TEST_LCD_MIRROR_Y
    const bool mirror_y = true;
#else
    const bool mirror_y = false;
#endif
    err = esp_lcd_panel_reset(panel);
    if (err == ESP_OK) err = esp_lcd_panel_init(panel);
    if (err == ESP_OK) err = esp_lcd_panel_swap_xy(panel, swap_xy);
    if (err == ESP_OK) err = esp_lcd_panel_mirror(panel, mirror_x, mirror_y);
    if (err == ESP_OK) err = esp_lcd_panel_disp_on_off(panel, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: panel init sequence: %s", esp_err_to_name(err));
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(20));

    /* Strip buffer in internal DMA RAM (PSRAM DMA underflows at 40 MHz QSPI). */
    const size_t strip_bytes = LCD_H_RES * LCD_STRIP_ROWS * sizeof(uint16_t);
    uint16_t *strip = heap_caps_aligned_alloc(64, strip_bytes,
                                              MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!strip) {
        ESP_LOGE(TAG, "FAIL: no internal DMA memory for strip buffer");
        return ESP_ERR_NO_MEM;
    }

    /* 8 vertical color bars: white, yellow, cyan, green, magenta, red, blue, black.
     * ST77916 QSPI expects big-endian RGB565, so swap bytes when filling. */
    static const uint16_t bars[8] = {
        0xFFFF, 0xFFE0, 0x07FF, 0x07E0, 0xF81F, 0xF800, 0x001F, 0x0000,
    };
    const int bar_w = LCD_H_RES / 8;
    int fail_count = 0;
    for (int y = 0; y < LCD_V_RES; y += LCD_STRIP_ROWS) {
        const int rows = (LCD_V_RES - y < LCD_STRIP_ROWS) ? (LCD_V_RES - y) : LCD_STRIP_ROWS;
        for (int r = 0; r < rows; r++) {
            uint16_t *line = strip + r * LCD_H_RES;
            for (int x = 0; x < LCD_H_RES; x++) {
                int idx = x / bar_w;
                if (idx > 7) idx = 7;
                uint16_t c = bars[idx];
                line[x] = (uint16_t)((c >> 8) | (c << 8));
            }
        }
        xSemaphoreTake(s_color_done, 0);
        err = esp_lcd_panel_draw_bitmap(panel, 0, y, LCD_H_RES, y + rows, strip);
        if (err == ESP_OK &&
            xSemaphoreTake(s_color_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
            err = ESP_ERR_TIMEOUT;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "strip y=%d failed: %s", y, esp_err_to_name(err));
            fail_count++;
        }
    }
    heap_caps_free(strip);

    if (fail_count) {
        ESP_LOGE(TAG, "FAIL: %d/%d strips failed", fail_count, LCD_V_RES / LCD_STRIP_ROWS);
        return ESP_FAIL;
    }

    /* Turn on backlight after the first valid frame. */
    gpio_set_level((gpio_num_t)CONFIG_TEST_LCD_BL_GPIO, 1);
    ESP_LOGI(TAG, "PASS: ST77916 init + %dx%d color-bar frame pushed, backlight on",
             LCD_H_RES, LCD_V_RES);
    return ESP_OK;
}

#endif /* CONFIG_TEST_LCD */
