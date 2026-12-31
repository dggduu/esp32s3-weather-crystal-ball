#ifndef APP_STORAGE_HPP
#define APP_STORAGE_HPP

// LittleFS resource storage (partition "littlefs", mounted at /littlefs).
//
// Layout:
//   /littlefs/text/<id>.json          text overlay scripts
//   /littlefs/timed_text/<id>.json    timed text defaults
//   /littlefs/standee/<name>.sst      standee model assets (one image each)
//   /littlefs/config/selection.conf   active resource selection (key=value)
//   ...                               any other file uploaded from the web
//
// All paths passed to this module are relative to the littlefs root and start
// with "/" (e.g. "/standee/default.sst"); ".." components are rejected.

#include <cstddef>
#include <cstdint>

namespace storage {

constexpr const char *kRoot = "/littlefs";
constexpr int kMaxName = 64;

struct Entry {
  char name[kMaxName] = {};
  bool isDir = false;
  uint32_t size = 0;
  uint32_t mtime = 0;
};

// Mount the littlefs partition and make sure the standard directories exist.
// Safe to call once at boot; returns false when the partition cannot mount.
bool init();
bool mounted();

size_t totalBytes();
size_t usedBytes();

// Monotonic revision counter bumped whenever a file is created / written /
// removed. Consumers (standee model, text scene) poll it to reload.
uint32_t revision();
void notifyChanged();

// Convert a relative resource path ("/text/default.json") into the VFS path
// ("/littlefs/text/default.json"). Rejects "..", control chars and too-long
// paths. A null or empty path means the littlefs root ("/").
bool pathOf(const char *rel, char *out, size_t cap);

bool exists(const char *rel);
bool isDir(const char *rel);
bool statPath(const char *rel, bool *isDir, uint32_t *size, uint32_t *mtime);

// Read a whole file. Fails when the file is larger than cap (outLen still
// receives the real file size). Returns true on success.
bool readFile(const char *rel, void *buf, size_t cap, size_t *outLen);
bool readText(const char *rel, char *buf, size_t cap, size_t *outLen);

// Write (create / overwrite) a file and bump the revision.
bool writeFile(const char *rel, const void *data, size_t len);
// Create directory and any missing parents.
bool makeDir(const char *rel);
// Remove a file or an empty directory and bump the revision.
bool removePath(const char *rel);
// Rename / move (overwrites destination) and bump the revision.
bool renamePath(const char *from, const char *to);

// List a directory (non-recursive, sorted: directories first, then names).
// Returns the number of entries written (up to maxOut), or -1 on error.
int listDir(const char *rel, Entry *out, int maxOut);

// Resource selection stored in /config/selection.conf. Keys used:
//   model, standee, text, timed_text
// setSelection does NOT bump the storage revision (selection changes are
// applied explicitly by the caller).
bool getSelection(const char *key, char *out, size_t cap, const char *def = nullptr);
bool setSelection(const char *key, const char *value);

// Collect file names (without directory prefix) in /<kind> matching a suffix
// (case-insensitive, e.g. ".sst" / ".json"), sorted. Returns count.
int listFiles(const char *relDir, const char *suffix, char names[][kMaxName],
              int maxNames);

}  // namespace storage

#endif  // APP_STORAGE_HPP
