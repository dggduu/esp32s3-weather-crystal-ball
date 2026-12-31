#ifndef APP_TEXT_TYPES_HPP
#define APP_TEXT_TYPES_HPP

// Shared data model for the text display mode and the timed-text feature.

#include <cstdint>

namespace app {

enum class TextAnim : uint8_t {
  Typewriter = 0,  // 逐字显示
  Fade = 1,        // 透明渐显
  RuneDecode = 2,  // 架空文字解码（Klingon 字体替换，klingon_font.hpp）
  Ripple = 3,      // 水波浮起、慢慢消失
  Count = 4,
};

enum class TextPos : uint8_t {
  Top = 0,
  Upper = 1,
  Center = 2,
  Lower = 3,
  Bottom = 4,
  Custom = 5,  // use x / y as the center in 360x360 screen pixels
};

constexpr int TEXT_MAX_LINES = 16;
constexpr int TEXT_MAX_BYTES = 96;

struct TextLineData {
  char text[TEXT_MAX_BYTES] = {};
  uint16_t durationMs = 4000;         // whole time the line is on screen
  TextAnim inAnim = TextAnim::Fade;   // entrance animation
  TextAnim outAnim = TextAnim::Fade;  // exit animation
  TextPos pos = TextPos::Center;      // vertical / custom position
  int16_t x = 180, y = 180;           // center for TextPos::Custom (pixels)
  uint8_t font = 0;                   // 0 auto, 1 Sarasa12, 2 Sarasa21, 3 Sarasa27
  uint32_t color = 0xFFFFFF;          // 0xRRGGBB, 0 -> white
  bool shadow = true;                 // draw a dark drop shadow behind the glyphs
};

struct TextScript {
  int count = 0;
  TextLineData lines[TEXT_MAX_LINES] = {};
};

const char *textAnimName(TextAnim a);
bool parseTextAnim(const char *name, TextAnim &out);
const char *textPosName(TextPos p);
bool parseTextPos(const char *name, TextPos &out);

}  // namespace app

#endif  // APP_TEXT_TYPES_HPP
