#ifndef PLATFORM_FILESYSTEM_HPP
#define PLATFORM_FILESYSTEM_HPP

// Portable filesystem driver interface (base class).
//
// A concrete backend (drivers/fs/littlefs) implements this class. The
// application-layer storage service (main/services/storage) uses the active
// instance through platform::filesystem(), so application code never sees
// littlefs/ESP-IDF APIs.

#include <cstddef>
#include <cstdint>

namespace platform {

constexpr int kMaxName = 64;

struct FsEntry {
  char name[kMaxName] = {};
  bool isDir = false;
  uint32_t size = 0;
  uint32_t mtime = 0;
};

class Filesystem {
 public:
  virtual ~Filesystem() = default;

  virtual bool init() = 0;
  virtual bool mounted() const = 0;
  virtual size_t totalBytes() const = 0;
  virtual size_t usedBytes() const = 0;

  virtual uint32_t revision() const = 0;
  virtual void notifyChanged() = 0;

  virtual bool pathOf(const char *rel, char *out, size_t cap) const = 0;
  virtual bool exists(const char *rel) = 0;
  virtual bool isDir(const char *rel) = 0;
  virtual bool statPath(const char *rel, bool *isDir, uint32_t *size,
                        uint32_t *mtime) = 0;

  virtual bool readFile(const char *rel, void *buf, size_t cap,
                        size_t *outLen) = 0;
  virtual bool readText(const char *rel, char *buf, size_t cap,
                        size_t *outLen) = 0;
  virtual bool writeFile(const char *rel, const void *data, size_t len) = 0;
  virtual bool makeDir(const char *rel) = 0;
  virtual bool removePath(const char *rel) = 0;
  virtual bool renamePath(const char *from, const char *to) = 0;

  virtual int listDir(const char *rel, FsEntry *out, int maxOut) = 0;
  virtual int listFiles(const char *relDir, const char *suffix,
                        char names[][kMaxName], int maxNames) = 0;

  virtual bool getSelection(const char *key, char *out, size_t cap,
                            const char *def) = 0;
  virtual bool setSelection(const char *key, const char *value) = 0;
};

// Active filesystem implementation, installed by boot (composition root).
Filesystem *filesystem();
void setFilesystem(Filesystem *fs);

}  // namespace platform

#endif  // PLATFORM_FILESYSTEM_HPP
