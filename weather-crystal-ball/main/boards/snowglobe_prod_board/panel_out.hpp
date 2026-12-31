#ifndef BOARD_PANEL_OUT_HPP
#define BOARD_PANEL_OUT_HPP

// 条带输出：用 esp_lcd_panel_draw_bitmap 把 RGB565_SWAPPED 条带送到 ST77916。
// 每个绘制核一条队列，每条队列两个缓冲（内部 DMA RAM；PSRAM 直接 DMA 在
// 40 MHz QSPI 下会 TX underflow）。allocate() 可在 Wi-Fi 启动前先占用内存。

#include <cstdint>

#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace board {

class PanelOut {
 public:
  static constexpr int QUEUES_MAX = 2;

  // 预先从内部 DMA RAM 分配 queues 组双缓冲（64 字节对齐）。可在网络
  // 启动前调用，避免内部 RAM 碎片化后分配失败；重复同参数调用为幂等。
  bool allocate(int w, int h, int stripH, int queues);

  // 绑定面板并准备互斥锁；若尚未 allocate 会先分配缓冲。
  bool init(esp_lcd_panel_handle_t panel, int w, int h, int stripH, int queues);

  // 把缓冲 i 画出的条带 [x, x+w) x [y, y+rows) 推到屏幕（阻塞到传输完成）
  void submit(int q, int i, int x, int y, int w, int rows);

  // 等待队列 q 上一笔提交完成（当前 submit 为同步，drain 为空操作）
  void drain(int q);

  uint16_t *buffer(int q, int i) const { return buf_[q][i]; }

 private:
  esp_lcd_panel_handle_t panel_ = nullptr;
  uint16_t *buf_[QUEUES_MAX][2] = {};
  SemaphoreHandle_t lock_ = nullptr;
  int stripH_ = 0;
  int queues_ = 0;
  int width_ = 0;
  int height_ = 0;
};

PanelOut &panelOut();

}  // namespace board

#endif  // BOARD_PANEL_OUT_HPP
