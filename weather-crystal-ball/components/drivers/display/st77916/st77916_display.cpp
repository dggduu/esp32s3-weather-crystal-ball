// ST77916 QSPI panel driver implementation (platform::DisplayDriver).
// Refactored from the original board-specific board_screen.c: pin/geometry
// configuration is passed in through St77916Config by the BSP board.

#include "st77916_display.hpp"

#include <cstdint>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "boe18_st77916_init.inc"

namespace drivers {
namespace {

const char *TAG = "ST77916";
constexpr ledc_mode_t kBlLedcMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBlLedcTimer = LEDC_TIMER_0;
constexpr ledc_channel_t kBlLedcChan = LEDC_CHANNEL_0;
constexpr ledc_timer_bit_t kBlLedcBits = LEDC_TIMER_10_BIT;
constexpr uint32_t kBlLedcMax = 1023u;
constexpr int kBlLedcHz = 5000;

esp_lcd_panel_handle_t as_panel(void *p) {
  return static_cast<esp_lcd_panel_handle_t>(p);
}

bool IRAM_ATTR colorTransDoneCb(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t *edata,
                                void *user_ctx) {
  (void)io;
  (void)edata;
  SemaphoreHandle_t sem = static_cast<SemaphoreHandle_t>(user_ctx);
  BaseType_t woken = pdFALSE;
  if (sem) xSemaphoreGiveFromISR(sem, &woken);
  return woken == pdTRUE;
}

}  // namespace

void St77916Display::blPwmInit() {
  if (bl_pwm_ready_) return;
  ledc_timer_config_t timer = {};
  timer.speed_mode = kBlLedcMode;
  timer.timer_num = kBlLedcTimer;
  timer.duty_resolution = kBlLedcBits;
  timer.freq_hz = kBlLedcHz;
  timer.clk_cfg = LEDC_AUTO_CLK;
  ESP_ERROR_CHECK(ledc_timer_config(&timer));
  ledc_channel_config_t chan = {};
  chan.gpio_num = (gpio_num_t)cfg_.bl;
  chan.speed_mode = kBlLedcMode;
  chan.channel = kBlLedcChan;
  chan.timer_sel = kBlLedcTimer;
  chan.duty = 0;
  chan.hpoint = 0;
  ESP_ERROR_CHECK(ledc_channel_config(&chan));
  bl_pwm_ready_ = true;
}

void St77916Display::blPwmWrite(int percent) {
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  if (!bl_pwm_ready_) blPwmInit();
  uint32_t duty =
      (uint32_t)(((uint32_t)percent * kBlLedcMax + 50u) / 100u);
  if (!cfg_.blk_on_level) duty = kBlLedcMax - duty;
  ledc_set_duty(kBlLedcMode, kBlLedcChan, duty);
  ledc_update_duty(kBlLedcMode, kBlLedcChan);
}

void St77916Display::configureOutput(int pin, int level) {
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

bool St77916Display::powerUp() {
  ESP_LOGI(TAG, "power up: PWR_EN=%d RST=%d BLK=%d CS=%d", cfg_.pwr_en,
           cfg_.rst, cfg_.bl, cfg_.cs);
  blPwmWrite(0);
  configureOutput(cfg_.rst, 0);
  configureOutput(cfg_.pwr_en, cfg_.pwr_on_level);
  vTaskDelay(pdMS_TO_TICKS(20));
  gpio_set_level((gpio_num_t)cfg_.rst, 1);
  vTaskDelay(pdMS_TO_TICKS(120));
  return true;
}

void St77916Display::powerDown() {
  if (!inited_) {
    if (bl_pwm_ready_) {
      blPwmWrite(0);
    } else {
      configureOutput(cfg_.bl, !cfg_.blk_on_level);
    }
    configureOutput(cfg_.rst, 0);
    configureOutput(cfg_.pwr_en, !cfg_.pwr_on_level);
    return;
  }
  blPwmWrite(0);
  gpio_set_level((gpio_num_t)cfg_.rst, 0);
  gpio_set_level((gpio_num_t)cfg_.pwr_en, !cfg_.pwr_on_level);
}

void St77916Display::backlightSetPercent(int percent) {
  blPwmWrite(percent);
}

bool St77916Display::init(int &width, int &height) {
  width = cfg_.width;
  height = cfg_.height;
  if (inited_) return true;
  if (!color_done_) {
    color_done_ = xSemaphoreCreateBinary();
    if (!color_done_) return false;
  }
  ESP_LOGI(TAG, "init QSPI: host=%d SCK=%d D0=%d D1=%d D2=%d D3=%d CS=%d",
           cfg_.host, cfg_.sclk, cfg_.d0, cfg_.d1, cfg_.d2, cfg_.d3, cfg_.cs);
  spi_bus_config_t buscfg = {};
  buscfg.mosi_io_num = cfg_.d0;
  buscfg.miso_io_num = cfg_.d1;
  buscfg.sclk_io_num = cfg_.sclk;
  buscfg.quadwp_io_num = cfg_.d2;
  buscfg.quadhd_io_num = cfg_.d3;
  buscfg.max_transfer_sz =
      cfg_.width * cfg_.strip_rows * (int)sizeof(uint16_t);
  if (spi_bus_initialize((spi_host_device_t)cfg_.host, &buscfg,
                         SPI_DMA_CH_AUTO) != ESP_OK) {
    return false;
  }

  esp_lcd_panel_io_handle_t io = nullptr;
  esp_lcd_panel_io_spi_config_t io_cfg = {};
  io_cfg.cs_gpio_num = (gpio_num_t)cfg_.cs;
  io_cfg.dc_gpio_num = GPIO_NUM_NC;
  io_cfg.spi_mode = 0;
  io_cfg.pclk_hz = cfg_.pclk_hz;
  io_cfg.trans_queue_depth = 4;
  io_cfg.on_color_trans_done = colorTransDoneCb;
  io_cfg.user_ctx = color_done_;
  io_cfg.lcd_cmd_bits = 32;
  io_cfg.lcd_param_bits = 8;
  io_cfg.flags.quad_mode = 1;
  if (esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)cfg_.host, &io_cfg,
                               &io) != ESP_OK) {
    return false;
  }

  st77916_vendor_config_t vendor = {};
  vendor.init_cmds = boe18_st77916_init_cmds;
  vendor.init_cmds_size =
      sizeof(boe18_st77916_init_cmds) / sizeof(st77916_lcd_init_cmd_t);
  vendor.flags.use_qspi_interface = 1;

  esp_lcd_panel_dev_config_t panel_cfg = {};
  panel_cfg.reset_gpio_num = (gpio_num_t)cfg_.rst;
  panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panel_cfg.bits_per_pixel = 16;
  panel_cfg.flags.reset_active_high = 0;
  panel_cfg.vendor_config = &vendor;

  esp_lcd_panel_handle_t panel = nullptr;
  if (esp_lcd_new_panel_st77916(io, &panel_cfg, &panel) != ESP_OK) {
    return false;
  }
  io_handle_ = io;
  panel_ = panel;
  if (esp_lcd_panel_reset(panel) != ESP_OK ||
      esp_lcd_panel_init(panel) != ESP_OK) {
    return false;
  }
  esp_lcd_panel_swap_xy(panel, cfg_.swap_xy);
  esp_lcd_panel_mirror(panel, cfg_.mirror_x, cfg_.mirror_y);
  esp_lcd_panel_disp_on_off(panel, true);
  vTaskDelay(pdMS_TO_TICKS(20));
  inited_ = true;
  ESP_LOGI(TAG, "init done (%dx%d, %d MHz QSPI)", cfg_.width, cfg_.height,
           cfg_.pclk_hz / 1000000);
  return true;
}

bool St77916Display::drawBitmap(int x0, int y0, int x1, int y1,
                                const void *pixels) {
  esp_lcd_panel_handle_t panel = as_panel(panel_);
  if (!panel) return false;
  SemaphoreHandle_t sem = static_cast<SemaphoreHandle_t>(color_done_);
  xSemaphoreTake(sem, 0);
  esp_err_t err = esp_lcd_panel_draw_bitmap(panel, x0, y0, x1, y1, pixels);
  if (err != ESP_OK) return false;
  if (xSemaphoreTake(sem, pdMS_TO_TICKS(1000)) != pdTRUE) {
    ESP_LOGW(TAG, "wait color transfer timeout");
    return false;
  }
  return true;
}

}  // namespace drivers
