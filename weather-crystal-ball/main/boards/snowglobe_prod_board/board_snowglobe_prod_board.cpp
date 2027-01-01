// snowglobe_prod_board implementation of board::Board (production
// "电子水晶球" board: ESP32-S3R8 + BOE1.8 ST77916 + LSM6DS3TR-C).
//
// Hardware owned by this board:
//   - ST77916 360x360 QSPI panel (board_screen.c + panel_out.cpp),
//     LCD_IOVCC enable active low on GPIO8 (P-MOS Q2)
//   - GPIO6 copper-foil TouchKey via key::Key (main/key, backend
//   main/keys/touchkey)
//   - LSM6DS3TR-C IMU (I2C 0x6A) mounted on the board's generic imu::ImuDevice
//
// Frame loop: each core draws strips into internal DMA buffers and pushes
// them to the panel; the app's update()/draw() callbacks are called from the
// main task and the optional core-1 worker task.

#include "board_snowglobe_prod_board.hpp"

#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>

#include "board_config.h"
#include "board_screen.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "imu_device.hpp"
#include "imu_lsm6ds3trc.hpp"
#include "imu_orientation.hpp"
#include "key.hpp"
#include "key_touchkey.hpp"
#include "panel_out.hpp"
#include "sdkconfig.h"
#include "touchkey.h"

namespace board {
namespace {

namespace g2 = shapoco::gfx2d;

#ifndef CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT
#define CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT 25
#endif
#ifndef CONFIG_SNOWGLOBE_STANDBY_MODE
#define CONFIG_SNOWGLOBE_STANDBY_MODE 0
#endif

constexpr int SCREEN_W = 360;
constexpr int SCREEN_H = 360;
constexpr size_t ARENA2D_SCRATCH_BYTES = 16384;
constexpr uint32_t WORKER_STACK_BYTES = 16 * 1024;
constexpr int64_t LOG_INTERVAL_US = 5000000;

// Backlight / power management.
constexpr int64_t BATTERY_POLL_INTERVAL_US = 2000000;
constexpr float BACKLIGHT_FADE_SECONDS = 0.8f; // 0 -> 100% fade-in time
constexpr int BACKLIGHT_LOW_BATTERY_PCT = 30;  // dimmed target below threshold
constexpr int64_t STANDBY_IDLE_TIMEOUT_US = 10LL * 60LL * 1000000LL;
constexpr float STANDBY_FADE_SECONDS =
    2.0f; // 100% -> 0% backlight fade-out before sleep

// Same 1S Li-ion linear estimate as app::batteryPercent().
inline int batteryPercent(float volts) {
  const float p = (volts - 3.3f) / 0.9f * 100.0f;
  if (p <= 0.0f)
    return 0;
  if (p >= 100.0f)
    return 100;
  return (int)(p + 0.5f);
}

// TouchKey (GPIO6 copper foil): no touch panel, only gesture events.
Pointer pollPointer() { return Pointer{false, 0, 0}; }

class SnowglobeProdBoard : public Board {
public:
  SnowglobeProdBoard() = default;

  const char *id() const override { return "snowglobe_prod_board"; }
  const char *title() const override {
    return "Snowglobe Prod Board (ESP32-S3R8 + BOE1.8 ST77916 + TouchKey + "
           "LSM6DS3TR-C)";
  }
  int width() const override { return SCREEN_W; }
  int height() const override { return SCREEN_H; }

  bool prepareDisplayMemory(int drawCores, int stripRows) override {
    const int cores = std::clamp(drawCores, 1, 2);
    const int rows = std::clamp(stripRows, 1, SCREEN_H);
    return panelOut().allocate(SCREEN_W, SCREEN_H, rows, cores);
  }

  void *alloc(size_t bytes, bool internal) override {
    void *p = nullptr;
    if (internal && bytes == reservedBytes_ && reservedLeft_ > 0) {
      std::printf("board: %u bytes in internal RAM (reserved)\n",
                  (unsigned)bytes);
      return reserved_[--reservedLeft_];
    }
    for (int i = 0; i < 2 && !p; i++, internal = !internal) {
      p = heap_caps_aligned_alloc(
          16, bytes,
          (internal ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM) |
              MALLOC_CAP_8BIT);
      if (p) {
        std::printf("board: %u bytes in %s\n", (unsigned)bytes,
                    internal ? "internal RAM" : "PSRAM");
      }
    }
    if (!p)
      std::printf("board: %u bytes did not fit\n", (unsigned)bytes);
    return p;
  }

  void drawFrame() override {
    beginFrame(true);
    drawStrips(0);
    panelOut().drain(0);
  }

  imu::ImuDevice *imu() override { return imuReady_ ? &imu_ : nullptr; }

  bool readImu(imu::Sample &out) override { return imu_.read(out); }

  // Battery sense: GPIO4 / ADC1_CH3, 1:1 divider (VBAT = 2 x pin voltage).
  bool batteryVoltage(float &volts) override {
    if (!initBattery())
      return false;
    int sum = 0, ok = 0;
    for (int i = 0; i < BOARD_BAT_SAMPLES; i++) {
      int raw = 0;
      if (adc_oneshot_read(batAdc_, BOARD_BAT_ADC_CHANNEL, &raw) == ESP_OK) {
        sum += raw;
        ok++;
      }
    }
    if (ok == 0)
      return false;
    const int raw = sum / ok;
    int pinMv = 0;
    if (!batCali_ || adc_cali_raw_to_voltage(batCali_, raw, &pinMv) != ESP_OK) {
      pinMv = raw * 3100 / 4095; // fallback: ~3.1 V full scale at 12 dB
    }
    volts = (float)pinMv * (float)BOARD_BAT_RATIO_X10 / 10.0f / 1000.0f;
    return true;
  }

  void run(const App &app) override;

private:
  uint32_t pollKeys() {
    if (!key_)
      return KEY_NONE;
    key_->poll();
    const uint32_t ev = key_->takeEvents();
    uint32_t keys = KEY_NONE;
    if (ev & key::SHORT)
      keys |= KEY_SHORT;
    if (ev & key::LONG)
      keys |= KEY_LONG;
    if (ev & key::LONG3S)
      keys |= KEY_LONG3S;
    if (ev & key::RELEASE)
      keys |= KEY_RELEASE;
    return keys;
  }

  bool initBattery() {
    if (batInit_)
      return batOk_;
    batInit_ = true;
    adc_oneshot_unit_init_cfg_t unitCfg = {};
    unitCfg.unit_id = BOARD_BAT_ADC_UNIT;
    if (adc_oneshot_new_unit(&unitCfg, &batAdc_) != ESP_OK) {
      std::printf("board: battery ADC unit init failed\n");
      return false;
    }
    adc_oneshot_chan_cfg_t chanCfg = {};
    chanCfg.atten = BOARD_BAT_ADC_ATTEN;
    chanCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_oneshot_config_channel(batAdc_, BOARD_BAT_ADC_CHANNEL, &chanCfg) !=
        ESP_OK) {
      std::printf("board: battery ADC channel init failed\n");
      return false;
    }
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t curveCfg = {};
    curveCfg.unit_id = BOARD_BAT_ADC_UNIT;
    curveCfg.chan = BOARD_BAT_ADC_CHANNEL;
    curveCfg.atten = BOARD_BAT_ADC_ATTEN;
    curveCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_curve_fitting(&curveCfg, &batCali_) == ESP_OK) {
      batCaliOk_ = true;
    }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    if (!batCaliOk_) {
      adc_cali_line_fitting_config_t lineCfg = {};
      lineCfg.unit_id = BOARD_BAT_ADC_UNIT;
      lineCfg.atten = BOARD_BAT_ADC_ATTEN;
      lineCfg.bitwidth = ADC_BITWIDTH_DEFAULT;
      if (adc_cali_create_scheme_line_fitting(&lineCfg, &batCali_) == ESP_OK) {
        batCaliOk_ = true;
      }
    }
#endif
    if (!batCaliOk_) {
      std::printf(
          "board: battery ADC calibration unavailable, using raw scaling\n");
    }
    batOk_ = true;
    return true;
  }
  void drawStrips(int core) {
    PanelOut &out = panelOut();
    g2::Graphics2D &g = gfx_[core];
    for (;;) {
      const int s = nextStrip_.fetch_add(1, std::memory_order_relaxed);
      if (s >= strips_)
        break;
      const int y = top_ + s * stripRows_;
      const int rows = std::min(stripRows_, bottom_ - y);
      const int idx = cur_[core];
      cur_[core] ^= 1;
      const int64_t t0 = esp_timer_get_time();
      const int w = right_ - left_;
      g.setTarget({g2::PixelFormat::RGB565_SWAPPED, (int16_t)w, (int16_t)rows,
                   (uint32_t)(w * 2), out.buffer(core, idx)});
      g.resetTransform();
      g.translate((float)-left_, (float)-y);
      app_.draw(g, y, rows, core);
      drawUs_[core] += (uint32_t)(esp_timer_get_time() - t0);
      const int64_t tout = esp_timer_get_time();
      out.drain(core);
      out.submit(core, idx, left_, y, w, rows);
      outUs_[core] += (uint32_t)(esp_timer_get_time() - tout);
    }
  }

  void beginFrame(bool whole) {
    int left = 0, top = 0, right = SCREEN_W, bottom = SCREEN_H;
    if (!whole && hooks_.frameRect) {
      hooks_.frameRect(left, top, right, bottom);
      left = std::clamp(left, 0, SCREEN_W);
      top = std::clamp(top, 0, SCREEN_H);
      right = std::clamp(right, left, SCREEN_W);
      bottom = std::clamp(bottom, top, SCREEN_H);
    }
    left_ = left;
    top_ = top;
    right_ = right;
    bottom_ = bottom;
    strips_ = (left < right) ? (bottom - top + stripRows_ - 1) / stripRows_ : 0;
    nextStrip_.store(0, std::memory_order_relaxed);
  }

  static void workerTask(void *arg) {
    auto *self = static_cast<SnowglobeProdBoard *>(arg);
    for (;;) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      self->drawStrips(1);
      xTaskNotifyGive(self->mainTask_);
    }
  }

  // IMU bring-up: the board mounts its LSM6DS3TR-C on the generic IMU device.
  bool bringUpImu() {
    imu::Config cfg{};
    // Installation orientation from board_config.h (BOARD_IMU_AXIS_X/Y/Z):
    // sample = -R * raw so accel points along gravity and the gyro frame is
    // handled by OrbitController's mount matrix.
    cfg.axis = imu::axisMappingForOrientation(imu::kScreenOrientation);
    if (!imu::kScreenOrientation.valid) {
      std::printf("board: invalid BOARD_IMU_AXIS_* selection, using default "
                  "+X/+Y/+Z\n");
    }
    std::printf(
        "board: IMU orientation axes (%d,%d,%d) signs (%+d,%+d,%+d) det %+d\n",
        (int)imu::kScreenOrientation.rawAxis[0] + 1,
        (int)imu::kScreenOrientation.rawAxis[1] + 1,
        (int)imu::kScreenOrientation.rawAxis[2] + 1,
        (int)imu::kScreenOrientation.sign[0],
        (int)imu::kScreenOrientation.sign[1],
        (int)imu::kScreenOrientation.sign[2], (int)imu::kScreenOrientation.det);
    if (!imu_.add_driver(imu::lsm6ds3trc_driver())) {
      std::printf("board: add IMU driver failed\n");
      return false;
    }
    if (!imu_.init(I2C_NUM_0, BOARD_IMU_SDA, BOARD_IMU_SCL, BOARD_IMU_I2C_HZ,
                   cfg)) {
      return false;
    }
    imuReady_ = true;
    return true;
  }

  // 100 Hz IMU sampling task: the render loop only runs at ~12-20 fps, which
  // would alias hand-shake acceleration peaks away (the gesture detector in
  // app::updatePerturb() drains every sample this task publishes).
  static void imuTaskFn(void *arg) {
    auto *self = static_cast<SnowglobeProdBoard *>(arg);
    TickType_t last = xTaskGetTickCount();
    for (;;) {
      self->pollImu();
      vTaskDelayUntil(&last, pdMS_TO_TICKS(10));
    }
  }

  void pollImu() {
    if (!imuReady_)
      return;
    imu::Sample s{};
    const bool ok = imu_.read(s);
    static bool first = true;
    if (ok && first) {
      std::printf("board: IMU %s first sample accel(%.3f, %.3f, %.3f) g, "
                  "gyro(%.3f, %.3f, %.3f) rad/s, temp %.1f C\n",
                  imu_.driver_name(), s.ax, s.ay, s.az, s.gx, s.gy, s.gz,
                  s.temperature_c);
      first = false;
    }
    if (app_.imu) {
      ImuSample out{};
      if (ok) {
        out.ax = s.ax;
        out.ay = s.ay;
        out.az = s.az;
        out.gx = s.gx;
        out.gy = s.gy;
        out.gz = s.gz;
        out.temperature_c = s.temperature_c;
        out.valid = true;
      }
      app_.imu(out);
    }
  }

  [[noreturn]] static void halt(const char *msg) {
    for (;;) {
      std::printf("board: %s\n", msg);
      vTaskDelay(pdMS_TO_TICKS(2000));
    }
  }

  // Direct GPIO LCD power/reset -> ST77916 panel (no PCA9539/I2C).
  bool bringUpDisplay() {
    if (board_screen_power_up() != ESP_OK)
      return false;
    if (board_screen_init(&panel_) != ESP_OK || !panel_)
      return false;
    // Backlight stays off here; it is enabled (and faded in) once the first
    // complete frame has been drawn.
    return true;
  }

  void setBacklightTarget(int percent) {
    if (percent < 0)
      percent = 0;
    if (percent > 100)
      percent = 100;
    if (percent == backlightTarget_)
      return;
    backlightTarget_ = percent;
    std::printf("board: backlight target %d%%\n", backlightTarget_);
  }

  void pollBacklightBattery(int64_t nowUs) {
    if (lastBatteryPollUs_ != 0 &&
        nowUs - lastBatteryPollUs_ < BATTERY_POLL_INTERVAL_US) {
      return;
    }
    lastBatteryPollUs_ = nowUs;
    float volts = 0.0f;
    const bool ok = batteryVoltage(volts) && volts > 0.5f && volts < 5.5f;
    const int pct = ok ? batteryPercent(volts) : 100;
    const int target = (ok && pct < CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT)
                           ? BACKLIGHT_LOW_BATTERY_PCT
                           : 100;
    setBacklightTarget(target);
  }

  void updateBacklight(float dt) {
    if (!screenReady_)
      return;
    if (dt < 0.0f)
      dt = 0.0f;
    if (dt > 0.25f)
      dt = 0.25f;
    const float fadeSeconds =
        standbyFading_ ? STANDBY_FADE_SECONDS : BACKLIGHT_FADE_SECONDS;
    const float step = 100.0f * dt / fadeSeconds;
    const float target = (float)backlightTarget_;
    if (backlightNow_ < target) {
      backlightNow_ = std::min(target, backlightNow_ + step);
    } else if (backlightNow_ > target) {
      backlightNow_ = std::max(target, backlightNow_ - step);
    }
    const int pct = (int)std::lround(backlightNow_);
    if (pct != backlightApplied_) {
      board_screen_backlight_set_percent(pct);
      backlightApplied_ = pct;
    }
  }

#if CONFIG_SNOWGLOBE_STANDBY_MODE
  [[noreturn]] void enterStandby() {
    std::printf("board: standby: backlight off, entering deep sleep (touch key "
                "wakes)\n");
    // Configure the TouchKey as deep sleep wake-up source before cutting the
    // display; on failure restart instead of sleeping without a wake source.
    if (touchkey_config_deep_sleep_wakeup(BOARD_KEY_THRESHOLD) != ESP_OK) {
      std::printf("board: standby: touch wake setup failed, restarting\n");
      esp_restart();
    }
    board_screen_backlight_set_percent(0);
    backlightNow_ = 0.0f;
    backlightApplied_ = 0;
    board_screen_power_down();
    esp_deep_sleep_start();
  }
#endif

  App app_ = {};
  Hooks hooks_ = {};
  imu::ImuDevice imu_;
  bool imuReady_ = false;
  key::Key *key_ = nullptr;
  int stripRows_ = 0;
  int left_ = 0, top_ = 0, right_ = SCREEN_W, bottom_ = SCREEN_H, strips_ = 0;
  g2::Graphics2D gfx_[2];
  std::atomic<int> nextStrip_{0};
  int cur_[2] = {0, 0};
  uint32_t drawUs_[2] = {0, 0};
  uint32_t outUs_[2] = {0, 0};
  TaskHandle_t mainTask_ = nullptr;
  TaskHandle_t workerTask_ = nullptr;
  TaskHandle_t imuTask_ = nullptr;
  esp_lcd_panel_handle_t panel_ = nullptr;
  adc_oneshot_unit_handle_t batAdc_ = nullptr;
  adc_cali_handle_t batCali_ = nullptr;
  bool batInit_ = false;
  bool batOk_ = false;
  bool screenReady_ = false;
  bool screenReadyLogged_ = false;
  int backlightTarget_ = 100;
  int backlightApplied_ = -1;
  float backlightNow_ = 0.0f;
  int64_t lastBacklightUs_ = 0;
  int64_t lastBatteryPollUs_ = 0;
  int64_t lastActivityUs_ = 0;
  bool standbyFading_ = false;
  int standbyResumeTarget_ = 100;
  bool batCaliOk_ = false;
  void *reserved_[4] = {};
  size_t reservedBytes_ = 0;
  int reservedLeft_ = 0;
};

void SnowglobeProdBoard::run(const App &app) {
  app_ = app;
  const int cores = std::clamp(app_.drawCores, 1, 2);
  if (esp_sleep_get_wakeup_causes() & (1ULL << ESP_SLEEP_WAKEUP_TOUCHPAD)) {
    std::printf("board: woke from deep sleep (touch key)\n");
  }

  // Key first (the TouchKey backend does a startup alignment; avoid touching
  // the copper foil during boot). Display still works if it fails.
  key_ = &key::touchKey();
  {
    key::Config kcfg;
    kcfg.threshold = BOARD_KEY_THRESHOLD;
    kcfg.debounce_active = BOARD_KEY_DEBOUNCE_ACTIVE;
    kcfg.debounce_inactive = BOARD_KEY_DEBOUNCE_INACTIVE;
    kcfg.long_ms = BOARD_KEY_LONG_MS;
    kcfg.long3s_ms = BOARD_KEY_LONG3S_MS;
    kcfg.short_ms = BOARD_KEY_SHORT_MS;
    if (!key_->init(kcfg)) {
      std::printf("board: key '%s' init failed; key input disabled\n",
                  key_->name());
    }
  }

  if (!bringUpDisplay()) {
    halt("display bring-up failed");
  }

  // Board IMU (LSM6DS3TR-C on I2C GPIO17/18); continue without IMU on failure.
  if (!bringUpImu()) {
    std::printf(
        "board: IMU not found on SDA=%d SCL=%d; IMU features disabled\n",
        (int)BOARD_IMU_SDA, (int)BOARD_IMU_SCL);
  }

  for (int i = 0;
       i < std::clamp(app_.reservedBlocks, 0, 4) && app_.reservedBytes > 0;
       i++) {
    void *p = heap_caps_aligned_alloc(16, app_.reservedBytes,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!p)
      break;
    reserved_[reservedLeft_++] = p;
    reservedBytes_ = app_.reservedBytes;
  }

  stripRows_ = std::clamp(app_.stripRows, 1, SCREEN_H);
  if (!panelOut().init(panel_, SCREEN_W, SCREEN_H, stripRows_, cores)) {
    halt("panel output failed");
  }
  for (int i = 0; i < cores; i++) {
    const size_t bytes = g2::Graphics2D::arenaBytes(ARENA2D_SCRATCH_BYTES);
    void *arena = alloc(bytes, !app_.contextArenasInPsram);
    if (!arena || !gfx_[i].init(arena, bytes)) {
      halt("no memory for the 2D context");
    }
  }

  // Create the core-1 draw worker before app::setup(): the worker only waits
  // for a notification, and creating it now (while internal RAM is still
  // free) keeps the 16 KB stack from failing after the app's allocations.
  mainTask_ = xTaskGetCurrentTaskHandle();
  if (cores == 2 &&
      xTaskCreatePinnedToCore(workerTask, "draw1", WORKER_STACK_BYTES, this, 5,
                              &workerTask_, 1) != pdPASS) {
    std::printf("board: worker task not created (internal RAM free %u)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    halt("worker task not created");
  }

  // Board ready: let the application build the scene and allocate arenas.
  app_.setup(SCREEN_W, SCREEN_H);
  if (app_.hooks)
    hooks_ = *app_.hooks;

  const bool pipelined = hooks_.present && cores == 2;

  std::printf(
      "board: %dx%d, %d strips of %d rows, %d core(s); internal RAM free %u, "
      "PSRAM free %u\n",
      SCREEN_W, SCREEN_H, (SCREEN_H + stripRows_ - 1) / stripRows_, stripRows_,
      cores, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  const int64_t start = esp_timer_get_time();
  lastActivityUs_ = start;
  lastBacklightUs_ = start;
  int64_t prev = start, logSince = start, updateUs = 0;
  int frames = 0;
  bool first = true;
  drawUs_[0] = drawUs_[1] = 0;
  outUs_[0] = outUs_[1] = 0;

  // Start the IMU sampler after app::setup() so the app side is ready. Falls
  // back to polling from the frame loop when the task cannot be created.
  if (imuReady_ &&
      xTaskCreate(imuTaskFn, "imu", 4096, this, 3, &imuTask_) != pdPASS) {
    imuTask_ = nullptr;
    std::printf("board: IMU task not created, polling in the frame loop\n");
  }

  const auto update = [&] {
    const int64_t t0 = esp_timer_get_time();
    if (!imuTask_)
      pollImu(); // fallback: publish a sample before app_.update()
    Input in = {};
    in.pointer = pollPointer();
    in.buttons = 0;
    in.keys = pollKeys();
    in.keyHeld = (key_ != nullptr) && key_->pressed();
    if (in.keys != KEY_NONE || (key_ && key_->pressed()) || in.pointer.down) {
      lastActivityUs_ = t0;
    }
    app_.update((float)(t0 - start) * 1e-6f,
                first ? 0.0f : (float)(t0 - prev) * 1e-6f, in);
    first = false;
    prev = t0;
    updateUs += esp_timer_get_time() - t0;
  };

  if (pipelined) {
    update();
    hooks_.present();
  }
  for (;;) {
    const bool netBusy = hooks_.netBusy && hooks_.netBusy();
    if (pipelined && netBusy) {
      update();
      beginFrame(false);
      drawStrips(0);
      hooks_.present();
    } else if (pipelined) {
      beginFrame(false);
      xTaskNotifyGive(workerTask_);
      update();
      drawStrips(0);
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      hooks_.present();
    } else {
      update();
      if (hooks_.present)
        hooks_.present();
      beginFrame(false);
      if (cores == 2)
        xTaskNotifyGive(workerTask_);
      drawStrips(0);
      if (cores == 2)
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
    const int64_t nowUs = esp_timer_get_time();
    if (!screenReady_) {
      screenReady_ = true;
      lastActivityUs_ = nowUs;
    }
    if (!standbyFading_) pollBacklightBattery(nowUs);
    if (!screenReadyLogged_) {
      screenReadyLogged_ = true;
      std::printf("board: first frame ready, backlight on (target %d%%)\n",
                  backlightTarget_);
    }
    updateBacklight((float)(nowUs - lastBacklightUs_) * 1e-6f);
    lastBacklightUs_ = nowUs;
#if CONFIG_SNOWGLOBE_STANDBY_MODE
    if (!standbyFading_) {
      if (screenReady_ && nowUs - lastActivityUs_ >= STANDBY_IDLE_TIMEOUT_US) {
        standbyFading_ = true;
        standbyResumeTarget_ = backlightTarget_;
        std::printf("board: standby: no touch for 10 min, fading backlight out\n");
        setBacklightTarget(0);
      }
    } else if (nowUs - lastActivityUs_ < STANDBY_IDLE_TIMEOUT_US) {
      // Touch activity while fading out: cancel standby and restore brightness.
      standbyFading_ = false;
      setBacklightTarget(standbyResumeTarget_);
      std::printf("board: standby cancelled (touch activity), backlight restored\n");
    } else if (backlightNow_ <= 0.0f && backlightApplied_ == 0) {
      enterStandby();
    }
#endif
    frames++;

    const int64_t t2 = esp_timer_get_time();
    if (t2 - logSince >= LOG_INTERVAL_US) {
      const int fps10 = (int)((int64_t)frames * 10000000 / (t2 - logSince));
      std::printf(
          "board: %d.%d fps, us/frame: update %lld, draw c0 %u c1 %u, "
          "out c0 %u c1 %u\n",
          fps10 / 10, fps10 % 10, (long long)(updateUs / frames),
          (unsigned)(drawUs_[0] / frames), (unsigned)(drawUs_[1] / frames),
          (unsigned)(outUs_[0] / frames), (unsigned)(outUs_[1] / frames));
      frames = 0;
      updateUs = 0;
      drawUs_[0] = drawUs_[1] = 0;
      outUs_[0] = outUs_[1] = 0;
      logSince = t2;
    }
    if (!app_.noFrameYield)
      vTaskDelay(1);
  }
}

} // namespace

const BoardDescriptor &snowglobeProdBoardDescriptor() {
  static const BoardDescriptor desc = {
      "snowglobe_prod_board",
      "Snowglobe Prod Board (ESP32-S3R8 + BOE1.8 ST77916 + TouchKey + "
      "LSM6DS3TR-C)",
      []() -> Board * { return new SnowglobeProdBoard(); }};
  return desc;
}

} // namespace board
