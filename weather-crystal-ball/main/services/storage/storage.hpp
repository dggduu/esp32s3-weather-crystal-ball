#ifndef APP_STORAGE_HPP
#define APP_STORAGE_HPP

// Application-layer storage API (resource files on the device).
//
// Application code (models, scripts, web uploads, config selection) uses this
// namespace only. The concrete filesystem (littlefs on ESP32-S3) sits behind
// platform::Filesystem in the driver layer and is bound in boot.

#include <cstddef>
#include <cstdint>

#include "platform/filesystem.hpp"

namespace storage {

using Entry = platform::FsEntry;
constexpr int kMaxName = platform::kMaxName;

bool init();
bool mounted();
size_t totalBytes();
size_t usedBytes();

uint32_t revision();
void notifyChanged();

bool pathOf(const char *rel, char *out, size_t cap);
bool exists(const char *rel);
bool isDir(const char *rel);
bool statPath(const char *rel, bool *isDir, uint32_t *size, uint32_t *mtime);

bool readFile(const char *rel, void *buf, size_t cap, size_t *outLen);
bool readText(const char *rel, char *buf, size_t cap, size_t *outLen);
bool writeFile(const char *rel, const void *data, size_t len);
bool makeDir(const char *rel);
bool removePath(const char *rel);
bool renamePath(const char *from, const char *to);

int listDir(const char *rel, Entry *out, int maxOut);
int listFiles(const char *relDir, const char *suffix, char names[][kMaxName],
              int maxNames);

bool getSelection(const char *key, char *out, size_t cap,
                  const char *def = nullptr);
bool setSelection(const char *key, const char *value);

}  // namespace storage

#endif  // APP_STORAGE_HPP
