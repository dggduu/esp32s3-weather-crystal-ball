#ifndef BSP_BOARD_HPP
#define BSP_BOARD_HPP

// Shared base class for the ST77916 + copper-foil TouchKey board family.
//
// board::BaseBoard (base_board.hpp) is the standard API every board implements.
// BspBoard implements that whole runtime once for the product family:
//   - display strip pipeline (two draw cores, internal DMA strip buffers)
//   - frame loop (update / draw / panel output, optional overlapped pipeline)
//   - key gesture events (platform::KeyDriver -> key::Key) -> board::Input::keys
//   - IMU sampling task (100 Hz) feeding App::imu
//   - backlight fade-in, low-battery dimming
//   - idle power saving (optional, CONFIG_SNOWGLOBE_IDLE_MODE): dim backlight
//     and drop the frame rate when no touch / IMU motion was seen
//   - standby deep sleep (optional, CONFIG_SNOWGLOBE_STANDBY_MODE)
//   - reserved internal-RAM blocks and frame-rate logging
// It reads the hardware description (pins, panel geometry, touch tuning) from
// the selected board's board_config.h and drives the platform drivers selected
// by that board.
//
// A concrete BSP (components/bsp/<board>/) therefore only implements the pieces
// that really differ per board:
//   id(), title()                     board identity
//   addImuDriver(imu::ImuDevice &)    the IMU sensor soldered on the board
//   batteryVoltage(float &)           optional battery divider (default: none)
// Porting to another board = implement board::BaseBoard (or derive BspBoard) plus
// its own board_config.h and drivers; nothing above components/bsp/ changes.

#include <atomic>
#include <cstdint>

#include "base_board.hpp"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "key.hpp"
#include "sdkconfig.h"

namespace board {

class BspBoard : public BaseBoard {
 public:
  // --- board::BaseBoard standard API (implemented once for this family) --------
  int width() const override;
  int height() const override;
  bool prepareDisplayMemory(int drawCores, int stripRows) override;
  void *alloc(size_t bytes, bool internal) override;
  void drawFrame() override;
  [[noreturn]] void run(const App &app) override;
  bool batteryVoltage(float &volts) override {
    (void)volts;
    return false;
  }

 private:
  uint32_t pollKeys();
  void drawStrips(int core);
  void beginFrame(bool whole);
  static void workerTask(void *arg);
  bool bringUpDisplay();
  static void imuTaskFn(void *arg);
  void pollImu();
  void setBacklightTarget(int percent);
  void pollBacklightBattery(int64_t nowUs);
  void updateBacklight(float dt);
  void applyPowerTarget();
#if CONFIG_SNOWGLOBE_STANDBY_MODE
  [[noreturn]] void enterStandby();
#endif

  App app_ = {};
  Hooks hooks_ = {};
  key::Key *key_ = nullptr;
  int stripRows_ = 0;
  int left_ = 0, top_ = 0, right_ = 0, bottom_ = 0, strips_ = 0;
  shapoco::gfx2d::Graphics2D gfx_[2];
  std::atomic<int> nextStrip_{0};
  int cur_[2] = {0, 0};
  uint32_t drawUs_[2] = {0, 0};
  uint32_t outUs_[2] = {0, 0};
  TaskHandle_t mainTask_ = nullptr;
  TaskHandle_t workerTask_ = nullptr;
  TaskHandle_t imuTask_ = nullptr;
  bool screenReady_ = false;
  bool screenReadyLogged_ = false;
  int backlightTarget_ = 100;
  int backlightApplied_ = -1;
  float backlightNow_ = 0.0f;
  int64_t lastBacklightUs_ = 0;
  int64_t lastBatteryPollUs_ = 0;
  int batteryTarget_ = 100;                 // battery-only backlight target
  std::atomic<int64_t> lastActivityUs_{0};  // touch or IMU motion -> idle
  std::atomic<int64_t> lastTouchUs_{0};     // touch only -> deep-sleep standby
  bool idle_ = false;
  int64_t nextIdleFrameUs_ = 0;
  uint32_t pendingKeys_ = 0;
  bool standbyFading_ = false;
  void *reserved_[4] = {};
  size_t reservedBytes_ = 0;
  int reservedLeft_ = 0;
};

}  // namespace board

#endif  // BSP_BOARD_HPP
