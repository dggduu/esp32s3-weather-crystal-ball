#include "littlefs_filesystem.hpp"

#include "platform/filesystem.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_err.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace {
using platform::FsEntry;
using platform::kMaxName;

const char *TAG = "LITTLEFS";
constexpr const char *kRoot = "/littlefs";
constexpr const char *kPartition = "littlefs";
constexpr const char *kSelectionFile = "/config/selection.conf";

bool g_mounted = false;
std::atomic<uint32_t> g_revision{1};
SemaphoreHandle_t g_lock = nullptr;

void lock() {
  if (g_lock) xSemaphoreTake(g_lock, portMAX_DELAY);
}
void unlock() {
  if (g_lock) xSemaphoreGive(g_lock);
}

bool endsWithNoCase(const char *s, const char *suffix) {
  if (!s || !suffix) return false;
  const size_t n = std::strlen(s), m = std::strlen(suffix);
  if (m > n) return false;
  const char *a = s + n - m;
  for (size_t i = 0; i < m; i++) {
    char ca = a[i], cb = suffix[i];
    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
    if (ca != cb) return false;
  }
  return true;
}

int compareEntries(const void *a, const void *b) {
  const FsEntry *ea = (const FsEntry *)a;
  const FsEntry *eb = (const FsEntry *)b;
  if (ea->isDir != eb->isDir) return ea->isDir ? -1 : 1;
  return std::strcmp(ea->name, eb->name);
}

}  // namespace

namespace drivers {

bool LittlefsFilesystem::init() {
  if (g_mounted) return true;
  if (!g_lock) g_lock = xSemaphoreCreateMutex();
  esp_vfs_littlefs_conf_t conf = {};
  conf.base_path = kRoot;
  conf.partition_label = kPartition;
  conf.format_if_mount_failed = true;
  conf.dont_mount = false;
  conf.grow_on_mount = true;
  const esp_err_t err = esp_vfs_littlefs_register(&conf);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "littlefs mount failed (%s); resources unavailable",
             esp_err_to_name(err));
    return false;
  }
  g_mounted = true;
  makeDir("/text");
  makeDir("/timed_text");
  makeDir("/standee");
  makeDir("/model");
  makeDir("/config");
  size_t total = 0, used = 0;
  esp_littlefs_info(kPartition, &total, &used);
  ESP_LOGI(TAG, "littlefs mounted at %s: %u/%u bytes used",
           kRoot, (unsigned)used, (unsigned)total);
  return true;
}

bool LittlefsFilesystem::mounted() const { return g_mounted; }

size_t LittlefsFilesystem::totalBytes() const {
  size_t total = 0, used = 0;
  if (g_mounted) esp_littlefs_info(kPartition, &total, &used);
  return total;
}

size_t LittlefsFilesystem::usedBytes() const {
  size_t total = 0, used = 0;
  if (g_mounted) esp_littlefs_info(kPartition, &total, &used);
  return used;
}

uint32_t LittlefsFilesystem::revision() const { return g_revision.load(std::memory_order_relaxed); }
void LittlefsFilesystem::notifyChanged() { g_revision.fetch_add(1, std::memory_order_relaxed); }

bool LittlefsFilesystem::pathOf(const char *rel, char *out, size_t cap) const {
  if (!out || cap < sizeof(kRoot) + 2) return false;
  if (!rel) rel = "/";
  while (*rel == '/') rel++;
  // Normalize: reject "..", "." segments are skipped, reject control chars.
  char norm[160];
  size_t n = 0;
  const char *p = rel;
  while (*p) {
    const char *seg = p;
    while (*p && *p != '/') {
      const unsigned char c = (unsigned char)*p;
      if (c < 0x20 || c == '\\') return false;
      p++;
    }
    const size_t len = (size_t)(p - seg);
    if (len > 0) {
      if (len == 1 && seg[0] == '.') {
        // skip
      } else if (len == 2 && seg[0] == '.' && seg[1] == '.') {
        return false;
      } else {
        if (n + len + 2 >= sizeof(norm)) return false;
        if (n) norm[n++] = '/';
        std::memcpy(norm + n, seg, len);
        n += len;
      }
    }
    while (*p == '/') p++;
  }
  norm[n] = 0;
  if (n == 0) {
    std::snprintf(out, cap, "%s", kRoot);
  } else {
    std::snprintf(out, cap, "%s/%s", kRoot, norm);
  }
  return true;
}

bool LittlefsFilesystem::statPath(const char *rel, bool *isDir, uint32_t *size, uint32_t *mtime) {
  if (!g_mounted) return false;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return false;
  struct stat st = {};
  if (stat(full, &st) != 0) return false;
  if (isDir) *isDir = S_ISDIR(st.st_mode);
  if (size) *size = (uint32_t)st.st_size;
  if (mtime) *mtime = (uint32_t)st.st_mtime;
  return true;
}

bool LittlefsFilesystem::exists(const char *rel) { return statPath(rel, nullptr, nullptr, nullptr); }

bool LittlefsFilesystem::isDir(const char *rel) {
  bool dir = false;
  return statPath(rel, &dir, nullptr, nullptr) && dir;
}

bool LittlefsFilesystem::readFile(const char *rel, void *buf, size_t cap, size_t *outLen) {
  if (outLen) *outLen = 0;
  if (!g_mounted || !buf) return false;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return false;
  FILE *f = std::fopen(full, "rb");
  if (!f) return false;
  std::fseek(f, 0, SEEK_END);
  const long size = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (size < 0) {
    std::fclose(f);
    return false;
  }
  if (outLen) *outLen = (size_t)size;
  if ((size_t)size > cap) {
    std::fclose(f);
    return false;
  }
  const size_t got = std::fread(buf, 1, (size_t)size, f);
  std::fclose(f);
  return got == (size_t)size;
}

bool LittlefsFilesystem::readText(const char *rel, char *buf, size_t cap, size_t *outLen) {
  if (outLen) *outLen = 0;
  if (!buf || cap == 0) return false;
  buf[0] = 0;
  size_t len = 0;
  if (!readFile(rel, buf, cap - 1, &len)) return false;
  buf[len] = 0;
  if (outLen) *outLen = len;
  return true;
}

bool LittlefsFilesystem::makeDir(const char *rel) {
  if (!g_mounted) return false;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return false;
  // Create each path component in turn.
  const size_t rootLen = std::strlen(kRoot);
  for (size_t i = rootLen + 1; full[i]; i++) {
    if (full[i] != '/') continue;
    full[i] = 0;
    mkdir(full, 0775);
    full[i] = '/';
  }
  if (mkdir(full, 0775) != 0) {
    bool dir = false;
    if (!statPath(rel, &dir, nullptr, nullptr) || !dir) return false;
  }
  return true;
}

bool LittlefsFilesystem::writeFile(const char *rel, const void *data, size_t len) {
  if (!g_mounted) return false;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return false;
  FILE *f = std::fopen(full, "wb");
  if (!f) return false;
  const size_t wrote = len ? std::fwrite(data, 1, len, f) : 0;
  const bool ok = std::fclose(f) == 0 && wrote == len;
  if (ok) g_revision.fetch_add(1, std::memory_order_relaxed);
  return ok;
}

bool LittlefsFilesystem::removePath(const char *rel) {
  if (!g_mounted) return false;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return false;
  if (std::strcmp(full, kRoot) == 0) return false;
  bool dir = false;
  if (!statPath(rel, &dir, nullptr, nullptr)) return false;
  const int rc = dir ? rmdir(full) : unlink(full);
  if (rc != 0) return false;
  g_revision.fetch_add(1, std::memory_order_relaxed);
  return true;
}

bool LittlefsFilesystem::renamePath(const char *from, const char *to) {
  if (!g_mounted) return false;
  char a[256], b[256];
  if (!pathOf(from, a, sizeof(a)) || !pathOf(to, b, sizeof(b))) return false;
  // littlefs does not overwrite an existing destination on rename.
  struct stat st = {};
  if (stat(b, &st) == 0 && !S_ISDIR(st.st_mode)) unlink(b);
  if (std::rename(a, b) != 0) return false;
  g_revision.fetch_add(1, std::memory_order_relaxed);
  return true;
}

int LittlefsFilesystem::listDir(const char *rel, FsEntry *out, int maxOut) {
  if (!g_mounted || !out || maxOut <= 0) return -1;
  char full[256];
  if (!pathOf(rel, full, sizeof(full))) return -1;
  DIR *d = opendir(full);
  if (!d) return -1;
  // Heap, not stack: Entry is ~72 bytes and this runs on the 16 KB httpd task
  // stack (handleResourcesGet already holds ~4 KB of arrays there).
  constexpr int kMaxEntries = 48;
  FsEntry *tmp = (FsEntry *)std::malloc(sizeof(FsEntry) * kMaxEntries);
  if (!tmp) {
    closedir(d);
    return -1;
  }
  int n = 0;
  const char *base = rel;
  while (const struct dirent *de = readdir(d)) {
    if (!std::strcmp(de->d_name, ".") || !std::strcmp(de->d_name, "..")) continue;
    if (n >= kMaxEntries) break;
    FsEntry &e = tmp[n];
    std::snprintf(e.name, sizeof(e.name), "%s", de->d_name);
    char child[192];
    std::snprintf(child, sizeof(child), "%s/%s", base, de->d_name);
    e.isDir = false;
    e.size = 0;
    e.mtime = 0;
    statPath(child, &e.isDir, &e.size, &e.mtime);
    n++;
  }
  closedir(d);
  std::qsort(tmp, (size_t)n, sizeof(FsEntry), compareEntries);
  int count = n < maxOut ? n : maxOut;
  for (int i = 0; i < count; i++) out[i] = tmp[i];
  std::free(tmp);
  return count;
}

bool LittlefsFilesystem::getSelection(const char *key, char *out, size_t cap, const char *def) {
  if (out && cap) {
    if (def) std::snprintf(out, cap, "%s", def);
    else out[0] = 0;
  }
  if (!key || !out || cap == 0) return false;
  char buf[1024];
  size_t len = 0;
  if (!readText(kSelectionFile, buf, sizeof(buf), &len)) return false;
  const size_t klen = std::strlen(key);
  char *p = buf;
  while (*p) {
    char *line = p;
    while (*p && *p != '\n' && *p != '\r') p++;
    if (*p) *p++ = 0;
    if (std::strncmp(line, key, klen) == 0 && line[klen] == '=') {
      std::snprintf(out, cap, "%s", line + klen + 1);
      return true;
    }
  }
  return false;
}

bool LittlefsFilesystem::setSelection(const char *key, const char *value) {
  if (!key || !*key || !g_mounted) return false;
  lock();
  char buf[1024];
  size_t len = 0;
  if (!readText(kSelectionFile, buf, sizeof(buf), &len)) buf[0] = 0;
  char lines[16][128];
  int lineCount = 0;
  const size_t klen = std::strlen(key);
  char *p = buf;
  bool replaced = false;
  while (*p && lineCount < 15) {
    char *line = p;
    while (*p && *p != '\n' && *p != '\r') p++;
    if (*p) *p++ = 0;
    while (*p == '\n' || *p == '\r') p++;
    if (!*line) continue;
    if (std::strncmp(line, key, klen) == 0 && line[klen] == '=') {
      std::snprintf(lines[lineCount], sizeof(lines[0]), "%s=%s", key,
                    value ? value : "");
      replaced = true;
    } else {
      std::snprintf(lines[lineCount], sizeof(lines[0]), "%s", line);
    }
    lineCount++;
  }
  if (!replaced && lineCount < 15) {
    std::snprintf(lines[lineCount++], sizeof(lines[0]), "%s=%s", key,
                  value ? value : "");
  }
  char out[1024];
  size_t used = 0;
  out[0] = 0;
  for (int i = 0; i < lineCount; i++) {
    const int w = std::snprintf(out + used, sizeof(out) - used, "%s\n", lines[i]);
    if (w < 0 || (size_t)w >= sizeof(out) - used) break;
    used += (size_t)w;
  }
  char full[256];
  bool ok = false;
  if (pathOf(kSelectionFile, full, sizeof(full))) {
    FILE *f = std::fopen(full, "wb");
    if (f) {
      const size_t wrote = used ? std::fwrite(out, 1, used, f) : 0;
      ok = std::fclose(f) == 0 && wrote == used;
    }
  }
  unlock();
  return ok;
}

int LittlefsFilesystem::listFiles(const char *relDir, const char *suffix, char names[][kMaxName],
              int maxNames) {
  if (!names || maxNames <= 0) return 0;
  FsEntry entries[48];
  const int n = listDir(relDir, entries, 48);
  int count = 0;
  for (int i = 0; i < n && count < maxNames; i++) {
    if (entries[i].isDir) continue;
    if (suffix && !endsWithNoCase(entries[i].name, suffix)) continue;
    std::snprintf(names[count], kMaxName, "%s", entries[i].name);
    count++;
  }
  return count;
}

}  // namespace drivers

namespace drivers {
platform::Filesystem &littlefsFilesystem() {
  static LittlefsFilesystem fs;
  return fs;
}
}  // namespace drivers
