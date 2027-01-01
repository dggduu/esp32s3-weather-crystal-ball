#ifndef BOARD_HPP
#define BOARD_HPP

// Board API for system components (the "board" abstraction).
//
// A concrete board lives in its own folder under main/boards/<name>/, derives
// from board::Board, implements the hardware-specific pieces (display, input,
// memory, IMU device) and exports a BoardDescriptor. Kconfig selects which
// board descriptor is compiled in and registered in app_main().
//
// System components (app, network, platform glue) only talk to this API:
//   board::prepareDisplayMemory(...)   reserve display DMA buffers early
//   board::alloc(bytes, internal)      board memory (internal RAM / PSRAM)
//   board::drawFrame()                 synchronous frame (during app::setup)
//   board::run(app)                    start the frame loop
//   board::imu() / board::readImu(s)   IMU device mounted on the active board
//
// IMU is a generic device (main/imu): each board owns an imu::ImuDevice,
// registers the sensor driver that is soldered on that board (e.g. MPU6050)
// and exposes it through Board::imu(); upper layers never touch the chip
// driver directly.

#include <cstddef>
#include <cstdint>

#include "imu_device.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx2d/strip_queue.hpp"

namespace board {

struct Pointer {
  bool down;     // touch pressed (boards with a touch panel)
  int16_t x, y;  // screen pixels
};

// Touch-key gesture bits (e.g. copper foil on GPIO6, see components/touchkey).
enum KeyEvent : uint32_t {
  KEY_NONE = 0,
  KEY_SINGLE = 1u << 0,    // reserved / unused by app
  KEY_LONG = 1u << 1,      // held 0.8 s (open HUD when hidden)
  KEY_SHORT = 1u << 2,     // released after < 0.8 s hold
  KEY_LONG3S = 1u << 3,    // held 3.0 s (IMU recalibrate in HUD)
  KEY_RELEASE = 1u << 4,   // touch released (any duration)
};

// Input state for one frame.
struct Input {
  Pointer pointer;
  uint16_t buttons;
  uint32_t keys;    // KeyEvent bit mask
  bool keyHeld = false;  // TouchKey currently held down
};

// IMU sample passed to App::imu (accel g / gyro rad/s).
struct ImuSample {
  float ax, ay, az;
  float gx, gy, gz;
  float temperature_c;
  bool valid;
};

// Optional application entry points (mirrors app::Hooks).
struct Hooks {
  void (*command)(const char *line);
  void (*present)();
  void (*frameRect)(int &left, int &top, int &right, int &bottom);
  bool (*beginStream)(shapoco::gfx2d::StripQueue &queue);
  void (*drawStream)(shapoco::gfx2d::Graphics2D &g, int core);
  bool (*netBusy)();
};

struct App {
  int drawCores;  // 1 or 2
  int stripRows;  // rows per strip
  void (*setup)(int width, int height);
  void (*update)(float time, float dt, const Input &input);
  void (*draw)(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core);
  void (*imu)(const ImuSample &sample);  // optional: periodic IMU sample
  const Hooks *hooks;

  bool noFrameYield;
  bool contextArenasInPsram;
  size_t reservedBytes;
  int reservedBlocks;
};

// Abstract board. One concrete subclass per board folder.
class Board {
 public:
  virtual ~Board() = default;

  virtual const char *id() const = 0;
  virtual const char *title() const = 0;

  // Screen geometry in pixels.
  virtual int width() const = 0;
  virtual int height() const = 0;

  // Reserve display DMA buffers before Wi-Fi/HTTP allocate internal RAM.
  virtual bool prepareDisplayMemory(int drawCores, int stripRows) = 0;

  // Lifetime memory: internal=true prefers internal RAM, else PSRAM.
  virtual void *alloc(size_t bytes, bool internal) = 0;

  // Synchronous full-frame draw (only inside App::setup()).
  virtual void drawFrame() = 0;

  // Start the display / input / frame loop. Does not return.
  virtual void run(const App &app) = 0;

  // IMU device mounted on this board (nullptr when the board has none).
  // The device is generic (imu::ImuDevice); the concrete sensor driver is
  // registered by the board. Upper layers use this to read samples.
  virtual imu::ImuDevice *imu() = 0;
  virtual bool readImu(imu::Sample &out) = 0;

  // Battery voltage in volts; false when the board has no battery sensing
  // (or the ADC is not ready).
  virtual bool batteryVoltage(float &volts) = 0;
};

using BoardFactory = Board *(*)();

struct BoardDescriptor {
  const char *id;
  const char *title;
  BoardFactory create;
};

// --- Board registry (same pattern as models / weather providers) -----------
bool registerBoard(const BoardDescriptor &desc);
int boardCount();
const BoardDescriptor *boardDescriptorAt(int index);
Board *boardAt(int index);
Board *findBoard(const char *nameOrIndex);

// The active board instance (the first registered board when none was
// selected explicitly). Created lazily from its descriptor.
Board *activeBoard();
bool selectBoard(int index);

// --- System API (delegates to activeBoard()) --------------------------------
bool prepareDisplayMemory(int drawCores, int stripRows);
void *alloc(size_t bytes, bool internal);
void drawFrame();
[[noreturn]] void run(const App &app);

// IMU device mounted on the active board (nullptr when unavailable).
imu::ImuDevice *imu();
bool readImu(imu::Sample &out);

// Battery voltage in volts (false when the active board has no battery).
bool batteryVoltage(float &volts);

}  // namespace board

#endif  // BOARD_HPP
