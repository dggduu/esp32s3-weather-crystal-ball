#ifndef BOARD_PANEL_OUT_HPP
#define BOARD_PANEL_OUT_HPP

// Strip output service: pushes RGB565_SWAPPED strips to the active display
// driver (platform::DisplayDriver, implemented by the chip driver in
// drivers/display/*). One queue per draw core, double buffered in internal
// DMA RAM. allocate() reserves memory before Wi-Fi starts.

#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "platform/display_driver.hpp"

namespace board {

class PanelOut {
 public:
  static constexpr int QUEUES_MAX = 2;

  // 预先从内部 DMA RAM 分配 queues 组双缓冲（64 字节对齐）。可在网络
  // 启动前调用，避免内部 RAM 碎片化后分配失败；重复同参数调用为幂等。
  bool allocate(int w, int h, int stripH, int queues);

  // 绑定面板并准备互斥锁；若尚未 allocate 会先分配缓冲。
  bool init(platform::DisplayDriver *display, int w, int h, int stripH, int queues);

  // 把缓冲 i 画出的条带 [x, x+w) x [y, y+rows) 推到屏幕（阻塞到传输完成）
  void submit(int q, int i, int x, int y, int w, int rows);

  // 等待队列 q 上一笔提交完成（当前 submit 为同步，drain 为空操作）
  void drain(int q);

  uint16_t *buffer(int q, int i) const { return buf_[q][i]; }

 private:
  platform::DisplayDriver *display_ = nullptr;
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
