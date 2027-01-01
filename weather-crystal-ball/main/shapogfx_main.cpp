// demo3d 入口（ESP32-S3 + ST77916 360x360）。
// 对应 sgfx-examples/demo/demo3d 的 main.cpp（starter/m5cores3 的入口去掉 M5 相关部分）：
// 把应用层 main/app/ 的 app::setup/update/draw 接到板级 board::run。

#include <cstdio>
#include <ctime>
#include <cstddef>

#include "app.hpp"
#include "features.hpp"
#include "sdkconfig.h"
#include "board.hpp"
#if CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD
#include "board_snowglobe_board.hpp"
#else
#include "board_snowglobe_prod_board.hpp"
#endif
#include "city_store.hpp"
#include "esp_err.h"
#include "network.hpp"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "storage.hpp"
// Only the Kconfig-selected weather provider is compiled and registered.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_SNOW_ONLY
#if defined(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
#include "weather_openmeteo.hpp"
#endif
#endif
#include "weather_service.hpp"
#if CONFIG_MBEDTLS_HARDWARE_SHA
#include "soc/soc_caps.h"
#if SOC_SHA_SUPPORT_DMA
#include "sha/sha_core.h"
#endif
#endif

// Feature/mode web modules (registered into the web portal before net::init()).
// Each mode lives in main/modes/<mode>/ and is only linked when its Kconfig
// switch selected it (see main/CMakeLists.txt).
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
void registerWeatherWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
void registerTextWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
void registerTimedTextWebModule();
#endif
#if CONFIG_SNOWGLOBE_MODEL_DOG
void registerDogWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_FILES
void registerFilesWebModule();
#endif

#ifndef APP_CONFIG_NO_FRAME_YIELD
#define APP_CONFIG_NO_FRAME_YIELD 0
#endif
// demo3d 的 2D 上下文只在条带上叠加文字与 logo，可放在 PSRAM，内部 RAM 留给渲染器 arena
#ifndef APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM
#define APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM 1
#endif
#ifndef APP_CONFIG_RESERVED_BYTES
#define APP_CONFIG_RESERVED_BYTES 0
#endif
#ifndef APP_CONFIG_RESERVED_BLOCKS
#define APP_CONFIG_RESERVED_BLOCKS 0
#endif

namespace {

// 应用层 app::hooks 转成板级 board::Hooks（app::setup 完成后拷贝）
board::Hooks hooks = {};

#if CONFIG_MBEDTLS_HARDWARE_SHA && SOC_SHA_SUPPORT_DMA
// Pre-allocate the shared crypto GDMA channels that the hardware SHA engine
// uses during TLS handshakes. Their driver objects are allocated from internal
// RAM (CONFIG_GDMA_OBJ_DRAM_SAFE) and cached forever by crypto_shared_gdma;
// doing the first allocation at boot, while internal RAM is plentiful, avoids
// the first HTTPS weather handshake failing with "no mem for group(0)" /
// "no DMA channel available" once display/Wi-Fi/httpd have taken most of it.
void prewarmCryptoGdma() {
  static uint8_t data[320] = {};  // internal DRAM, > SHA_DMA_MODE_THRESHOLD (256)
  uint8_t digest[32] = {};
  esp_sha_acquire_hardware();
  esp_sha_set_mode(SHA2_256);
  if (esp_sha_dma(SHA2_256, data, sizeof(data), nullptr, 0, true) == 0) {
    esp_sha_read_digest_state(SHA2_256, digest);
  }
  esp_sha_release_hardware();
}
#endif

}  // namespace

void *platform::alloc(size_t bytes, Memory kind) {
  return board::alloc(bytes, kind == Memory::FAST);
}

void platform::drawFrame() { board::drawFrame(); }

bool platform::batteryVoltage(float &volts) {
  return board::batteryVoltage(volts);
}

bool platform::localTime(std::tm &out) {
  const std::time_t now = std::time(nullptr);
  localtime_r(&now, &out);
  return out.tm_year >= 2024 - 1900;  // false until the clock has been set
}

extern "C" void app_main(void) {
  esp_err_t nvs = nvs_flash_init();
  if (nvs == ESP_ERR_NVS_NO_FREE_PAGES || nvs == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    nvs = nvs_flash_init();
  }
  if (nvs != ESP_OK) {
    std::printf("main: nvs init failed: %s\n", esp_err_to_name(nvs));
  }
  city::init();
#if CONFIG_MBEDTLS_HARDWARE_SHA && SOC_SHA_SUPPORT_DMA
  prewarmCryptoGdma();
#endif
  // Register the Kconfig-selected board implementation (board::Board).
#if CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD
  board::registerBoard(board::snowglobeBoardDescriptor());
#else
  board::registerBoard(board::snowglobeProdBoardDescriptor());
#endif
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_SNOW_ONLY
#if defined(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
  weather::registerProvider(weather_openmeteo::descriptor());
#endif
#endif
  // Each display mode / feature registers its own web portal module; the call
  // is compiled only when that mode was selected in Kconfig.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
  registerWeatherWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  registerTextWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
  registerTimedTextWebModule();
#endif
#if CONFIG_SNOWGLOBE_MODEL_DOG
  registerDogWebModule();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_FILES
  registerFilesWebModule();
#endif
  // Reserve the LCD strip DMA buffers from internal RAM before Wi-Fi, mDNS
  // and HTTP allocate their internal buffers (they fragment the heap and
  // PSRAM DMA for the panel underflows at 40 MHz QSPI).
  if (!board::prepareDisplayMemory(app::DRAW_CORES, app::STRIP_ROWS)) {
    std::printf("main: display strip buffers not reserved yet\n");
  }
  // Mount the littlefs resource partition (standee .sst models, text /
  // timed-text JSON scripts, web-managed files) after the internal DMA strip
  // buffers are reserved and before app::setup reads resources.
  storage::init();
  // Wi-Fi / provisioning / SNTP / weather only exist for the Weather and Time
  // features. With both off (snow-only or weather-disabled + no time) skip the
  // network stack entirely: no Wi-Fi init, netTask, mDNS or HTTP server.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER || CONFIG_SNOWGLOBE_FEATURE_TIME
  net::init();
#endif

  board::App a = {};
  a.drawCores = app::DRAW_CORES;
  a.stripRows = app::STRIP_ROWS;
  a.setup = [](int width, int height) {
    app::setup(width, height);
    const app::Hooks &h = app::hooks;
    hooks = {h.command, h.present, h.frameRect, h.beginStream, h.drawStream,
             h.netBusy};
  };
  a.update = [](float time, float dt, const board::Input &in) {
    const board::Pointer &p = in.pointer;
    app::Frame f{};
    f.time = time;
    f.dt = dt;
    f.pointer = app::Pointer{p.down, p.x, p.y, false};
    f.buttons = in.buttons;
    f.keys = in.keys;
    f.keyHeld = in.keyHeld;
    app::update(f);
  };
  a.draw = app::draw;
  a.imu = [](const board::ImuSample &s) {
    app::ImuSample sample{};
    sample.ax = s.ax;
    sample.ay = s.ay;
    sample.az = s.az;
    sample.gx = s.gx;
    sample.gy = s.gy;
    sample.gz = s.gz;
    sample.valid = s.valid;
    app::setImu(sample);
  };
  a.hooks = &hooks;
  a.noFrameYield = APP_CONFIG_NO_FRAME_YIELD;
  a.contextArenasInPsram = APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM;
  a.reservedBytes = APP_CONFIG_RESERVED_BYTES;
  a.reservedBlocks = APP_CONFIG_RESERVED_BLOCKS;
  board::run(a);
}
