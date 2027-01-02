#ifndef ST77916_DISPLAY_HPP
#define ST77916_DISPLAY_HPP

// ST77916 QSPI panel driver (implements platform::DisplayDriver).
// Board integration (BSP) fills St77916Config from its board_config.h pins.

#include <cstdint>

#include "platform/display_driver.hpp"

namespace drivers {

struct St77916Config {
  int host = 1;  // SPI2_HOST
  int sclk = 15, d0 = 10, d1 = 11, d2 = 12, d3 = 13;
  int cs = 14, rst = 9, bl = 7, pwr_en = 8;
  int pclk_hz = 40 * 1000 * 1000;
  int width = 360, height = 360;
  int strip_rows = 10;
  int blk_on_level = 1;
  int pwr_on_level = 1;
  int swap_xy = 0, mirror_x = 0, mirror_y = 0;
};

class St77916Display final : public platform::DisplayDriver {
 public:
  explicit St77916Display(const St77916Config &cfg) : cfg_(cfg) {}

  bool powerUp() override;
  bool init(int &width, int &height) override;
  void powerDown() override;
  void backlightSetPercent(int percent) override;
  bool drawBitmap(int x0, int y0, int x1, int y1,
                  const void *pixels) override;

 private:
  void blPwmInit();
  void blPwmWrite(int percent);
  void configureOutput(int pin, int level);

  St77916Config cfg_;
  void *io_handle_ = nullptr;
  void *panel_ = nullptr;
  void *color_done_ = nullptr;
  bool inited_ = false;
  bool bl_pwm_ready_ = false;
};

}  // namespace drivers

#endif  // ST77916_DISPLAY_HPP
