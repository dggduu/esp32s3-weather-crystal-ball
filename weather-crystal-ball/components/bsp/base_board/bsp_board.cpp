// Shared board runtime for the ST77916 + copper-foil TouchKey board family.
// See bsp_board.hpp for the division of responsibility between this base
// class and the per-board BSP implementation.

#include "bsp_board.hpp"
#include "snow_log.hpp"

#include <esp_heap_caps.h>
#include <esp_sleep.h>
#include <esp_system.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "board_config.h"
#include "imu_device.hpp"
#include "platform/display_driver.hpp"
#include "panel_out.hpp"
#include "sdkconfig.h"

namespace board {
namespace {

namespace g2 = shapoco::gfx2d;

#ifndef CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT
#define CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT 25
#endif
#ifndef CONFIG_SNOWGLOBE_STANDBY_MODE
#define CONFIG_SNOWGLOBE_STANDBY_MODE 0
#endif
#ifndef CONFIG_SNOWGLOBE_STANDBY_TIMEOUT_S
#define CONFIG_SNOWGLOBE_STANDBY_TIMEOUT_S 600
#endif
#ifndef CONFIG_SNOWGLOBE_IDLE_MODE
#define CONFIG_SNOWGLOBE_IDLE_MODE 0
#endif
#ifndef CONFIG_SNOWGLOBE_IDLE_TIMEOUT_S
#define CONFIG_SNOWGLOBE_IDLE_TIMEOUT_S 60
#endif
#ifndef CONFIG_SNOWGLOBE_IDLE_BACKLIGHT_PCT
#define CONFIG_SNOWGLOBE_IDLE_BACKLIGHT_PCT 30
#endif
#ifndef CONFIG_SNOWGLOBE_IDLE_FPS
#define CONFIG_SNOWGLOBE_IDLE_FPS 2
#endif

constexpr int SCREEN_W = BOARD_LCD_H_RES;
constexpr int SCREEN_H = BOARD_LCD_V_RES;
constexpr size_t ARENA2D_SCRATCH_BYTES = 16384;
constexpr uint32_t WORKER_STACK_BYTES = 16 * 1024;
constexpr int64_t LOG_INTERVAL_US = 5000000;

// Backlight / power management.
constexpr int64_t BATTERY_POLL_INTERVAL_US = 2000000;
constexpr float BACKLIGHT_FADE_SECONDS = 0.8f;  // 0 -> 100% fade-in time
constexpr int BACKLIGHT_LOW_BATTERY_PCT = 30;   // dimmed target below threshold
#if CONFIG_SNOWGLOBE_IDLE_MODE
constexpr int64_t IDLE_TIMEOUT_US =
    (int64_t)CONFIG_SNOWGLOBE_IDLE_TIMEOUT_S * 1000000LL;
constexpr int IDLE_BACKLIGHT_PCT = CONFIG_SNOWGLOBE_IDLE_BACKLIGHT_PCT;
constexpr int IDLE_FPS =
    CONFIG_SNOWGLOBE_IDLE_FPS > 0 ? CONFIG_SNOWGLOBE_IDLE_FPS : 1;
#endif
constexpr float STANDBY_FADE_SECONDS =
    2.0f;  // 100% -> 0% backlight fade-out before sleep
#if CONFIG_SNOWGLOBE_STANDBY_MODE
constexpr int64_t STANDBY_IDLE_TIMEOUT_US =
    (int64_t)CONFIG_SNOWGLOBE_STANDBY_TIMEOUT_S * 1000000LL;
#endif

// Same 1S Li-ion linear estimate as app::batteryPercent().
inline int batteryPercent(float volts) {
  const float p = (volts - 3.3f) / 0.9f * 100.0f;
  if (p <= 0.0f) return 0;
  if (p >= 100.0f) return 100;
  return (int)(p + 0.5f);
}

[[noreturn]] void halt(const char *msg) {
  for (;;) {
    SNOW_LOG("board: %s\n", msg);
    vTaskDelay(pdMS_TO_TICKS(2000));
  }
}

}  // namespace

int BspBoard::width() const { return SCREEN_W; }
int BspBoard::height() const { return SCREEN_H; }

bool BspBoard::prepareDisplayMemory(int drawCores, int stripRows) {
  const int cores = std::clamp(drawCores, 1, 2);
  const int rows = std::clamp(stripRows, 1, SCREEN_H);
  return panelOut().allocate(SCREEN_W, SCREEN_H, rows, cores);
}

void *BspBoard::alloc(size_t bytes, bool internal) {
  void *p = nullptr;
  if (internal && bytes == reservedBytes_ && reservedLeft_ > 0) {
    SNOW_LOG("board: %u bytes in internal RAM (reserved)\n",
                (unsigned)bytes);
    return reserved_[--reservedLeft_];
  }
  for (int i = 0; i < 2 && !p; i++, internal = !internal) {
    p = heap_caps_aligned_alloc(
        16, bytes,
        (internal ? MALLOC_CAP_INTERNAL : MALLOC_CAP_SPIRAM) |
            MALLOC_CAP_8BIT);
    if (p)
      SNOW_LOG("board: %u bytes in %s\n", (unsigned)bytes,
                  internal ? "internal RAM" : "PSRAM");
  }
  if (!p)
    SNOW_LOG("board: %u bytes did not fit\n", (unsigned)bytes);
  return p;
}

void BspBoard::drawFrame() {
  beginFrame(true);
  drawStrips(0);
  panelOut().drain(0);
}

uint32_t BspBoard::pollKeys() {
  if (!key_) return KEY_NONE;
  key_->poll();
  const uint32_t ev = key_->takeEvents();
  uint32_t keys = KEY_NONE;
  if (ev & key::SHORT) keys |= KEY_SHORT;
  if (ev & key::LONG) keys |= KEY_LONG;
  if (ev & key::LONG3S) keys |= KEY_LONG3S;
  if (ev & key::RELEASE) keys |= KEY_RELEASE;
  return keys;
}

void BspBoard::drawStrips(int core) {
  PanelOut &out = panelOut();
  g2::Graphics2D &g = gfx_[core];
  for (;;) {
    const int s = nextStrip_.fetch_add(1, std::memory_order_relaxed);
    if (s >= strips_) break;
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

void BspBoard::beginFrame(bool whole) {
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

void BspBoard::workerTask(void *arg) {
  auto *self = static_cast<BspBoard *>(arg);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->drawStrips(1);
    xTaskNotifyGive(self->mainTask_);
  }
}

bool BspBoard::bringUpDisplay() {
  platform::DisplayDriver *d = platform::display();
  if (!d || !d->powerUp()) return false;
  int w = 0, h = 0;
  if (!d->init(w, h)) return false;
  // Backlight stays off here; it is enabled (and faded in) once the first
  // complete frame has been drawn.
  return true;
}

// 100 Hz IMU sampling task: the render loop only runs at ~12-20 fps, which
// would alias hand-shake acceleration peaks away (the gesture detector in
// app::updatePerturb() drains every sample this task publishes).
void BspBoard::imuTaskFn(void *arg) {
  auto *self = static_cast<BspBoard *>(arg);
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    self->pollImu();
    vTaskDelayUntil(&last, pdMS_TO_TICKS(10));
  }
}

void BspBoard::pollImu() {
  if (!imuReady_) return;
  imu::Sample s{};
  const bool ok = imu_.read(s);
  if (ok) {
    // Any significant motion (picked up / shaken / tilted) counts as user
    // activity and wakes the idle mode. Thresholds sit well above the sensor
    // noise and the ~1 deg/s gyro bias.
    const float accRm = std::sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
    const float gyroRm = std::sqrt(s.gx * s.gx + s.gy * s.gy + s.gz * s.gz);
    if (std::fabs(accRm - 1.0f) > 0.18f || gyroRm > 0.35f) {
      const int64_t now = esp_timer_get_time();
      lastActivityUs_.store(now);
      // Rate-limited diagnostic (verbose builds only): shows whether idle is
      // being kept awake by IMU motion instead of real user activity.
      static int64_t lastLogUs = 0;
      if (now - lastLogUs >= 5000000LL) {
        lastLogUs = now;
        SNOW_LOG("board: IMU motion keeps device active "
                 "(acc %.2f g, gyro %.2f rad/s)\n",
                 accRm, gyroRm);
      }
    }
  }
  static bool first = true;
  if (ok && first) {
    SNOW_LOG("board: IMU %s first sample accel(%.3f, %.3f, %.3f) g, "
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

void BspBoard::setBacklightTarget(int percent) {
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;
  if (percent == backlightTarget_) return;
  backlightTarget_ = percent;
  SNOW_LOG("board: backlight target %d%%\n", backlightTarget_);
}

void BspBoard::pollBacklightBattery(int64_t nowUs) {
  if (lastBatteryPollUs_ != 0 &&
      nowUs - lastBatteryPollUs_ < BATTERY_POLL_INTERVAL_US) {
    return;
  }
  lastBatteryPollUs_ = nowUs;
  float volts = 0.0f;
  const bool ok = batteryVoltage(volts) && volts > 0.5f && volts < 5.5f;
  const int pct = ok ? batteryPercent(volts) : 100;
  batteryTarget_ = (ok && pct < CONFIG_SNOWGLOBE_BACKLIGHT_LOW_BATTERY_PCT)
                       ? BACKLIGHT_LOW_BATTERY_PCT
                       : 100;
  applyPowerTarget();
}

// Single place that decides the desired backlight brightness: standby fade >
// idle dimming > battery-based target.
void BspBoard::applyPowerTarget() {
  if (standbyFading_) return;
#if CONFIG_SNOWGLOBE_IDLE_MODE
  if (idle_) {
    setBacklightTarget(IDLE_BACKLIGHT_PCT);
    return;
  }
#endif
  setBacklightTarget(batteryTarget_);
}

void BspBoard::updateBacklight(float dt) {
  if (!screenReady_) return;
  if (dt < 0.0f) dt = 0.0f;
  if (dt > 0.25f) dt = 0.25f;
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
    if (platform::display()) platform::display()->backlightSetPercent(pct);
    backlightApplied_ = pct;
  }
}

#if CONFIG_SNOWGLOBE_STANDBY_MODE
void BspBoard::enterStandby() {
  SNOW_LOG("board: standby: backlight off, entering deep sleep (touch key "
              "wakes)\n");
  // Configure the TouchKey as deep sleep wake-up source before cutting the
  // display; on failure restart instead of sleeping without a wake source.
  if (!key::primaryKey().configureDeepSleepWakeup()) {
    SNOW_LOG("board: standby: touch wake setup failed, restarting\n");
    esp_restart();
  }
  if (platform::display()) platform::display()->backlightSetPercent(0);
  backlightNow_ = 0.0f;
  backlightApplied_ = 0;
  if (platform::display()) platform::display()->powerDown();
  esp_deep_sleep_start();
}
#endif

void BspBoard::run(const App &app) {
  app_ = app;
  const int cores = std::clamp(app_.drawCores, 1, 2);
  if (esp_sleep_get_wakeup_causes() & (1ULL << ESP_SLEEP_WAKEUP_TOUCHPAD)) {
    SNOW_LOG("board: woke from deep sleep (touch key)\n");
  }

  // Key first (the TouchKey backend does a startup alignment; avoid touching
  // the copper foil during boot). Display still works if it fails.
  key_ = &key::primaryKey();
  {
    key::Config kcfg;
    kcfg.threshold = BOARD_KEY_THRESHOLD;
    kcfg.debounce_active = BOARD_KEY_DEBOUNCE_ACTIVE;
    kcfg.debounce_inactive = BOARD_KEY_DEBOUNCE_INACTIVE;
    kcfg.long_ms = BOARD_KEY_LONG_MS;
    kcfg.long3s_ms = BOARD_KEY_LONG3S_MS;
    kcfg.short_ms = BOARD_KEY_SHORT_MS;
    if (!key_->init(kcfg)) {
      SNOW_LOG("board: key '%s' init failed; key input disabled\n",
                  key_->name());
    }
  }

  if (!bringUpDisplay()) {
    halt("display bring-up failed");
  }

  // Board IMU (driver soldered on this board); continue without on failure.
  if (!bringUpImu()) {
    SNOW_LOG(
        "board: IMU not found on SDA=%d SCL=%d; IMU features disabled\n",
        (int)BOARD_IMU_SDA, (int)BOARD_IMU_SCL);
  }

  for (int i = 0;
       i < std::clamp(app_.reservedBlocks, 0, 4) && app_.reservedBytes > 0;
       i++) {
    void *p = heap_caps_aligned_alloc(16, app_.reservedBytes,
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!p) break;
    reserved_[reservedLeft_++] = p;
    reservedBytes_ = app_.reservedBytes;
  }

  stripRows_ = std::clamp(app_.stripRows, 1, SCREEN_H);
  if (!panelOut().init(platform::display(), SCREEN_W, SCREEN_H, stripRows_, cores)) {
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
    SNOW_LOG("board: worker task not created (internal RAM free %u)\n",
                (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    halt("worker task not created");
  }

  // Board ready: let the application build the scene and allocate arenas.
  app_.setup(SCREEN_W, SCREEN_H);
  if (app_.hooks) hooks_ = *app_.hooks;

  const bool pipelined = hooks_.present && cores == 2;

  SNOW_LOG(
      "board: %dx%d, %d strips of %d rows, %d core(s); internal RAM free %u, "
      "PSRAM free %u\n",
      SCREEN_W, SCREEN_H, (SCREEN_H + stripRows_ - 1) / stripRows_, stripRows_,
      cores, (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

  const int64_t start = esp_timer_get_time();
  lastActivityUs_.store(start);
  lastTouchUs_.store(start);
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
    SNOW_LOG("board: IMU task not created, polling in the frame loop\n");
  }

  const auto update = [&] {
    const int64_t t0 = esp_timer_get_time();
    if (!imuTask_) pollImu();  // fallback: publish a sample before update()
    Input in = {};
    in.pointer = Pointer{false, 0, 0};
    in.buttons = 0;
    in.keys = pendingKeys_ | pollKeys();
    pendingKeys_ = 0;
    in.keyHeld = (key_ != nullptr) && key_->pressed();
    if (in.keys != KEY_NONE || (key_ && key_->pressed()) || in.pointer.down) {
      lastActivityUs_.store(t0);
      lastTouchUs_.store(t0);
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
#if CONFIG_SNOWGLOBE_IDLE_MODE
    const int64_t loopUs = esp_timer_get_time();
    // Idle when neither touch nor IMU motion happened for IDLE_TIMEOUT_S.
    // The loop keeps polling keys (below) while skipping most rendered frames.
    const bool wasIdle = idle_;
    idle_ = screenReady_ && !standbyFading_ &&
            (loopUs - lastActivityUs_.load() >= IDLE_TIMEOUT_US);
    if (idle_ != wasIdle) {
      SNOW_LOG("board: %s\n", idle_ ? "idle mode: backlight dimmed, frame rate reduced"
                                   : "active: backlight and frame rate restored");
      nextIdleFrameUs_ = 0;
      applyPowerTarget();
    }
    bool renderFrame = true;
    if (idle_) {
      if (loopUs < nextIdleFrameUs_) {
        renderFrame = false;
      } else {
        nextIdleFrameUs_ = loopUs + 1000000LL / IDLE_FPS;
      }
    }
#else
    const bool renderFrame = true;
#endif

    if (renderFrame) {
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
        if (hooks_.present) hooks_.present();
        beginFrame(false);
        if (cores == 2) xTaskNotifyGive(workerTask_);
        drawStrips(0);
        if (cores == 2) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      }
    } else {
      // Idle between low-rate frames: only poll the key so a touch wakes the
      // loop at once; any gesture bits are kept for the next update().
      const uint32_t k = pollKeys();
      pendingKeys_ |= k;
      if (k != KEY_NONE || (key_ && key_->pressed())) {
        const int64_t t = esp_timer_get_time();
        lastActivityUs_.store(t);
        lastTouchUs_.store(t);
      }
    }
    const int64_t nowUs = esp_timer_get_time();
    if (!screenReady_) {
      screenReady_ = true;
      lastActivityUs_.store(nowUs);
      lastTouchUs_.store(nowUs);
    }
    if (!standbyFading_) pollBacklightBattery(nowUs);
    if (!screenReadyLogged_) {
      screenReadyLogged_ = true;
      SNOW_LOG("board: first frame ready, backlight on (target %d%%)\n",
                  backlightTarget_);
    }
    updateBacklight((float)(nowUs - lastBacklightUs_) * 1e-6f);
    lastBacklightUs_ = nowUs;
#if CONFIG_SNOWGLOBE_STANDBY_MODE
    if (!standbyFading_) {
      if (screenReady_ &&
          nowUs - lastTouchUs_.load() >= STANDBY_IDLE_TIMEOUT_US) {
        standbyFading_ = true;
        SNOW_LOG("board: standby: no touch for %d s, fading backlight out\n",
                 CONFIG_SNOWGLOBE_STANDBY_TIMEOUT_S);
        setBacklightTarget(0);
      }
    } else if (nowUs - lastTouchUs_.load() < STANDBY_IDLE_TIMEOUT_US) {
      // Touch activity while fading out: cancel standby, restore brightness.
      standbyFading_ = false;
      idle_ = false;
      applyPowerTarget();
      SNOW_LOG("board: standby cancelled (touch activity), backlight restored\n");
    } else if (backlightNow_ <= 0.0f && backlightApplied_ == 0) {
      enterStandby();
    }
#endif
    frames++;

    const int64_t t2 = esp_timer_get_time();
    if (t2 - logSince >= LOG_INTERVAL_US) {
      const int fps10 = (int)((int64_t)frames * 10000000 / (t2 - logSince));
      SNOW_LOG(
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
    // Idle iterations sleep longer: the next low-rate frame or a key event
    // (polled every ~10 ms) ends the wait.
    if (!app_.noFrameYield) vTaskDelay(renderFrame ? 1 : pdMS_TO_TICKS(10));
  }
}

}  // namespace board
