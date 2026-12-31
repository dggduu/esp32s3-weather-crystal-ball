// ST77916 QSPI screen BSP for the production "电子水晶球" board.
//
// Direct GPIO wiring (see board_config.h):
//   SCK=15, D0=10, D1=11, D2=12, D3=13, CS=14, RST=9, BLC=7 (high on),
//   PWR_EN=8 (LCD_IOVCC, active low via P-MOS Q2)
//
// No PCA9539 / I2C is used in this bring-up version.

#include "board_screen.h"

#include "board_config.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_st77916.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "BOARD_SCREEN";

static esp_lcd_panel_io_handle_t s_io_handle = NULL;
static esp_lcd_panel_handle_t s_panel = NULL;
static SemaphoreHandle_t s_color_done = NULL;
static bool s_inited = false;

// Backlight brightness is driven by LEDC PWM on BOARD_LCD_BLK (10-bit,
// 5 kHz). board_screen_backlight_set_percent() sets the duty immediately;
// the board frame loop ramps it for the fade-in / dimming animation.
#define BOARD_BL_LEDC_MODE   LEDC_LOW_SPEED_MODE
#define BOARD_BL_LEDC_TIMER  LEDC_TIMER_0
#define BOARD_BL_LEDC_CHAN   LEDC_CHANNEL_0
#define BOARD_BL_LEDC_BITS   LEDC_TIMER_10_BIT
#define BOARD_BL_LEDC_MAX    1023u
#define BOARD_BL_LEDC_HZ     5000

static bool s_bl_pwm_ready = false;
static int s_bl_percent = 0;

static void bl_pwm_init(void) {
  if (s_bl_pwm_ready) return;
  ledc_timer_config_t timer = {};
  timer.speed_mode = BOARD_BL_LEDC_MODE;
  timer.timer_num = BOARD_BL_LEDC_TIMER;
  timer.duty_resolution = BOARD_BL_LEDC_BITS;
  timer.freq_hz = BOARD_BL_LEDC_HZ;
  timer.clk_cfg = LEDC_AUTO_CLK;
  ESP_ERROR_CHECK(ledc_timer_config(&timer));
  ledc_channel_config_t chan = {};
  chan.gpio_num = BOARD_LCD_BLK;
  chan.speed_mode = BOARD_BL_LEDC_MODE;
  chan.channel = BOARD_BL_LEDC_CHAN;
  chan.timer_sel = BOARD_BL_LEDC_TIMER;
  chan.duty = 0;
  chan.hpoint = 0;
  ESP_ERROR_CHECK(ledc_channel_config(&chan));
  s_bl_pwm_ready = true;
}

static void bl_pwm_write(int percent) {
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  if (!s_bl_pwm_ready) bl_pwm_init();
  uint32_t duty = (uint32_t)(((uint32_t)percent * BOARD_BL_LEDC_MAX + 50u) / 100u);
  if (!BOARD_LCD_BLK_ON_LEVEL) duty = BOARD_BL_LEDC_MAX - duty;
  ledc_set_duty(BOARD_BL_LEDC_MODE, BOARD_BL_LEDC_CHAN, duty);
  ledc_update_duty(BOARD_BL_LEDC_MODE, BOARD_BL_LEDC_CHAN);
  s_bl_percent = percent;
}

// BOE 1.8" vendor initialization sequence (from the panel supplier's
// BOE1.8-ST77916-初始化.txt, QSPI command format 0x02,cmd,0x00).
#include "boe18_st77916_init.inc"

static void configure_output(gpio_num_t pin, int level) {
  gpio_config_t cfg = {
      .pin_bit_mask = 1ULL << pin,
      .mode = GPIO_MODE_OUTPUT,
      .pull_up_en = GPIO_PULLUP_DISABLE,
      .pull_down_en = GPIO_PULLDOWN_DISABLE,
      .intr_type = GPIO_INTR_DISABLE,
  };
  ESP_ERROR_CHECK(gpio_config(&cfg));
  gpio_set_level(pin, level);
}

static bool IRAM_ATTR color_trans_done_cb(esp_lcd_panel_io_handle_t io,
                                          esp_lcd_panel_io_event_data_t *edata,
                                          void *user_ctx) {
  (void)io;
  (void)edata;
  (void)user_ctx;
  BaseType_t woken = pdFALSE;
  if (s_color_done) {
    xSemaphoreGiveFromISR(s_color_done, &woken);
  }
  return woken == pdTRUE;
}

esp_err_t board_screen_power_up(void) {
  ESP_LOGI(TAG, "LCD power up: PWR_EN=%d, RST=%d, BLK=%d, CS=%d",
           BOARD_SCR_PWR_EN, BOARD_LCD_RST, BOARD_LCD_BLK, BOARD_LCD_CS);

  // Keep backlight off (PWM duty 0) and panel in reset while the supply
  // rail settles. Backlight stays off until the first frame is ready.
  bl_pwm_write(0);
  configure_output(BOARD_LCD_RST, 0);
  configure_output(BOARD_SCR_PWR_EN, BOARD_SCR_PWR_EN_ON_LEVEL);
  vTaskDelay(pdMS_TO_TICKS(20));

  // Leave reset released; esp_lcd_panel_reset() toggles RST again.
  gpio_set_level(BOARD_LCD_RST, 1);
  vTaskDelay(pdMS_TO_TICKS(120));

  ESP_LOGI(TAG, "LCD power up done");
  return ESP_OK;
}

esp_err_t board_screen_power_down(void) {
  if (!s_inited) {
    if (s_bl_pwm_ready) {
      bl_pwm_write(0);
    } else {
      configure_output(BOARD_LCD_BLK, !BOARD_LCD_BLK_ON_LEVEL);
    }
    configure_output(BOARD_LCD_RST, 0);
    configure_output(BOARD_SCR_PWR_EN, !BOARD_SCR_PWR_EN_ON_LEVEL);
    return ESP_OK;
  }
  bl_pwm_write(0);
  gpio_set_level(BOARD_LCD_RST, 0);
  gpio_set_level(BOARD_SCR_PWR_EN, !BOARD_SCR_PWR_EN_ON_LEVEL);
  ESP_LOGI(TAG, "LCD power down");
  return ESP_OK;
}

void board_screen_backlight_set_percent(int percent) {
  bl_pwm_write(percent);
}

void board_screen_backlight_set(bool on) {
  bl_pwm_write(on ? 100 : 0);
}

esp_err_t board_screen_init(esp_lcd_panel_handle_t *panel) {
  if (!panel) return ESP_ERR_INVALID_ARG;
  if (s_inited) {
    *panel = s_panel;
    return ESP_OK;
  }

  if (!s_color_done) {
    s_color_done = xSemaphoreCreateBinary();
    if (!s_color_done) return ESP_ERR_NO_MEM;
  }

  ESP_LOGI(TAG, "Init QSPI: host=%d SCK=%d D0=%d D1=%d D2=%d D3=%d CS=%d",
           BOARD_LCD_HOST, BOARD_LCD_SCLK, BOARD_LCD_DATA0, BOARD_LCD_DATA1,
           BOARD_LCD_DATA2, BOARD_LCD_DATA3, BOARD_LCD_CS);

  spi_bus_config_t buscfg = {
      .mosi_io_num = BOARD_LCD_DATA0,
      .miso_io_num = BOARD_LCD_DATA1,
      .sclk_io_num = BOARD_LCD_SCLK,
      .quadwp_io_num = BOARD_LCD_DATA2,
      .quadhd_io_num = BOARD_LCD_DATA3,
      .max_transfer_sz =
          BOARD_LCD_H_RES * BOARD_LCD_STRIP_ROWS * sizeof(uint16_t),
  };
  ESP_ERROR_CHECK(spi_bus_initialize(BOARD_LCD_HOST, &buscfg, SPI_DMA_CH_AUTO));

  esp_lcd_panel_io_spi_config_t io_cfg = {
      .cs_gpio_num = BOARD_LCD_CS,
      .dc_gpio_num = GPIO_NUM_NC,
      .spi_mode = 0,
      .pclk_hz = BOARD_LCD_PCLK_HZ,
      .trans_queue_depth = 4,
      .on_color_trans_done = color_trans_done_cb,
      .user_ctx = NULL,
      .lcd_cmd_bits = 32,
      .lcd_param_bits = 8,
      .flags =
          {
              .quad_mode = 1,
              // Strip buffers are in internal DMA RAM: direct PSRAM DMA
              // underflowed at 40 MHz QSPI ("DMA TX underflow detected").
          },
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(
      (esp_lcd_spi_bus_handle_t)BOARD_LCD_HOST, &io_cfg, &s_io_handle));

  st77916_vendor_config_t vendor = {
      .init_cmds = boe18_st77916_init_cmds,
      .init_cmds_size =
          sizeof(boe18_st77916_init_cmds) / sizeof(st77916_lcd_init_cmd_t),
      .flags =
          {
              .use_qspi_interface = 1,
          },
  };

  esp_lcd_panel_dev_config_t panel_cfg = {
      .reset_gpio_num = BOARD_LCD_RST,
      .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
      .bits_per_pixel = 16,
      .flags =
          {
              .reset_active_high = 0,
          },
      .vendor_config = &vendor,
  };
  ESP_ERROR_CHECK(esp_lcd_new_panel_st77916(s_io_handle, &panel_cfg, &s_panel));

  ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
  // Orientation: 180-degree rotation (mirror both axes) in the ST77916 MADCTL.
  ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, BOARD_LCD_SWAP_XY));
  ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, BOARD_LCD_MIRROR_X,
                                       BOARD_LCD_MIRROR_Y));
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));
  vTaskDelay(pdMS_TO_TICKS(20));

  s_inited = true;
  *panel = s_panel;
  ESP_LOGI(TAG, "ST77916 init done (%dx%d, %d MHz QSPI)", BOARD_LCD_H_RES,
           BOARD_LCD_V_RES, (int)(BOARD_LCD_PCLK_HZ / 1000000));
  return ESP_OK;
}

esp_err_t board_screen_draw_bitmap(int x0, int y0, int x1, int y1,
                                 const void *pixels) {
  if (!s_panel) return ESP_ERR_INVALID_STATE;
  // Drop any stale completion from a previous transfer.
  xSemaphoreTake(s_color_done, 0);
  esp_err_t err = esp_lcd_panel_draw_bitmap(s_panel, x0, y0, x1, y1, pixels);
  if (err != ESP_OK) return err;
  if (xSemaphoreTake(s_color_done, pdMS_TO_TICKS(1000)) != pdTRUE) {
    ESP_LOGW(TAG, "wait color transfer timeout");
    return ESP_ERR_TIMEOUT;
  }
  return ESP_OK;
}

esp_lcd_panel_handle_t board_screen_get_panel(void) { return s_panel; }
