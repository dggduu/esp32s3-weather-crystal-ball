// board::App callbacks -> app::* glue.
//
// The app core (main/app) only knows app::Frame / app::ImuSample and its
// app::Hooks table; the board layer (components/bsp) only knows board::Input /
// board::Hooks. This file converts between the two so neither side includes
// the other's types.

#include "app_bridge.hpp"

#include <cstddef>

#include "app.hpp"
#include "base_board.hpp"

#ifndef APP_CONFIG_NO_FRAME_YIELD
#define APP_CONFIG_NO_FRAME_YIELD 0
#endif
// The 2D context only overlays text/logo on strips, so it can live in PSRAM;
// internal RAM stays free for the renderer arenas.
#ifndef APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM
#define APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM 1
#endif
#ifndef APP_CONFIG_RESERVED_BYTES
#define APP_CONFIG_RESERVED_BYTES 0
#endif
#ifndef APP_CONFIG_RESERVED_BLOCKS
#define APP_CONFIG_RESERVED_BLOCKS 0
#endif

namespace boot {
namespace {

// app::hooks converted to board::Hooks once app::setup() has assigned it.
board::Hooks g_boardHooks = {};

void onSetup(int width, int height) {
  app::setup(width, height);
  const app::Hooks &h = app::hooks;
  g_boardHooks = {h.command, h.present, h.frameRect, h.beginStream,
                  h.drawStream, h.netBusy};
}

void onUpdate(float time, float dt, const board::Input &in) {
  const board::Pointer &p = in.pointer;
  app::Frame f{};
  f.time = time;
  f.dt = dt;
  f.pointer = app::Pointer{p.down, p.x, p.y, false};
  f.buttons = in.buttons;
  f.keys = in.keys;
  f.keyHeld = in.keyHeld;
  app::update(f);
}

void onDraw(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core) {
  app::draw(g, y, rows, core);
}

void onImu(const board::ImuSample &s) {
  app::ImuSample sample{};
  sample.ax = s.ax;
  sample.ay = s.ay;
  sample.az = s.az;
  sample.gx = s.gx;
  sample.gy = s.gy;
  sample.gz = s.gz;
  sample.valid = s.valid;
  app::setImu(sample);
}

}  // namespace

void runApp() {
  board::App a = {};
  a.drawCores = app::DRAW_CORES;
  a.stripRows = app::STRIP_ROWS;
  a.setup = onSetup;
  a.update = onUpdate;
  a.draw = onDraw;
  a.imu = onImu;
  a.hooks = &g_boardHooks;
  a.noFrameYield = APP_CONFIG_NO_FRAME_YIELD;
  a.contextArenasInPsram = APP_CONFIG_CONTEXT_ARENAS_IN_PSRAM;
  a.reservedBytes = APP_CONFIG_RESERVED_BYTES;
  a.reservedBlocks = APP_CONFIG_RESERVED_BLOCKS;
  board::run(a);
}

}  // namespace boot
