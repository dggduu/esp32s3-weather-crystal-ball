// Firmware bring-up order for the snowglobe application.
//
// Stage sequence matters:
//   1. NVS (Wi-Fi calibration, littlefs/esp-idf data) and the city table.
//   2. Hardware SHA GDMA prewarm while internal RAM is still plentiful.
//   3. Bind platform drivers (littlefs filesystem), register the selected
//      board (components/bsp/<board>/), weather provider and every compiled
//      mode/feature (generated registries).
//   4. Reserve the display strip DMA buffers in internal RAM before Wi-Fi,
//      mDNS and HTTP fragment the internal heap.
//   5. Mount the filesystem (models, scripts, web-uploaded files), then start
//      the network stack when a network feature is compiled in.
//   6. Hand the app callbacks to the board and never return into boot.

#include "boot.hpp"
#include "snow_log.hpp"

#include <cstdio>

#include "app.hpp"
#include "app_bridge.hpp"
#include "base_board.hpp"
#include "city_store.hpp"
#include "esp_log.h"
#include "features.hpp"
#include "registry.hpp"
#include "network.hpp"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "storage.hpp"
#include "web.hpp"
#include "littlefs_filesystem.hpp"
#include "platform/filesystem.hpp"
#include "weather_service.hpp"
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_SNOW_ONLY
#if defined(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
#include "weather_openmeteo.hpp"
#endif
#endif

namespace boot {
namespace {

void initNvs() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    err = nvs_flash_init();
  }
  if (err != ESP_OK) {
    SNOW_LOG("main: nvs init failed: %s\n", esp_err_to_name(err));
  }
}

// Board, weather provider and mode web modules: every one of them is compiled
// only when its Kconfig switch selected it.
void registerProviders() {
  platform::setFilesystem(&drivers::littlefsFilesystem());
  board::registerSelectedBoard();
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER && !CONFIG_SNOWGLOBE_SNOW_ONLY
#if defined(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
  weather::registerProvider(weather_openmeteo::descriptor());
#endif
#endif
  // Compiled modes/features register themselves through the generated
  // registries (main/features/registry.cpp): mode setup hooks first (model
  // descriptor, overlays), then web pages/routes/resource panels.
  app::features::registerModes();
  app::features::registerWebModules();
}

void initServices() {
  // Reserve the LCD strip DMA buffers from internal RAM before Wi-Fi, mDNS
  // and HTTP allocate their internal buffers (they fragment the heap and
  // PSRAM DMA for the panel underflows at 40 MHz QSPI).
  if (!board::prepareDisplayMemory(app::DRAW_CORES, app::STRIP_ROWS)) {
    SNOW_LOG("main: display strip buffers not reserved yet\n");
  }
  // Mount the littlefs resource partition (standee .sst models, text /
  // timed-text JSON scripts, web-managed files) after the internal DMA strip
  // buffers are reserved and before app::setup reads resources.
  storage::init();
  // The web portal filters mode-tagged modules by the active mode; let it ask
  // the application for that id without the portal knowing the app layer.
  web::setActiveModeProvider(app::activeModeId);
  // Wi-Fi / provisioning / SNTP / weather only exist for the Weather and Time
  // features. With both off (snow-only, or weather-disabled and no time) skip
  // the network stack entirely: no Wi-Fi init, netTask, mDNS or HTTP server.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER || CONFIG_SNOWGLOBE_FEATURE_TIME
  net::init();
#endif
}

}  // namespace

void start() {
#if CONFIG_SNOWGLOBE_SERIAL_LOGS_QUIET
  // Release builds: drop ESP_LOG output (libraries/hardware drivers included)
  // in addition to the compiled-out SNOW_LOG traces (see snow_log.hpp).
  esp_log_level_set("*", ESP_LOG_NONE);
#endif
  initNvs();
  city::init();
  prewarmCryptoGdma();
  registerProviders();
  initServices();
  runApp();
}

}  // namespace boot
