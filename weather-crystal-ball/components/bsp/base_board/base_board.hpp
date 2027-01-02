#ifndef BASE_BOARD_HPP
#define BASE_BOARD_HPP

// Base board (BSP) API: the only interface upper layers see hardware through.
//
// Every board lives in its own folder under components/bsp/<board>/ with a
// board_config.h (pins, panel geometry, key tuning). The boards component
// owns all hardware: the display driver (components/drivers/display/st77916/), the key
// and touch-key backend (components/drivers/key/esp32_touch/), the IMU device and each
// board's sensor driver, plus battery sensing.
//
// Two layers:
//   board::BaseBoard (this header)  THE standard API every board implements:
//                                   display size, memory reservation, frame
//                                   loop, IMU device, battery voltage.
//                                   BaseBoard itself owns the IMU device: a
//                                   concrete board only supplies its sensor
//                                   driver through addImuDriver().
//   board::BspBoard                 shared runtime for the ST77916 + TouchKey
//                                   board family (bsp_board.*): display strip
//                                   pipeline, frame loop, key gestures, IMU
//                                   sampling task, backlight and standby. A new
//                                   board of that family only overrides
//                                   id/title, addImuDriver() and optional
//                                   batteryVoltage().
//
// Kconfig selects which board folder is compiled; its registerSelectedBoard()
// registers the descriptor, and activeBoard() returns the instance.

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

// Standard key events reported by the board's key hardware (e.g. copper foil
// TouchKey, see components/drivers/key/esp32_touch); upper layers only see these bits.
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
  uint32_t keys;         // KeyEvent bit mask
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

// Abstract base board. One concrete subclass per board folder. The IMU
// device belongs to the base board: it is owned here, probed on init through
// the board's sensor driver, and exposed through imu()/readImu().
class BaseBoard {
 public:
  virtual ~BaseBoard() = default;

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

  // IMU device mounted on this board (nullptr until bringUpImu() succeeded).
  // The device is generic (imu::ImuDevice); the concrete sensor driver is
  // added by the board through addImuDriver(). Upper layers only use these.
  imu::ImuDevice *imu();
  bool readImu(imu::Sample &out);

  // Battery voltage in volts; false when the board has no battery sensing
  // (or the ADC is not ready).
  virtual bool batteryVoltage(float &volts) = 0;

 protected:
  // The IMU sensor soldered on this board (e.g. imu::mpu6050_driver()).
  virtual bool addImuDriver(imu::ImuDevice &dev) = 0;

  // Initialise the IMU device: install I2C using the selected board's
  // BOARD_IMU_* pins, register the board's driver, apply the mounting
  // orientation (BOARD_IMU_AXIS_*) and probe the chip.
  bool bringUpImu();

  imu::ImuDevice imu_;
  bool imuReady_ = false;
};

using BoardFactory = BaseBoard *(*)();

struct BoardDescriptor {
  const char *id;
  const char *title;
  BoardFactory create;
};

// --- Board registry (same pattern as models / weather providers) -----------
bool registerBoard(const BoardDescriptor &desc);
int boardCount();
const BoardDescriptor *boardDescriptorAt(int index);
BaseBoard *boardAt(int index);
BaseBoard *findBoard(const char *nameOrIndex);

// The active board instance (the first registered board when none was
// selected explicitly). Created lazily from its descriptor.
BaseBoard *activeBoard();
bool selectBoard(int index);

// Defined by the Kconfig-selected board folder (components/bsp/<board>/):
// registers that board's descriptor. Boot calls this once before anything
// else.
void registerSelectedBoard();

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

#endif  // BASE_BOARD_HPP
