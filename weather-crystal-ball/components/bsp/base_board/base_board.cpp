// Board registry and system API façade. No hardware code lives here: every
// call is forwarded to the active BaseBoard implementation registered from
// components/bsp/<board>/. The base board class also owns the generic IMU
// device (bring-up, sample read).

#include "base_board.hpp"
#include "snow_log.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "board_config.h"
#include "imu_orientation.hpp"

namespace board {
namespace {

constexpr int kMaxBoards = 4;
BoardDescriptor g_descs[kMaxBoards] = {};
BaseBoard *g_instances[kMaxBoards] = {};
int g_count = 0;
int g_active = 0;

BaseBoard *ensureInstance(int index) {
  if (index < 0 || index >= g_count) return nullptr;
  if (!g_instances[index]) {
    g_instances[index] =
        g_descs[index].create ? g_descs[index].create() : nullptr;
  }
  return g_instances[index];
}

}  // namespace

bool registerBoard(const BoardDescriptor &desc) {
  if (!desc.id || !*desc.id || !desc.create) return false;
  for (int i = 0; i < g_count; i++) {
    if (!std::strcmp(g_descs[i].id, desc.id)) {
      g_descs[i] = desc;
      return true;
    }
  }
  if (g_count >= kMaxBoards) {
    SNOW_LOG("board: too many boards, '%s' ignored\n", desc.id);
    return false;
  }
  g_descs[g_count++] = desc;
  return true;
}

int boardCount() { return g_count; }

const BoardDescriptor *boardDescriptorAt(int index) {
  if (index < 0 || index >= g_count) return nullptr;
  return &g_descs[index];
}

BaseBoard *boardAt(int index) { return ensureInstance(index); }

BaseBoard *findBoard(const char *nameOrIndex) {
  if (!nameOrIndex || !*nameOrIndex) return nullptr;
  for (int i = 0; i < g_count; i++) {
    if (!std::strcmp(g_descs[i].id, nameOrIndex)) return ensureInstance(i);
  }
  char *end = nullptr;
  const long idx = std::strtol(nameOrIndex, &end, 10);
  if (end && *end == 0 && idx >= 0 && idx < g_count) {
    return ensureInstance((int)idx);
  }
  return nullptr;
}

BaseBoard *activeBoard() {
  if (g_count == 0) return nullptr;
  if (g_active < 0 || g_active >= g_count) g_active = 0;
  return ensureInstance(g_active);
}

bool selectBoard(int index) {
  if (index < 0 || index >= g_count) return false;
  g_active = index;
  return true;
}

bool prepareDisplayMemory(int drawCores, int stripRows) {
  BaseBoard *b = activeBoard();
  return b ? b->prepareDisplayMemory(drawCores, stripRows) : false;
}

void *alloc(size_t bytes, bool internal) {
  BaseBoard *b = activeBoard();
  return b ? b->alloc(bytes, internal) : nullptr;
}

void drawFrame() {
  BaseBoard *b = activeBoard();
  if (b) b->drawFrame();
}

void run(const App &app) {
  BaseBoard *b = activeBoard();
  if (!b) {
    SNOW_LOG("board: no board registered\n");
    for (;;) {
    }
  }
  b->run(app);
  __builtin_unreachable();
}

// --- IMU owned by the base board -------------------------------------------

imu::ImuDevice *BaseBoard::imu() { return imuReady_ ? &imu_ : nullptr; }

bool BaseBoard::readImu(imu::Sample &out) { return imu_.read(out); }

bool BaseBoard::bringUpImu() {
  imu::Config cfg{};
  // Installation orientation from the selected board's board_config.h
  // (BOARD_IMU_AXIS_X/Y/Z): sample = -R * raw, implemented by AxisMapping.
  cfg.axis = imu::axisMappingForOrientation(imu::kScreenOrientation);
  if (!imu::kScreenOrientation.valid) {
    SNOW_LOG("board: invalid BOARD_IMU_AXIS_* selection, using default "
                "+X/+Y/+Z\n");
  }
  SNOW_LOG(
      "board: IMU orientation axes (%d,%d,%d) signs (%+d,%+d,%+d) det %+d\n",
      (int)imu::kScreenOrientation.rawAxis[0] + 1,
      (int)imu::kScreenOrientation.rawAxis[1] + 1,
      (int)imu::kScreenOrientation.rawAxis[2] + 1,
      (int)imu::kScreenOrientation.sign[0],
      (int)imu::kScreenOrientation.sign[1],
      (int)imu::kScreenOrientation.sign[2],
      (int)imu::kScreenOrientation.det);
  if (!addImuDriver(imu_)) {
    SNOW_LOG("board: add IMU driver failed\n");
    return false;
  }
  if (!imu_.init(I2C_NUM_0, BOARD_IMU_SDA, BOARD_IMU_SCL, BOARD_IMU_I2C_HZ,
                 cfg)) {
    return false;
  }
  imuReady_ = true;
  return true;
}

// --- System IMU API ---------------------------------------------------------

imu::ImuDevice *imu() {
  BaseBoard *b = activeBoard();
  return b ? b->imu() : nullptr;
}

bool readImu(imu::Sample &out) {
  BaseBoard *b = activeBoard();
  return b ? b->readImu(out) : false;
}

bool batteryVoltage(float &volts) {
  BaseBoard *b = activeBoard();
  return b ? b->batteryVoltage(volts) : false;
}

}  // namespace board
