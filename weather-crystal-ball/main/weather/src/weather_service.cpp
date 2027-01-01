#include "weather_service.hpp"

#include <cstring>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace weather {

namespace {

constexpr int kMaxProviders = 4;
ProviderDescriptor g_providers[kMaxProviders] = {};
Provider *g_instances[kMaxProviders] = {};
int g_providerCount = 0;

struct CacheEntry {
  bool used = false;
  char cityId[16] = {};
  Report report = {};
};

CacheEntry g_cache[MAX_CACHE_ENTRIES];
portMUX_TYPE g_cacheMux = portMUX_INITIALIZER_UNLOCKED;
uint32_t g_cacheRevision = 0;

bool copyId(char *dst, size_t dstSize, const char *src) {
  if (!dst || dstSize == 0 || !src) return false;
  size_t n = std::strlen(src);
  if (n >= dstSize) n = dstSize - 1;
  std::memcpy(dst, src, n);
  dst[n] = 0;
  return n > 0;
}

}  // namespace

bool registerProvider(const ProviderDescriptor &desc) {
  if (!desc.name || !*desc.name || !desc.create) return false;
  for (int i = 0; i < g_providerCount; i++) {
    if (!std::strcmp(g_providers[i].name, desc.name)) return false;
  }
  if (g_providerCount >= kMaxProviders) return false;
  g_providers[g_providerCount++] = desc;
  return true;
}

int providerCount() { return g_providerCount; }

const ProviderDescriptor *providerAt(int index) {
  if (index < 0 || index >= g_providerCount) return nullptr;
  return &g_providers[index];
}

const Provider *findProvider(const char *name) {
  if (!name) return nullptr;
  for (int i = 0; i < g_providerCount; i++) {
    if (std::strcmp(g_providers[i].name, name)) continue;
    if (!g_instances[i]) g_instances[i] = g_providers[i].create();
    return g_instances[i];
  }
  return nullptr;
}

const Provider *activeProvider() {
  if (g_providerCount <= 0) return nullptr;
  if (!g_instances[0]) g_instances[0] = g_providers[0].create();
  return g_instances[0];
}

const char *activeProviderName() {
  if (g_providerCount <= 0 || !g_providers[0].name) return "none";
  return g_providers[0].name;
}

bool cachePut(const char *cityId, const Report &report) {
  if (!cityId || !*cityId) return false;
  taskENTER_CRITICAL(&g_cacheMux);
  int slot = -1;
  for (int i = 0; i < MAX_CACHE_ENTRIES; i++) {
    if (g_cache[i].used && !std::strcmp(g_cache[i].cityId, cityId)) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    for (int i = 0; i < MAX_CACHE_ENTRIES; i++) {
      if (!g_cache[i].used) {
        slot = i;
        break;
      }
    }
  }
  if (slot >= 0) {
    g_cache[slot].used = true;
    copyId(g_cache[slot].cityId, sizeof(g_cache[slot].cityId), cityId);
    g_cache[slot].report = report;
    g_cacheRevision++;
  }
  taskEXIT_CRITICAL(&g_cacheMux);
  return slot >= 0;
}

bool cacheGet(const char *cityId, Report &out) {
  if (!cityId || !*cityId) return false;
  bool ok = false;
  taskENTER_CRITICAL(&g_cacheMux);
  for (int i = 0; i < MAX_CACHE_ENTRIES; i++) {
    if (g_cache[i].used && !std::strcmp(g_cache[i].cityId, cityId)) {
      out = g_cache[i].report;
      ok = true;
      break;
    }
  }
  taskEXIT_CRITICAL(&g_cacheMux);
  return ok;
}

uint32_t cacheRevision() {
  taskENTER_CRITICAL(&g_cacheMux);
  const uint32_t r = g_cacheRevision;
  taskEXIT_CRITICAL(&g_cacheMux);
  return r;
}

int cacheCount() {
  int n = 0;
  taskENTER_CRITICAL(&g_cacheMux);
  for (int i = 0; i < MAX_CACHE_ENTRIES; i++) n += g_cache[i].used ? 1 : 0;
  taskEXIT_CRITICAL(&g_cacheMux);
  return n;
}

bool cacheAt(int index, char *outCityId, size_t outCityIdSize, Report &out) {
  if (!outCityId || outCityIdSize == 0) return false;
  bool ok = false;
  taskENTER_CRITICAL(&g_cacheMux);
  int n = 0;
  for (int i = 0; i < MAX_CACHE_ENTRIES; i++) {
    if (!g_cache[i].used) continue;
    if (n++ == index) {
      copyId(outCityId, outCityIdSize, g_cache[i].cityId);
      out = g_cache[i].report;
      ok = true;
      break;
    }
  }
  taskEXIT_CRITICAL(&g_cacheMux);
  return ok;
}

}  // namespace weather
