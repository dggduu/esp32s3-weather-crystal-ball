// I2S test: MAX98357AETE+T class-D amp + speaker.
//
// Board wiring (from EasyEDA schematic):
//   BCLK=GPIO41 (R17), LRCLK=GPIO42 (R18), DIN=GPIO40 (R19),
//   SD_MODE=GPIO39 (R28 22R), PA_3V3 enable = GPIO1 (Q3 P-MOS, active low).
//   Amp outputs -> CN2 (2-pin speaker header).
//
// Two modes (Kconfig TEST_I2S_MODE):
//   COMM (default): communication-only check - init I2S TX, push a fixed
//                   number of DMA buffers, verify every write succeeds with
//                   the expected byte count. No continuous tone.
//   TONE          : stream a continuous sine wave for audible verification.

#include "sdkconfig.h"

#if CONFIG_TEST_I2S

#include "test_board.h"

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "TEST_I2S";

#define I2S_CHUNK_FRAMES 256
#define I2S_CHANNELS 2
#define I2S_SAMPLE_BYTES 2

static i2s_chan_handle_t s_tx;

static esp_err_t i2s_board_init(void)
{
    /* PA_3V3 via P-MOS Q3: gate low = rail on. */
#if CONFIG_TEST_I2S_PA_EN_GPIO >= 0
    gpio_config_t pa_cfg = {
        .pin_bit_mask = 1ULL << CONFIG_TEST_I2S_PA_EN_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&pa_cfg));
    gpio_set_level((gpio_num_t)CONFIG_TEST_I2S_PA_EN_GPIO, 0);
#endif

    /* SD_MODE high = left/2 + right/2 enabled. */
#if CONFIG_TEST_I2S_SD_MODE_GPIO >= 0
    gpio_config_t sd_cfg = {
        .pin_bit_mask = 1ULL << CONFIG_TEST_I2S_SD_MODE_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&sd_cfg));
    gpio_set_level((gpio_num_t)CONFIG_TEST_I2S_SD_MODE_GPIO, 1);
#endif
    vTaskDelay(pdMS_TO_TICKS(20));

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = I2S_CHUNK_FRAMES;
    esp_err_t err = i2s_new_channel(&chan_cfg, &s_tx, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: i2s_new_channel: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(CONFIG_TEST_I2S_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)CONFIG_TEST_I2S_BCLK_GPIO,
            .ws = (gpio_num_t)CONFIG_TEST_I2S_LRCLK_GPIO,
            .dout = (gpio_num_t)CONFIG_TEST_I2S_DOUT_GPIO,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    err = i2s_channel_init_std_mode(s_tx, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: i2s_channel_init_std_mode: %s", esp_err_to_name(err));
        return err;
    }
    err = i2s_channel_enable(s_tx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: i2s_channel_enable: %s", esp_err_to_name(err));
        return err;
    }
    return ESP_OK;
}

#if CONFIG_TEST_I2S_MODE_COMM
static esp_err_t i2s_comm_test(void)
{
    const size_t chunk_bytes = I2S_CHUNK_FRAMES * I2S_CHANNELS * I2S_SAMPLE_BYTES;
    int16_t *buf = calloc(1, chunk_bytes);
    if (!buf) {
        ESP_LOGE(TAG, "FAIL: no memory for DMA buffer");
        return ESP_ERR_NO_MEM;
    }

    /* Simple ramp pattern so the bus carries non-constant data. */
    for (int i = 0; i < I2S_CHUNK_FRAMES * I2S_CHANNELS; i++) {
        buf[i] = (int16_t)(i * 16);
    }

    const int chunks = CONFIG_TEST_I2S_COMM_CHUNKS;
    const int64_t t0 = esp_timer_get_time();
    int fail = 0;
    size_t total = 0;
    for (int c = 0; c < chunks; c++) {
        size_t written = 0;
        esp_err_t err = i2s_channel_write(s_tx, buf, chunk_bytes, &written, 1000);
        if (err != ESP_OK || written != chunk_bytes) {
            ESP_LOGE(TAG, "chunk %d/%d failed: %s, written %u/%u",
                     c + 1, chunks, esp_err_to_name(err),
                     (unsigned)written, (unsigned)chunk_bytes);
            fail++;
            break;
        }
        total += written;
    }
    const int64_t dt_us = esp_timer_get_time() - t0;
    free(buf);

    if (fail) {
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "COMM: %d chunks x %u bytes = %u bytes written in %lld us "
             "(expected >= %lld us at %d Hz)",
             chunks, (unsigned)chunk_bytes, (unsigned)total, (long long)dt_us,
             (long long)chunks * I2S_CHUNK_FRAMES * 1000000LL /
                 CONFIG_TEST_I2S_SAMPLE_RATE,
             CONFIG_TEST_I2S_SAMPLE_RATE);
    ESP_LOGI(TAG, "PASS: I2S TX communication OK (BCLK/WS/DIN running, no tone)");
    return ESP_OK;
}
#endif /* CONFIG_TEST_I2S_MODE_COMM */

#if CONFIG_TEST_I2S_MODE_TONE
static void i2s_tone_task(void *arg)
{
    (void)arg;
    const int sr = CONFIG_TEST_I2S_SAMPLE_RATE;
    const int tone_hz = CONFIG_TEST_I2S_TONE_HZ;
    const float amp = 32767.0f * (CONFIG_TEST_I2S_AMPLITUDE_PCT / 100.0f);
    const int frames_per_cycle = sr / tone_hz;
    const size_t chunk_bytes = I2S_CHUNK_FRAMES * I2S_CHANNELS * I2S_SAMPLE_BYTES;

    int16_t *buf = malloc(chunk_bytes);
    if (!buf) {
        ESP_LOGE(TAG, "no memory for sample buffer");
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "playing %d Hz sine @ %d Hz, 16-bit stereo, amp %d%%",
             tone_hz, sr, CONFIG_TEST_I2S_AMPLITUDE_PCT);
    uint64_t total_bytes = 0;
    uint32_t phase = 0;
    for (;;) {
        for (int i = 0; i < I2S_CHUNK_FRAMES; i++) {
            float s = sinf(2.0f * (float)M_PI * (float)phase / (float)frames_per_cycle);
            int16_t v = (int16_t)(s * amp);
            buf[i * 2] = v;     /* left  */
            buf[i * 2 + 1] = v; /* right */
            phase = (phase + 1) % frames_per_cycle;
        }
        size_t written = 0;
        esp_err_t err = i2s_channel_write(s_tx, buf, chunk_bytes, &written, 1000);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "i2s write failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        total_bytes += written;
        if (total_bytes == (uint64_t)written) {
            ESP_LOGI(TAG, "PASS: I2S TX streaming (%u bytes/chunk)", (unsigned)written);
        }
    }
}
#endif /* CONFIG_TEST_I2S_MODE_TONE */

esp_err_t test_i2s_start(void)
{
    ESP_LOGI(TAG, "=== I2S test (%s): MAX98357A BCLK=%d LRCLK=%d DIN=%d SD_MODE=%d PA_EN=%d ===",
#if CONFIG_TEST_I2S_MODE_COMM
             "communication only",
#else
             "tone output",
#endif
             CONFIG_TEST_I2S_BCLK_GPIO, CONFIG_TEST_I2S_LRCLK_GPIO,
             CONFIG_TEST_I2S_DOUT_GPIO, CONFIG_TEST_I2S_SD_MODE_GPIO,
             CONFIG_TEST_I2S_PA_EN_GPIO);

    esp_err_t err = i2s_board_init();
    if (err != ESP_OK) {
        return err;
    }

#if CONFIG_TEST_I2S_MODE_COMM
    return i2s_comm_test();
#else
    if (xTaskCreate(i2s_tone_task, "test_i2s", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "PASS: I2S initialized, tone task started");
    return ESP_OK;
#endif
}

#endif /* CONFIG_TEST_I2S */
