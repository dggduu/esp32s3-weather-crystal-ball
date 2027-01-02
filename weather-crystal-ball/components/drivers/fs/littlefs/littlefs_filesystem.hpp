#ifndef LITTLEFS_FILESYSTEM_HPP
#define LITTLEFS_FILESYSTEM_HPP

// littlefs implementation of platform::Filesystem (ESP-IDF VFS backend).

#include "platform/filesystem.hpp"

namespace drivers {

class LittlefsFilesystem final : public platform::Filesystem {
 public:
  bool init() override;
  bool mounted() const override;
  size_t totalBytes() const override;
  size_t usedBytes() const override;

  uint32_t revision() const override;
  void notifyChanged() override;

  bool pathOf(const char *rel, char *out, size_t cap) const override;
  bool exists(const char *rel) override;
  bool isDir(const char *rel) override;
  bool statPath(const char *rel, bool *isDir, uint32_t *size,
                uint32_t *mtime) override;

  bool readFile(const char *rel, void *buf, size_t cap,
                size_t *outLen) override;
  bool readText(const char *rel, char *buf, size_t cap,
                size_t *outLen) override;
  bool writeFile(const char *rel, const void *data, size_t len) override;
  bool makeDir(const char *rel) override;
  bool removePath(const char *rel) override;
  bool renamePath(const char *from, const char *to) override;

  int listDir(const char *rel, platform::FsEntry *out, int maxOut) override;
  int listFiles(const char *relDir, const char *suffix,
                char names[][platform::kMaxName], int maxNames) override;

  bool getSelection(const char *key, char *out, size_t cap,
                    const char *def) override;
  bool setSelection(const char *key, const char *value) override;
};

platform::Filesystem &littlefsFilesystem();

}  // namespace drivers

#endif  // LITTLEFS_FILESYSTEM_HPP
