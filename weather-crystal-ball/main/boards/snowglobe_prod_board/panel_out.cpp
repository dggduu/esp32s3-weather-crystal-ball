// ST77916 条带输出实现（esp_lcd_panel_draw_bitmap）。
// 注意：esp_lcd_panel_draw_bitmap 经 ST77916 驱动 tx_color 内部等待传输完成后
// 才返回，因此用互斥锁串行化多核提交即可保证 PCA9539 CS 线与 SPI 总线安全。

#include "panel_out.hpp"

#include <cstdio>
#include <cstring>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

namespace board {

namespace {
const char *TAG = "PANEL_OUT";
}

bool PanelOut::allocate(int w, int h, int stripH, int queues) {
  if (w <= 0 || h <= 0 || stripH <= 0 || queues < 1 || queues > QUEUES_MAX) {
    return false;
  }
  if (queues_ > 0) {
    return width_ == w && height_ == h && stripH_ == stripH &&
           queues_ == queues;
  }
  const size_t bytes = (size_t)w * (size_t)stripH * sizeof(uint16_t);
  // Internal DMA RAM only. Direct SPI DMA from PSRAM is supported by the S3
  // hardware but underflows at 40 MHz QSPI when the CPUs render into PSRAM
  // at the same time (observed: "spi_master: DMA TX underflow detected").
  // 64-byte alignment covers the data cache line / DMA alignment; 360*10*2
  // = 7200 bytes is a multiple of 64.
  constexpr size_t kAlign = 64;
  constexpr uint32_t kCaps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
  for (int q = 0; q < queues; q++) {
    for (int i = 0; i < 2; i++) {
      void *mem = heap_caps_aligned_alloc(kAlign, bytes, kCaps);
      if (!mem) {
        ESP_LOGE(TAG,
                 "strip buffer (%u bytes) did not fit in internal DMA RAM: "
                 "largest block %u, free %u (total need %u)",
                 (unsigned)bytes,
                 (unsigned)heap_caps_get_largest_free_block(kCaps),
                 (unsigned)heap_caps_get_free_size(kCaps),
                 (unsigned)(bytes * (size_t)(queues * 2)));
        // Release whatever was already allocated so a retry can succeed.
        for (int rq = 0; rq < queues; rq++) {
          for (int ri = 0; ri < 2; ri++) {
            if (buf_[rq][ri]) {
              heap_caps_free(buf_[rq][ri]);
              buf_[rq][ri] = nullptr;
            }
          }
        }
        return false;
      }
      buf_[q][i] = (uint16_t *)mem;
      memset(buf_[q][i], 0, bytes);
    }
  }
  width_ = w;
  height_ = h;
  stripH_ = stripH;
  queues_ = queues;
  ESP_LOGI(TAG,
           "strip buffers: %u x %u bytes in internal DMA RAM (64-byte aligned, "
           "need %u bytes)",
           (unsigned)(queues * 2), (unsigned)bytes,
           (unsigned)(bytes * (size_t)(queues * 2)));
  return true;
}

bool PanelOut::init(esp_lcd_panel_handle_t panel, int w, int h, int stripH,
                    int queues) {
  if (!panel || w <= 0 || h <= 0 || stripH <= 0 || queues < 1 ||
      queues > QUEUES_MAX) {
    return false;
  }
  if (!allocate(w, h, stripH, queues)) {
    ESP_LOGE(TAG, "strip buffer allocation failed (see above)");
    return false;
  }
  panel_ = panel;
  if (!lock_) lock_ = xSemaphoreCreateMutex();
  if (!lock_) return false;
  ESP_LOGI(TAG, "panel out ready: %dx%d, strips of %d rows, %d queue(s)", w, h,
           stripH, queues);
  return true;
}

void PanelOut::submit(int q, int i, int x, int y, int w, int rows) {
  if (!panel_ || q < 0 || q >= QUEUES_MAX || i < 0 || i > 1 || !buf_[q][i]) {
    return;
  }
  if (rows > stripH_) {
    ESP_LOGE(TAG, "strip rows %d exceed %d", rows, stripH_);
    return;
  }
  xSemaphoreTake(lock_, portMAX_DELAY);
  const esp_err_t err =
      esp_lcd_panel_draw_bitmap(panel_, x, y, x + w, y + rows, buf_[q][i]);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "draw_bitmap failed: %s", esp_err_to_name(err));
  }
  xSemaphoreGive(lock_);
}

void PanelOut::drain(int q) {
  (void)q;
  // submit() 已同步等待传输完成
}

PanelOut &panelOut() {
  static PanelOut out;
  return out;
}

}  // namespace board
