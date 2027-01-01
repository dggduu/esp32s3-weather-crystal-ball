#ifndef APP_HPP
#define APP_HPP

// The application: everything that is drawn. This directory (app/) uses
// ShapoGFX and the C++ standard library only, so the same code runs on the
// board (main/, main/board/) and in the preview on the PC (host/).
//
// The frame is drawn in strips: a few rows at a time, each sent to the panel
// while the next one is drawn. draw() is therefore called several times per
// frame, each time for other rows; it draws the whole picture in screen
// coordinates and the clipping keeps what belongs to the strip.

#include <cstddef>
#include <cstdint>
#include <ctime>

#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx2d/strip_queue.hpp"

#include "config.hpp"  // DRAW_CORES, STRIP_ROWS: the choices that depend on the board
#include "weather.hpp"

namespace app {

struct Pointer {
  bool down;     // touched now
  int16_t x, y;  // in screen pixels, valid while down or hover
  bool hover;    // a mouse over the screen with no button down (the web
                 // build only; a touch panel never hovers)
};

// Bits of Frame::buttons. A board reports the ones it has (see its
// AGENTS.md); the others stay 0.
enum Button : uint16_t {
  BUTTON_UP = 1 << 0,
  BUTTON_DOWN = 1 << 1,
  BUTTON_LEFT = 1 << 2,
  BUTTON_RIGHT = 1 << 3,
  BUTTON_A = 1 << 4,
  BUTTON_B = 1 << 5,
  BUTTON_X = 1 << 6,
  BUTTON_Y = 1 << 7,
};

// Touch-key hold-timing events reported by boards (GPIO6 copper foil). Bit
// values must match board::KeyEvent. One-shot for the update() that consumes them.
enum Key : uint32_t {
  KEY_SINGLE = 1u << 0,  // reserved / unused
  KEY_LONG = 1u << 1,    // held 0.8 s: show HUD when HUD hidden
  KEY_SHORT = 1u << 2,   // released < 0.8 s: no-op hidden; next city in HUD
  KEY_LONG3S = 1u << 3,  // held 3.0 s: IMU recalibration (in HUD)
  KEY_RELEASE = 1u << 4, // touch released: resets HUD 6 s inactivity timer
};

struct Frame {
  float time;        // seconds since the start
  float dt;          // seconds since the previous update() (0 at the first)
  Pointer pointer;   // the touch panel, if the board has one
  uint16_t buttons;  // held now: a combination of Button
  uint32_t keys;     // Key bits for this frame (touch-key boards)
  bool keyHeld;      // TouchKey still pressed (for long-hold pickup detection)
};

// Once at start-up, for a screen of width x height pixels
void setup(int width, int height);

// Once per frame, before the strips of the frame are drawn
void update(const Frame &frame);

// Draw the screen rows [y, y + rows) into g. The context comes with its
// transform set so that the drawing calls take screen coordinates, with an
// arena for pushState(), and with its state otherwise as draw() left it
// last time on this core. The target holds the whole width of the screen
// unless hooks.frameRect asked for less: its first column is then screen
// column -g.transform().tx (the transform is a translation by that and -y).
void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core);

// Optional entry points. An application that wants one assigns it in
// setup(); what stays nullptr is not used. The three functions above are all
// most applications need.
struct Hooks {
  // A line of text for the application: typed on the serial console of the
  // board, given to the preview with -x and to the web page with ?x=. For
  // test and measurement parameters (hold a camera, choose a scene). Called
  // between frames, like update().
  void (*command)(const char *line);

  // With this set, update() builds the NEXT frame and may run while draw()
  // calls of the previous frame are still running on another core; present()
  // is then called once no draw() is running, and makes what update() built
  // the frame that draw() draws. An application that keeps its scene in two
  // copies gains the time of update() on boards with two cores. Without it
  // update() never overlaps draw().
  void (*present)();

  // The rectangle that can differ from the previous frame, columns
  // [left, right) of rows [top, bottom), which comes in as the whole screen.
  // A board that can send part of a frame draws and sends only that (some
  // send the whole width of those rows); others ignore it.
  void (*frameRect)(int &left, int &top, int &right, int &bottom);

  // Stream rendering (Graphics3D::beginStream()): instead of being asked
  // for strips by draw(), the renderer takes strips from the board's queue
  // itself. Boards whose panel is fed by a StripQueue call beginStream()
  // after update() and, when it returns true, drawStream() once on every
  // drawing core in place of the draw() calls of the frame; other platforms
  // (and a false return) use draw().
  bool (*beginStream)(shapoco::gfx2d::StripQueue &queue);
  void (*drawStream)(shapoco::gfx2d::Graphics2D &g, int core);

  // True while a blocking network operation (DNS/HTTP/geocoding) is running.
  // Boards can then draw on one core so the network task gets the other one
  // without freezing the animation.
  bool (*netBusy)();
};
inline Hooks hooks = {};

// Data the board's tasks feed in: weather cache (network) and the IMU.
// Each has one writer; the value is applied at the start of the next update().
struct ImuSample {
  float ax = 0, ay = 0, az = 1;  // accelerometer in g; x right, y down, z out of the screen
  float gx = 0, gy = 0, gz = 0;  // gyroscope, rad/s (gz turns the snow in the globe plane)
  bool valid = false;
};

// Battery state-of-charge estimate from the measured voltage: 1S Li-ion
// 3.3 V = 0 %, 4.2 V = 100 % (linear).
inline int batteryPercent(float volts) {
  const float p = (volts - 3.3f) / 0.9f * 100.0f;
  if (p <= 0.0f) return 0;
  if (p >= 100.0f) return 100;
  return (int)(p + 0.5f);
}

// Replace the weather shown by the globe (from a network feed). Until the
// first call the application simulates a gentle snowfall on its own.
void setWeather(const Weather &w);
// Select the swappable diorama model by id (house, dog, ...) or index.
// Returns false for an unknown model; the current model stays selected.
bool setModel(const char *nameOrId);
// Select the season (spring, summer, autumn, winter or next) with the same
// smooth transition as a tap/command. Returns false for an unknown name.
bool setSeason(const char *nameOrNext);
// Latest IMU sample. Tilt steers where the snow settles and a shake (large
// acceleration or a spike on the gyro) tosses it up.
void setImu(const ImuSample &s);

// Text overlay: plays the script from text_script.hpp / the web-configured
// script as a 2D floating layer over the 3D scene, one line at a time; a
// TouchKey short press (HUD hidden) starts playback.
void textPlay();
void textStop();
bool textPlaying();
int textCurrentLine();

// Trigger a named action on the active diorama model (dog: sit, spin, wag,
// bark, bow, shake, dance, stretch, jump, run, trot, ...). False if unknown.
bool dogAction(const char *name);
const char *dogModelName();
// Current display mode = active diorama model id ("house", "tree", "standee",
// "dog", ...). Web modules tagged with a mode are only shown in
// the portal while that mode is active.
const char *activeModeId();
int dogActionCount();
const char *dogActionName(int index);
// Active model image set (standee gallery): names shown in the web portal.
int activeModelImageCount();
int activeModelImageIndex();
const char *activeModelImageName(int index);

// Runtime resource selection (web portal / CLI): applied at the start of the
// next update() on the render task so the other drawing core never races.
enum class ResourceKind : uint8_t {
  Model = 0,     // compiled-in diorama model id (house / dog / tree / standee)
  Standee = 1,   // standee asset file name in /littlefs/standee (e.g. "01.sst")
  Text = 2,      // text resource id in /littlefs/text/<id>.json
  TimedText = 3, // timed text resource id in /littlefs/timed_text/<id>.json
};
bool requestResourceSelect(ResourceKind kind, const char *id);

}  // namespace app

// What the application may ask of the platform it runs on
namespace platform {

enum class Memory {
  FAST,   // the fastest RAM: renderer arenas, anything read every frame
  LARGE,  // where there is the most room (PSRAM on boards that have it,
          // slower): off-screen pictures, tables
};

// Memory for the lifetime of the program, 16-byte aligned; nullptr if it
// does not fit. Call from app::setup(), not per frame. A board without a
// second kind of memory gives the same for both.
void *alloc(size_t bytes, Memory kind);

// The local date and time; false while the clock has not been set (on the
// board: until main/ has set it, from the network or an RTC if there is
// one). Use this and
// not std::time(), so that the preview can show any moment (-c).
bool localTime(std::tm &out);

// Draws and shows a frame now, by calls of app::draw(): for a progress
// display from inside app::setup() when it takes seconds (a board shows
// nothing until setup() returns otherwise). Not for use after setup().
void drawFrame();

// Battery voltage in volts; false when the board has no battery sensing.
bool batteryVoltage(float &volts);

}  // namespace platform

#endif
