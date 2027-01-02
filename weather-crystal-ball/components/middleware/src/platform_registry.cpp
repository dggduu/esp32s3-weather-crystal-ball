// Active platform driver instances, installed by the composition root (boot).

#include "platform/display_driver.hpp"
#include "platform/filesystem.hpp"
#include "platform/key_driver.hpp"

namespace platform {
namespace {
Filesystem *g_fs = nullptr;
DisplayDriver *g_display = nullptr;
KeyDriver *g_key = nullptr;
}  // namespace

Filesystem *filesystem() { return g_fs; }
void setFilesystem(Filesystem *fs) { g_fs = fs; }

DisplayDriver *display() { return g_display; }
void setDisplay(DisplayDriver *drv) { g_display = drv; }

KeyDriver *keyDriver() { return g_key; }
void setKeyDriver(KeyDriver *drv) { g_key = drv; }

}  // namespace platform
