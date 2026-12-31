#ifndef APP_TEXT_SCENE_HPP
#define APP_TEXT_SCENE_HPP

// Text overlay drawn on top of the 3D snowglobe scene (a 2D floating layer,
// not a separate screen/mode): shows one line at a time from the effective
// text script (Kconfig-selected text resource or NVS override). A TouchKey
// click (KEY_SHORT, HUD hidden) starts / replays playback. Entrance and exit
// animations: typewriter, fade, rune decode (Klingon constructed glyphs from
// klingon_font.hpp replace the text for a while before/after decoding),
// ripple. Positions are 2D screen coordinates.

#include <cstdint>

#include "shapoco/gfx2d/font.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"
#include "text_types.hpp"

namespace app {

class TextScene {
 public:
  bool init(int width, int height);
  void update(float dt);
  void draw(shapoco::gfx2d::Graphics2D &g, int y, int rows, int core) const;

  void start();
  void stop();
  void reload();
  bool playing() const { return playing_; }
  int currentLine() const { return idx_; }
  int lineCount() const { return script_.count; }

  // One-line banner overlay (used by the timed-text feature over the globe).
  static void drawBanner(shapoco::gfx2d::Graphics2D &g, int y, int rows, int width,
                         const char *text, float elapsed, float duration);

 private:
  void prepareLine(int i);

  int width_ = 0, height_ = 0;
  TextScript script_;
  uint32_t rev_ = 0;
  bool playing_ = false;
  int idx_ = 0;
  float lineT_ = 0.0f;
  float time_ = 0.0f;
  uint32_t tick_ = 0;

  // Current line layout (prepared in update() on the app task).
  TextLineData cur_ = {};
  // One entry per UTF-8 code point: TEXT_MAX_BYTES (96) is the worst case
  // (a 96-byte ASCII line is 95 code points), so no line is silently cut.
  int codes_[TEXT_MAX_BYTES] = {};
  int xs_[TEXT_MAX_BYTES] = {};
  int cw_[TEXT_MAX_BYTES] = {};
  int n_ = 0;
  float lineX0_ = 0.0f, lineY0_ = 0.0f;
  shapoco::gfx2d::Font font_ = nullptr;
  // Klingon constructed-script font matching the chosen Sarasa size, and the
  // advance width of each Klingon letter A..Z for centering in a char cell.
  shapoco::gfx2d::Font klingonFont_ = nullptr;
  int kAdv_[26] = {};

  // Measuring context for glyph advances (never draws).
  shapoco::gfx2d::Graphics2D measure_ = {};
  void *measureArena_ = nullptr;
  bool measureReady_ = false;
};

}  // namespace app

#endif  // APP_TEXT_SCENE_HPP
