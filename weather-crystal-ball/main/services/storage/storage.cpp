// Application storage service: forwards to the platform filesystem driver.
#include "storage.hpp"

namespace storage {
namespace {
platform::Filesystem *fs() { return platform::filesystem(); }
}  // namespace

bool init() { return fs() && fs()->init(); }
bool mounted() { return fs() && fs()->mounted(); }
size_t totalBytes() { return fs() ? fs()->totalBytes() : 0; }
size_t usedBytes() { return fs() ? fs()->usedBytes() : 0; }

uint32_t revision() { return fs() ? fs()->revision() : 0; }
void notifyChanged() {
  if (fs()) fs()->notifyChanged();
}

bool pathOf(const char *rel, char *out, size_t cap) {
  return fs() && fs()->pathOf(rel, out, cap);
}
bool exists(const char *rel) { return fs() && fs()->exists(rel); }
bool isDir(const char *rel) { return fs() && fs()->isDir(rel); }
bool statPath(const char *rel, bool *isDir, uint32_t *size, uint32_t *mtime) {
  return fs() && fs()->statPath(rel, isDir, size, mtime);
}

bool readFile(const char *rel, void *buf, size_t cap, size_t *outLen) {
  return fs() && fs()->readFile(rel, buf, cap, outLen);
}
bool readText(const char *rel, char *buf, size_t cap, size_t *outLen) {
  return fs() && fs()->readText(rel, buf, cap, outLen);
}
bool writeFile(const char *rel, const void *data, size_t len) {
  return fs() && fs()->writeFile(rel, data, len);
}
bool makeDir(const char *rel) { return fs() && fs()->makeDir(rel); }
bool removePath(const char *rel) { return fs() && fs()->removePath(rel); }
bool renamePath(const char *from, const char *to) {
  return fs() && fs()->renamePath(from, to);
}

int listDir(const char *rel, Entry *out, int maxOut) {
  return fs() ? fs()->listDir(rel, out, maxOut) : -1;
}
int listFiles(const char *relDir, const char *suffix, char names[][kMaxName],
              int maxNames) {
  return fs() ? fs()->listFiles(relDir, suffix, names, maxNames) : 0;
}

bool getSelection(const char *key, char *out, size_t cap, const char *def) {
  return fs() && fs()->getSelection(key, out, cap, def);
}
bool setSelection(const char *key, const char *value) {
  return fs() && fs()->setSelection(key, value);
}

}  // namespace storage
