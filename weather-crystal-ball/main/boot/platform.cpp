// platform::* services: what the application may ask of the platform it runs
// on. Every call is forwarded to the active board (components/bsp/) so the app stays
// independent of the board hardware.

#include <cstdint>
#include <ctime>

#include "app.hpp"
#include "base_board.hpp"
#include "boot.hpp"
#include "sdkconfig.h"
#include "soc/soc_caps.h"
#if CONFIG_MBEDTLS_HARDWARE_SHA
#include "sha/sha_core.h"
#endif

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

namespace boot {

// Pre-allocate the shared crypto GDMA channels that the hardware SHA engine
// uses during TLS handshakes. Their driver objects are allocated from internal
// RAM (CONFIG_GDMA_OBJ_DRAM_SAFE) and cached forever by crypto_shared_gdma;
// doing the first allocation at boot, while internal RAM is plentiful, avoids
// the first HTTPS weather handshake failing with "no mem for group(0)" /
// "no DMA channel available" once display/Wi-Fi/httpd have taken most of it.
void prewarmCryptoGdma() {
#if CONFIG_MBEDTLS_HARDWARE_SHA && SOC_SHA_SUPPORT_DMA
  static uint8_t data[320] = {};  // internal DRAM, > SHA_DMA_MODE_THRESHOLD (256)
  uint8_t digest[32] = {};
  esp_sha_acquire_hardware();
  esp_sha_set_mode(SHA2_256);
  if (esp_sha_dma(SHA2_256, data, sizeof(data), nullptr, 0, true) == 0) {
    esp_sha_read_digest_state(SHA2_256, digest);
  }
  esp_sha_release_hardware();
#endif
}

}  // namespace boot
