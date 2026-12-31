// Emotion/speech bubble drawn over the snow globe for the dog.
// The icons are hand-authored 16x16 pixel-art sprites (no anti-aliasing,
// integer pixel grid) so the bubble has a crisp retro game look.

#include "dog_bubble.hpp"

#include <cmath>
#include <cstring>

#include "sarasa_fonts.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float easeOutBack(float t) {
  t = clampf(t, 0.0f, 1.0f);
  const float c1 = 1.70158f, c3 = c1 + 1.0f;
  const float u = t - 1.0f;
  return 1.0f + c3 * u * u * u + c1 * u * u;
}
inline Color rgba(uint32_t rgb, int a) {
  return makeColor((int)((rgb >> 16) & 0xFF), (int)((rgb >> 8) & 0xFF), (int)(rgb & 0xFF),
                   a);
}

// --- Pixel-art icon sprites (16x16) ---------------------------------------
// Palette characters: '.' transparent, 'o' outline, 'a' main colour,
// 'b' shade, 'c' highlight.
constexpr int kIconSize = 16;

const char *const kIconHeart[kIconSize] = {
    "................",
    "...oooo..oooo...",
    "..oaaaao.oaaaao.",
    ".oacccaaaoaaaaao",
    ".oacccaaaaaaaaao",
    "oacccaaaaaaaaaao",
    "oacaaaaaaaaaaaao",
    "oaaaaaaaaaaaaaao",
    ".oaaaaaaaaaaaao.",
    "..oaaaaaaaaaao..",
    "...oaaaaaaaao...",
    "....oaaaaao.....",
    ".....oaaao......",
    "......oao.......",
    ".......o........",
    "................",
};

const char *const kIconNote[kIconSize] = {
    "................",
    "........ooo.....",
    ".......oaaaoo...",
    "......oaaaaao...",
    ".....oaaoaaaaao.",
    ".....oao.oaaaao.",
    ".....oao..ooo...",
    ".....oao........",
    ".....oao........",
    "....ooaoo.......",
    "...oaaaao.......",
    "..oacccao.......",
    "..oaccao........",
    "...oaao.........",
    "....oo..........",
    "................",
};

const char *const kIconExclaim[kIconSize] = {
    "................",
    "......oooo......",
    ".....oaaaao.....",
    ".....oaccco.....",
    ".....oaccco.....",
    ".....oaaaao.....",
    "......oaao......",
    "......oaao......",
    ".......oo.......",
    "......oooo......",
    ".....oaaaao.....",
    ".....oaccco.....",
    ".....oaaaao.....",
    "......oooo......",
    "................",
    "................",
};

const char *const kIconQuestion[kIconSize] = {
    "................",
    "....oooooo......",
    "...oaaaaaao.....",
    "..oaacccaaao....",
    "..oaaccaaaaao...",
    "..oaaaaaaaao....",
    "..ooaaaaaao.....",
    "...ooaaaao......",
    ".....oaao.......",
    ".....oaaao......",
    ".....ooooo......",
    ".....oaaao......",
    ".....oaccco.....",
    ".....oaaao......",
    ".....ooooo......",
    "................",
};

const char *const kIconZzz[kIconSize] = {
    "................",
    ".oooooooooo.....",
    ".oaaaaaaaao.....",
    ".oooooooao......",
    ".......oao......",
    "......oao.......",
    ".....oao........",
    "....oao.........",
    "...oao..........",
    "..oao......ooo..",
    "..oooooooo.oaao.",
    "..oaaaaaao.oao..",
    "..oooooooo.ooo..",
    "................",
    "................",
    "................",
};

const char *const kIconDrop[kIconSize] = {
    "................",
    ".......oo.......",
    "......oaao......",
    "......oaao......",
    ".....oaaaao.....",
    "....oaaaaaao....",
    "...oaacccaaao...",
    "..oaacccaaaaao..",
    "..oaaccaaaaaao..",
    "..oaaaaaaaaaao..",
    "..oaaaaaaaaabo..",
    "...oaaaaaaabo...",
    "....oaaaaabo....",
    ".....oaaabo.....",
    "......oooo......",
    "................",
};

const char *const kIconSparkle[kIconSize] = {
    "................",
    ".......oo.......",
    "......oaao......",
    "......oaao......",
    ".....oaaaao.....",
    "....oaaccaaao...",
    "...ooaccccaoo...",
    ".oaaaaccccaaaao.",
    "...ooaccccaoo...",
    "....oaaccaaao...",
    ".....oaaaao.....",
    "......oaao......",
    "......oaao......",
    ".......oo.......",
    "................",
    "................",
};

const char *const kIconSnow[kIconSize] = {
    "................",
    ".......oo.......",
    "...o...oo...o...",
    "...oo.oaao.oo...",
    "....ooaaaaoo....",
    ".....oaaaao.....",
    "..ooooaaaaoooo..",
    "..oaaaccccaaao..",
    "..ooooaaaaoooo..",
    ".....oaaaao.....",
    "....ooaaaaoo....",
    "...oo.oaao.oo...",
    "...o...oo...o...",
    ".......oo.......",
    "................",
    "................",
};

struct IconPalette {
  const char *const *rows;
  uint32_t outline, main, shade, light;
};

IconPalette iconPalette(uint8_t icon) {
  switch (icon) {
    case 1: return {kIconHeart, 0x7a1f33, 0xff4d6d, 0xd63a5a, 0xffb3c1};
    case 2: return {kIconNote, 0x164a34, 0x2f9e6e, 0x1f7a52, 0x9be8c4};
    case 3: return {kIconExclaim, 0x7a2a06, 0xe8590c, 0xc2410c, 0xffd8a8};
    case 4: return {kIconQuestion, 0x1c3f66, 0x3b82c4, 0x2563a0, 0xbfe0ff};
    case 5: return {kIconZzz, 0x2c3550, 0x5b6b9a, 0x43507a, 0xc9d6f2};
    case 6: return {kIconDrop, 0x123f63, 0x2f8fd0, 0x1f6fa8, 0xbfe9ff};
    case 7: return {kIconSparkle, 0x6e4e00, 0xd9a200, 0xb07d00, 0xfff3b0};
    case 8: return {kIconSnow, 0x1d4468, 0x4a90c8, 0x2f6f9e, 0xdff1ff};
    default: return {nullptr, 0x444444, 0x666666, 0x444444, 0x888888};
  }
}

// Pixel size on screen: each sprite cell becomes a 2x2 block so the 16x16
// grid reads as chunky 32x32 pixel art on the 360x360 panel.
constexpr int kIconCell = 2;
constexpr float kIconPx = (float)(kIconSize * kIconCell);

// Draw a 16x16 pixel-art icon centered at (cx, cy) with kIconCell x kIconCell
// blocks (crisp, integer-aligned, no anti-aliasing).
void drawPixelIcon(Graphics2D &g, uint8_t icon, float cx, float cy, int alpha) {
  const IconPalette pal = iconPalette(icon);
  if (!pal.rows) return;
  const int ox = (int)std::lround(cx) - (kIconSize * kIconCell) / 2;
  const int oy = (int)std::lround(cy) - (kIconSize * kIconCell) / 2;
  g.setAntialias(false);
  for (int r = 0; r < kIconSize; r++) {
    const char *row = pal.rows[r];
    if (!row) continue;
    for (int c = 0; c < kIconSize; c++) {
      const char ch = row[c];
      if (ch == '.' || ch == '\0') continue;
      uint32_t rgb = pal.main;
      if (ch == 'o') rgb = pal.outline;
      else if (ch == 'b') rgb = pal.shade;
      else if (ch == 'c') rgb = pal.light;
      g.fillRect(ox + c * kIconCell, oy + r * kIconCell, kIconCell, kIconCell,
                 rgba(rgb, alpha));
    }
  }
}

}  // namespace

void DogBubble::draw(Graphics2D &g, int y, int rows, float sx, float sy,
                     const ModelBubble &b) {
  if (!b.valid || b.icon == 0 || b.life <= 0.0f) return;
  const float age = clampf(b.age, 0.0f, b.life);
  float alpha = 1.0f;
  if (age < 0.12f) alpha = age / 0.12f;
  if (age > b.life - 0.35f) alpha = clampf((b.life - age) / 0.35f, 0.0f, 1.0f);
  if (alpha <= 0.02f) return;

  // Pop-in scale with a small overshoot, then settle at 1.
  const float pop = age < 0.22f ? (0.55f + 0.45f * easeOutBack(age / 0.22f)) : 1.0f;
  const float bob = std::sin(age * 4.2f) * 1.6f;

  // Measure optional caption.
  const bool hasText = b.text[0] != '\0';
  int textW = 0, textH = 0;
  if (hasText) {
    g.setFont(&fonts::Sarasa12);
    const TextMetrics m = g.textMetrics(b.text);
    textW = m.inkWidth;
    textH = m.inkHeight;
  }

  const float iconW = kIconPx;
  const float padX = 7.0f, padY = 5.0f, gap = 4.0f;
  const float contentW = iconW + (hasText ? gap + (float)textW : 0.0f);
  const float contentH = hasText ? (float)(textH > (int)kIconPx ? textH : (int)kIconPx)
                                 : kIconPx;
  float bw = (contentW + padX * 2.0f) * pop;
  float bh = (contentH + padY * 2.0f) * pop;
  if (bw < 40.0f * pop) bw = 40.0f * pop;
  if (bh < 40.0f * pop) bh = 40.0f * pop;

  // Bubble sits above the anchor; clamp its center inside the glass dome.
  float cx = sx;
  float cy = sy - 18.0f - bh * 0.5f + bob;
  const float dx = cx - 180.0f, dy = cy - 180.0f;
  const float dist = std::sqrt(dx * dx + dy * dy);
  const float maxR = 148.0f - bw * 0.5f;
  if (dist > maxR && dist > 0.001f) {
    cx = 180.0f + dx / dist * maxR;
    cy = 180.0f + dy / dist * maxR;
  }
  if (cx < bw * 0.5f + 4.0f) cx = bw * 0.5f + 4.0f;
  if (cx > 356.0f - bw * 0.5f) cx = 356.0f - bw * 0.5f;
  if (cy < bh * 0.5f + 4.0f) cy = bh * 0.5f + 4.0f;

  const int ix = (int)std::lround(cx - bw * 0.5f);
  const int iy = (int)std::lround(cy - bh * 0.5f);
  const int iw = (int)std::lround(bw);
  const int ih = (int)std::lround(bh);
  const float tailTipY = sy + bob * 0.4f;
  if (iy > y + rows || iy + ih + 12 < y) return;

  const int aMain = (int)(alpha * 255.0f);
  const int aShadow = (int)(alpha * 70.0f);
  const Color white = rgba(0xffffff, (int)(aMain * 0.96f));
  const Color outline = rgba(0x1f2738, aMain);
  const Color shadow = rgba(0x0a1020, aShadow);

  g.setBlendMode(BlendMode::ALPHA);
  g.setAntialias(true);
  g.setOpacity(255);
  g.clearTextEffects();

  // Drop shadow.
  g.fillRoundRect(ix + 1, iy + 2, iw, ih, (int)(ih * 0.42f), shadow);

  // Tail pointing down toward the dog's head.
  const float tailBaseY = (float)(iy + ih) - 1.0f;
  const float tailHalf = 5.0f * pop;
  const float tipX = clampf(sx, cx - bw * 0.28f, cx + bw * 0.28f);
  const float tipY = tailBaseY + clampf(tailTipY - tailBaseY, 4.0f, 11.0f) * pop;
  g.fillTriangle(tipX - tailHalf - 1.5f, tailBaseY, tipX + tailHalf + 1.5f, tailBaseY,
                 tipX, tipY + 1.5f, outline);
  g.fillTriangle(tipX - tailHalf, tailBaseY - 2.0f, tipX + tailHalf, tailBaseY - 2.0f,
                 tipX, tipY - 1.0f, white);

  // Rounded body: outline ring + white fill.
  const int radius = (int)(ih * 0.42f);
  g.fillRoundRect(ix - 2, iy - 2, iw + 4, ih + 4, radius + 2, outline);
  g.fillRoundRect(ix, iy, iw, ih, radius, white);
  g.fillRoundRect(ix + 3, iy + 2, iw - 6, 4, 2, rgba(0xffffff, (int)(aMain * 0.55f)));

  // Pixel-art icon + caption, centered inside the bubble.
  const float startX = cx - contentW * pop * 0.5f;
  const float iconCx = startX + iconW * pop * 0.5f;
  drawPixelIcon(g, b.icon, iconCx, cy, aMain);
  if (hasText) {
    g.setFont(&fonts::Sarasa12);
    g.setTextColor(rgba(0x1f2738, aMain));
    const TextMetrics m = g.textMetrics(b.text);
    const float tx = startX + (iconW + gap) * pop;
    const int px = (int)std::lround(tx - (float)m.inkX);
    const int py = (int)std::lround(cy - 0.5f * (float)m.inkHeight - (float)m.inkY);
    g.drawString(px, py, b.text);
  }
  g.setOpacity(255);
  g.setAntialias(false);
}

}  // namespace app
