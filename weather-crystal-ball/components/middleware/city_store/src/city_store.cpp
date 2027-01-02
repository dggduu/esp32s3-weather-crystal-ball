#include "city_store.hpp"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace city {

namespace {

constexpr uint32_t kMagic = 0x43495459u;  // "CITY"
constexpr uint32_t kVersion = 2;          // v2: UTF-8 names, Chinese defaults
constexpr uint32_t kVersionOld = 1;
constexpr const char *kNamespace = "cities";
constexpr const char *kKey = "state";

struct Persisted {
  uint32_t magic = kMagic;
  uint32_t version = kVersion;
  uint32_t count = 0;
  uint32_t selected = 0;
  uint32_t nextId = 1;
  City cities[MAX_CITIES] = {};
};

Persisted g_state;
SemaphoreHandle_t g_mux = nullptr;
uint32_t g_revision = 0;
bool g_ready = false;

void lock() {
  if (g_mux) xSemaphoreTake(g_mux, portMAX_DELAY);
}
void unlock() {
  if (g_mux) xSemaphoreGive(g_mux);
}

void setError(char *err, size_t errSize, const char *msg) {
  if (err && errSize) {
    std::snprintf(err, errSize, "%s", msg);
  }
}

bool nameTakenLocked(const char *name, const char *exceptId) {
  for (int i = 0; i < (int)g_state.count; i++) {
    if (exceptId && !std::strcmp(g_state.cities[i].id, exceptId)) continue;
    if (!strcasecmp(g_state.cities[i].name, name)) return true;
  }
  return false;
}

int findIndexLocked(const char *id) {
  if (!id) return -1;
  for (int i = 0; i < (int)g_state.count; i++) {
    if (!std::strcmp(g_state.cities[i].id, id)) return i;
  }
  return -1;
}

bool validCoords(float lat, float lon) {
  return std::isfinite(lat) && std::isfinite(lon) && lat >= -90.0f &&
         lat <= 90.0f && lon >= -180.0f && lon <= 180.0f;
}

bool validUtf8Name(const char *name, size_t n) {
  for (size_t i = 0; i < n;) {
    const unsigned char c = (unsigned char)name[i];
    uint32_t cp = 0;
    size_t len = 0;
    if (c < 0x80) {
      cp = c;
      len = 1;
    } else if (c >= 0xC2 && c <= 0xDF) {
      cp = c & 0x1F;
      len = 2;
    } else if (c >= 0xE0 && c <= 0xEF) {
      cp = c & 0x0F;
      len = 3;
    } else if (c >= 0xF0 && c <= 0xF4) {
      cp = c & 0x07;
      len = 4;
    } else {
      return false;
    }
    if (i + len > n) return false;
    for (size_t k = 1; k < len; k++) {
      const unsigned char cc = (unsigned char)name[i + k];
      if ((cc & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    if ((len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
        cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
      return false;
    }
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) return false;
    i += len;
  }
  return true;
}

bool validateName(const char *name, char *err, size_t errSize) {
  if (!name || !*name) {
    setError(err, errSize, "请输入城市名称");
    return false;
  }
  const size_t n = std::strlen(name);
  if (n >= CITY_NAME_MAX) {
    setError(err, errSize, "城市名称过长（最多约 13 个汉字）");
    return false;
  }
  if (!validUtf8Name(name, n)) {
    setError(err, errSize, "城市名称包含无效字符");
    return false;
  }
  return true;
}

bool saveLocked() {
  nvs_handle_t h = 0;
  esp_err_t err = nvs_open(kNamespace, NVS_READWRITE, &h);
  if (err != ESP_OK) return false;
  err = nvs_set_blob(h, kKey, &g_state, sizeof(g_state));
  if (err == ESP_OK) err = nvs_commit(h);
  nvs_close(h);
  return err == ESP_OK;
}

void loadDefaultsLocked() {
  g_state = Persisted{};
  struct Def {
    const char *name;
    float lat, lon;
  };
  static const Def kDefaults[] = {
      {"北京", 39.9075f, 116.39723f},
      {"上海", 31.22222f, 121.45806f},
      {"成都", 30.66667f, 104.06667f},
      {"哈尔滨", 45.75f, 126.65f},
  };
  g_state.count = 0;
  for (const auto &d : kDefaults) {
    if (g_state.count >= MAX_CITIES) break;
    City &c = g_state.cities[g_state.count];
    std::snprintf(c.id, sizeof(c.id), "%u", (unsigned)(g_state.count + 1));
    std::snprintf(c.name, sizeof(c.name), "%s", d.name);
    c.latitude = d.lat;
    c.longitude = d.lon;
    g_state.count++;
  }
  g_state.selected = 0;
  g_state.nextId = g_state.count + 1;
}

void migrateV1Locked() {
  struct OldDef {
    const char *oldName;
    const char *newName;
  };
  static const OldDef kOldDefaults[] = {
      {"BEIJING", "北京"},
      {"SHANGHAI", "上海"},
      {"CHENGDU", "成都"},
      {"HARBIN", "哈尔滨"},
  };
  for (uint32_t i = 0; i < g_state.count; i++) {
    City &c = g_state.cities[i];
    bool matched = false;
    for (const auto &d : kOldDefaults) {
      if (strcasecmp(c.name, d.oldName) == 0) {
        std::snprintf(c.name, sizeof(c.name), "%s", d.newName);
        matched = true;
        break;
      }
    }
    if (!matched && !validUtf8Name(c.name, std::strlen(c.name))) {
      std::snprintf(c.name, sizeof(c.name), "城市%s", c.id);
    }
  }
}

bool loadLocked(bool &migrated) {
  migrated = false;
  nvs_handle_t h = 0;
  if (nvs_open(kNamespace, NVS_READONLY, &h) != ESP_OK) return false;
  Persisted tmp{};
  size_t len = sizeof(tmp);
  const esp_err_t err = nvs_get_blob(h, kKey, &tmp, &len);
  nvs_close(h);
  if (err != ESP_OK || len != sizeof(tmp) || tmp.magic != kMagic ||
      (tmp.version != kVersion && tmp.version != kVersionOld) ||
      tmp.count == 0 || tmp.count > MAX_CITIES) {
    return false;
  }
  if (tmp.selected >= tmp.count) tmp.selected = 0;
  for (uint32_t i = 0; i < tmp.count; i++) {
    tmp.cities[i].name[CITY_NAME_MAX - 1] = 0;
    tmp.cities[i].id[sizeof(tmp.cities[i].id) - 1] = 0;
  }
  g_state = tmp;
  if (g_state.version == kVersionOld) {
    migrateV1Locked();
    g_state.version = kVersion;
    migrated = true;
  }
  return true;
}

void fillSnapshotLocked(Snapshot &out) {
  out.count = (int)g_state.count;
  out.selected = (int)g_state.selected;
  for (int i = 0; i < (int)g_state.count; i++) out.cities[i] = g_state.cities[i];
  if (g_state.count > 0) {
    std::snprintf(out.selectedId, sizeof(out.selectedId), "%s",
                  g_state.cities[g_state.selected].id);
  } else {
    out.selectedId[0] = 0;
  }
}

}  // namespace

bool init() {
  if (g_ready) return true;
  if (!g_mux) g_mux = xSemaphoreCreateMutex();
  if (!g_mux) return false;
  lock();
  bool migrated = false;
  if (!loadLocked(migrated)) {
    loadDefaultsLocked();
    saveLocked();
  } else if (migrated) {
    saveLocked();
  }
  g_revision++;
  g_ready = true;
  unlock();
  return g_ready;
}

void snapshot(Snapshot &out) {
  out = Snapshot{};
  lock();
  fillSnapshotLocked(out);
  unlock();
}

uint32_t revision() {
  lock();
  const uint32_t r = g_revision;
  unlock();
  return r;
}

bool find(const char *id, City &out) {
  lock();
  const int i = findIndexLocked(id);
  if (i >= 0) out = g_state.cities[i];
  unlock();
  return i >= 0;
}

bool getSelected(City &out) {
  lock();
  const bool ok = g_state.count > 0;
  if (ok) out = g_state.cities[g_state.selected];
  unlock();
  return ok;
}

bool select(const char *id) {
  lock();
  const int i = findIndexLocked(id);
  bool changed = false;
  if (i >= 0 && i != (int)g_state.selected) {
    g_state.selected = (uint32_t)i;
    saveLocked();
    changed = true;
  }
  const bool ok = i >= 0;
  if (ok && changed) g_revision++;
  unlock();
  return ok;
}

bool add(const char *name, float latitude, float longitude, City &out,
         char *err, size_t errSize) {
  if (!validateName(name, err, errSize)) return false;
  if (!validCoords(latitude, longitude)) {
    setError(err, errSize, "纬度或经度超出有效范围");
    return false;
  }
  lock();
  if (g_state.count >= MAX_CITIES) {
    setError(err, errSize, "最多只能保存 8 个城市");
    unlock();
    return false;
  }
  if (nameTakenLocked(name, nullptr)) {
    setError(err, errSize, "已存在同名城市");
    unlock();
    return false;
  }
  City c{};
  const uint32_t nextId = g_state.nextId;
  std::snprintf(c.id, sizeof(c.id), "%u", (unsigned)g_state.nextId++);
  std::snprintf(c.name, sizeof(c.name), "%s", name);
  c.latitude = latitude;
  c.longitude = longitude;
  g_state.cities[g_state.count++] = c;
  if (!saveLocked()) {
    g_state.count--;
    g_state.nextId = nextId;
    setError(err, errSize, "保存城市失败，请稍后重试");
    unlock();
    return false;
  }
  g_revision++;
  out = c;
  unlock();
  return true;
}

bool update(const char *id, const char *name, float latitude, float longitude,
            char *err, size_t errSize) {
  if (!validateName(name, err, errSize)) return false;
  if (!validCoords(latitude, longitude)) {
    setError(err, errSize, "纬度或经度超出有效范围");
    return false;
  }
  lock();
  const int i = findIndexLocked(id);
  if (i < 0) {
    setError(err, errSize, "未找到该城市");
    unlock();
    return false;
  }
  if (nameTakenLocked(name, id)) {
    setError(err, errSize, "已存在同名城市");
    unlock();
    return false;
  }
  const City old = g_state.cities[i];
  std::snprintf(g_state.cities[i].name, CITY_NAME_MAX, "%s", name);
  g_state.cities[i].latitude = latitude;
  g_state.cities[i].longitude = longitude;
  if (!saveLocked()) {
    g_state.cities[i] = old;
    setError(err, errSize, "保存城市失败，请稍后重试");
    unlock();
    return false;
  }
  g_revision++;
  unlock();
  return true;
}

bool remove(const char *id, char *err, size_t errSize) {
  lock();
  const int i = findIndexLocked(id);
  if (i < 0) {
    setError(err, errSize, "未找到该城市");
    unlock();
    return false;
  }
  if (g_state.count <= 1) {
    setError(err, errSize, "至少需要保留一个城市");
    unlock();
    return false;
  }
  // Work on a copy so a failed NVS save leaves the in-RAM list untouched
  // (same rollback guarantee as update()).
  Persisted backup = g_state;
  const bool wasSelected = ((uint32_t)i == g_state.selected);
  for (uint32_t k = (uint32_t)i; k + 1 < g_state.count; k++) {
    g_state.cities[k] = g_state.cities[k + 1];
  }
  g_state.count--;
  if (wasSelected) {
    g_state.selected = (uint32_t)i < g_state.count ? (uint32_t)i : g_state.count - 1;
  } else if ((uint32_t)i < g_state.selected) {
    g_state.selected--;
  }
  if (g_state.selected >= g_state.count) g_state.selected = g_state.count - 1;
  if (!saveLocked()) {
    g_state = backup;
    setError(err, errSize, "保存城市失败，请稍后重试");
    unlock();
    return false;
  }
  g_revision++;
  unlock();
  return true;
}

}  // namespace city
