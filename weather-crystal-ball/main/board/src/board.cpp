// Board registry and system API façade. No hardware code lives here: every
// call is forwarded to the active Board implementation registered from
// main/boards/<name>/.

#include "board.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace board {
namespace {

constexpr int kMaxBoards = 4;
BoardDescriptor g_descs[kMaxBoards] = {};
Board *g_instances[kMaxBoards] = {};
int g_count = 0;
int g_active = 0;

Board *ensureInstance(int index) {
  if (index < 0 || index >= g_count) return nullptr;
  if (!g_instances[index]) {
    g_instances[index] = g_descs[index].create ? g_descs[index].create() : nullptr;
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
    std::printf("board: too many boards, '%s' ignored\n", desc.id);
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

Board *boardAt(int index) { return ensureInstance(index); }

Board *findBoard(const char *nameOrIndex) {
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

Board *activeBoard() {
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
  Board *b = activeBoard();
  return b ? b->prepareDisplayMemory(drawCores, stripRows) : false;
}

void *alloc(size_t bytes, bool internal) {
  Board *b = activeBoard();
  return b ? b->alloc(bytes, internal) : nullptr;
}

void drawFrame() {
  Board *b = activeBoard();
  if (b) b->drawFrame();
}

void run(const App &app) {
  Board *b = activeBoard();
  if (!b) {
    std::printf("board: no board registered\n");
    for (;;) {
    }
  }
  b->run(app);
  __builtin_unreachable();
}

imu::ImuDevice *imu() {
  Board *b = activeBoard();
  return b ? b->imu() : nullptr;
}

bool readImu(imu::Sample &out) {
  Board *b = activeBoard();
  return b ? b->readImu(out) : false;
}

bool batteryVoltage(float &volts) {
  Board *b = activeBoard();
  return b ? b->batteryVoltage(volts) : false;
}

}  // namespace board
