#include "text_scene.hpp"

#include <cmath>
#include <cstring>

#include "app.hpp"
#include "klingon_font.hpp"
#include "sarasa_fonts.hpp"
#include "shapoco/gfx2d/font.hpp"
#include "text_store.hpp"

namespace app {

namespace {

namespace g2 = shapoco::gfx2d;
constexpr float kPi = 3.14159265358979f;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float ease(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

int utf8Next(const char *&p) {
  const unsigned char c = (unsigned char)*p;
  if (!c) return 0;
  if (c < 0x80) {
    p += 1;
    return c;
  }
  if ((c & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
    const int cp = ((c & 0x1F) << 6) | (p[1] & 0x3F);
    p += 2;
    return cp;
  }
  if ((c & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
    const int cp = ((c & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    p += 3;
    return cp;
  }
  if ((c & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
      (p[3] & 0xC0) == 0x80) {
    const int cp = ((c & 0x07) << 18) | ((p[1] & 0x3F) << 12) |
                   ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
    p += 4;
    return cp;
  }
  p += 1;
  return '?';
}

int decodeUtf8(const char *s, int *out, int maxOut) {
  int n = 0;
  const char *p = s ? s : "";
  while (*p && n < maxOut) {
    const int cp = utf8Next(p);
    if (cp) out[n++] = cp;
  }
  return n;
}

int advanceOf(g2::Graphics2D &g, int code) {
  const g2::TextMetrics m = g.charMetrics(code);
  return m.width;
}

}  // namespace

bool TextScene::init(int width, int height) {
  width_ = width;
  height_ = height;
  const size_t bytes = g2::Graphics2D::arenaBytes(4096);
  measureArena_ = platform::alloc(bytes, platform::Memory::FAST);
  if (measureArena_) measureReady_ = measure_.init(measureArena_, bytes);
  reload();
  return width_ > 0 && height_ > 0;
}

void TextScene::reload() {
  text::effectiveScript(script_);
  rev_ = text::revision();
  if (idx_ >= script_.count) idx_ = 0;
}

void TextScene::start() {
  reload();
  if (script_.count <= 0) return;
  playing_ = true;
  idx_ = 0;
  lineT_ = 0.0f;
  prepareLine(0);
}

void TextScene::stop() {
  playing_ = false;
  idx_ = 0;
  lineT_ = 0.0f;
}

void TextScene::prepareLine(int i) {
  if (i < 0 || i >= script_.count) return;
  cur_ = script_.lines[i];
  cur_.text[TEXT_MAX_BYTES - 1] = 0;
  n_ = decodeUtf8(cur_.text, codes_, TEXT_MAX_BYTES);
  if (!measureReady_) {
    font_ = &fonts::Sarasa21;
    klingonFont_ = &fonts::Klingon21;
    lineX0_ = 0.0f;
    lineY0_ = 0.0f;
    for (int k = 0; k < n_; k++) {
      xs_[k] = k * 12;
      cw_[k] = 12;
    }
    for (int c = 0; c < 26; c++) kAdv_[c] = 12;
    return;
  }
  g2::Font candidates[4];
  int candidateCount = 0;
  if (cur_.font == 1) {
    candidates[candidateCount++] = &fonts::Sarasa12;
  } else if (cur_.font == 2) {
    candidates[candidateCount++] = &fonts::Sarasa21;
  } else if (cur_.font == 3) {
    candidates[candidateCount++] = &fonts::Sarasa27;
  } else {
    candidates[candidateCount++] = &fonts::Sarasa27;
    candidates[candidateCount++] = &fonts::Sarasa21;
    candidates[candidateCount++] = &fonts::Sarasa12;
  }
  const int maxWidth = width_ - 32;
  g2::Font chosen = candidates[candidateCount - 1];
  int totalW = 0;
  for (int c = 0; c < candidateCount; c++) {
    measure_.setFont(candidates[c]);
    int w = 0;
    for (int k = 0; k < n_; k++) w += advanceOf(measure_, codes_[k]);
    if (w <= maxWidth || c == candidateCount - 1) {
      chosen = candidates[c];
      totalW = w;
      break;
    }
  }
  font_ = chosen;
  if (chosen == g2::Font(&fonts::Sarasa12)) klingonFont_ = &fonts::Klingon12;
  else if (chosen == g2::Font(&fonts::Sarasa21)) klingonFont_ = &fonts::Klingon21;
  else klingonFont_ = &fonts::Klingon27;
  measure_.setFont(font_);
  int x = 0;
  for (int k = 0; k < n_; k++) {
    xs_[k] = x;
    cw_[k] = advanceOf(measure_, codes_[k]);
    x += cw_[k];
  }
  totalW = x;
  // Klingon glyph advances for centering scrambled glyphs in each cell.
  measure_.setFont(klingonFont_);
  for (int c = 0; c < 26; c++) kAdv_[c] = advanceOf(measure_, 'A' + c);
  float cx = (float)width_ * 0.5f;
  float cy = 180.0f;
  switch (cur_.pos) {
    case TextPos::Top: cy = 58.0f; break;
    case TextPos::Upper: cy = 108.0f; break;
    case TextPos::Center: cy = 180.0f; break;
    case TextPos::Lower: cy = 252.0f; break;
    case TextPos::Bottom: cy = 302.0f; break;
    case TextPos::Custom:
      cx = (float)cur_.x;
      cy = (float)cur_.y;
      break;
  }
  const g2::TextMetrics m = measure_.textMetrics(cur_.text);
  lineX0_ = cx - 0.5f * (float)totalW;
  lineY0_ = cy - 0.5f * (float)m.inkHeight - (float)m.inkY;
}

void TextScene::update(float dt) {
  time_ += dt;
  tick_ = (uint32_t)(time_ * 8.0f);
  if (!playing_) {
    if (rev_ != text::revision()) reload();
    return;
  }
  if (idx_ < 0 || idx_ >= script_.count) {
    playing_ = false;
    return;
  }
  lineT_ += dt;
  const float dur = (float)cur_.durationMs * 0.001f;
  if (lineT_ >= dur) {
    idx_++;
    if (idx_ >= script_.count) {
      playing_ = false;
      idx_ = 0;
      lineT_ = 0.0f;
      return;
    }
    lineT_ = 0.0f;
    prepareLine(idx_);
  }
}

void TextScene::draw(g2::Graphics2D &g, int y, int rows, int core) const {
  (void)y;
  (void)rows;
  (void)core;
  if (width_ <= 0) return;
  // Transparent 2D overlay: only the active line's glyphs are drawn, the 3D
  // scene underneath stays visible.
  if (!playing_ || n_ <= 0) return;

  const float dur = (float)cur_.durationMs * 0.001f;
  float enterT = dur * 0.30f < 0.9f ? dur * 0.30f : 0.9f;
  float exitT = dur * 0.30f < 0.8f ? dur * 0.30f : 0.8f;
  // RuneDecode needs extra time so the Klingon constructed glyphs stay
  // readable before they resolve (enter) and after they turn back (exit).
  if (cur_.inAnim == TextAnim::RuneDecode) {
    enterT = dur * 0.42f < 2.0f ? dur * 0.42f : 2.0f;
  }
  if (cur_.outAnim == TextAnim::RuneDecode) {
    exitT = dur * 0.34f < 1.6f ? dur * 0.34f : 1.6f;
  }
  if (enterT + exitT > dur * 0.85f) {
    const float k = dur * 0.85f / (enterT + exitT);
    enterT *= k;
    exitT *= k;
  }
  enum Phase { ENTER, HOLD, EXIT };
  Phase phase = HOLD;
  float p = 1.0f;
  if (lineT_ < enterT) {
    phase = ENTER;
    p = clampf(lineT_ / (enterT > 0.001f ? enterT : 0.001f), 0.0f, 1.0f);
  } else if (lineT_ > dur - exitT) {
    phase = EXIT;
    p = clampf((lineT_ - (dur - exitT)) / (exitT > 0.001f ? exitT : 0.001f), 0.0f, 1.0f);
  }
  const uint32_t rgb = cur_.color ? cur_.color : 0xFFFFFFu;
  const int cr = (int)((rgb >> 16) & 255), cg = (int)((rgb >> 8) & 255), cb = (int)(rgb & 255);

  g.setFont(font_);
  g.setBlendMode(g2::BlendMode::ALPHA);
  g.setAntialias(false);
  g.clearTextEffects();
  if (cur_.shadow) {
    g.setTextShadow(g2::makeColor(0, 0, 0, 180), 1, 2);
  }
  g.setTextColor(g2::makeColor(cr, cg, cb, 255));
  g.setOpacity(255);

  const float n = (float)n_;
  for (int i = 0; i < n_; i++) {
    int alpha = 255;
    float dy = 0.0f;
    bool visible = true;
    bool klingon = false;
    const float fi = (float)i;

    // Entrance animation.
    if (phase == ENTER) {
      switch (cur_.inAnim) {
        case TextAnim::Typewriter: {
          const int vis = (int)std::ceil(p * n);
          if (i >= vis) visible = false;
          break;
        }
        case TextAnim::Fade:
          alpha = (int)(ease(p) * 255.0f);
          break;
        case TextAnim::RuneDecode: {
          // First half of the entrance: the whole line is shown in Klingon
          // glyphs. Second half: characters resolve left to right.
          const float lockAt = 0.5f + ((fi + 0.5f) / n) * 0.5f;
          if (p < lockAt) {
            klingon = true;
            const float fadeIn = clampf(p / 0.12f, 0.0f, 1.0f);
            alpha = (int)(fadeIn * 255.0f);
          } else {
            alpha = (int)(clampf((p - lockAt) * 10.0f + 0.6f, 0.0f, 1.0f) * 255.0f);
          }
          break;
        }
        case TextAnim::Ripple: {
          alpha = (int)(ease(p) * 255.0f);
          const float wave = std::sin(time_ * 2.6f + fi * 0.55f) * 3.0f * (1.0f - p);
          dy = (1.0f - ease(p)) * 18.0f + wave;
          break;
        }
        default: break;
      }
    } else if (phase == HOLD) {
      if (cur_.inAnim == TextAnim::Ripple || cur_.outAnim == TextAnim::Ripple) {
        dy = std::sin(time_ * 1.5f + fi * 0.5f) * 2.0f;
      }
    } else {  // EXIT
      switch (cur_.outAnim) {
        case TextAnim::Typewriter: {
          const int vis = n_ - (int)std::floor(p * n);
          if (i >= vis) visible = false;
          break;
        }
        case TextAnim::Fade:
          alpha = (int)((1.0f - ease(p)) * 255.0f);
          break;
        case TextAnim::RuneDecode: {
          // First 45% of the exit: characters turn back into Klingon glyphs
          // from right to left; the rest: the Klingon line fades out slowly.
          if (p < 0.45f) {
            const float turn = p / 0.45f;
            const float fromRight = 1.0f - (fi + 0.5f) / n;
            if (fromRight <= turn) klingon = true;
            alpha = 255;
          } else {
            klingon = true;
            alpha = (int)((1.0f - ease((p - 0.45f) / 0.55f)) * 255.0f);
          }
          break;
        }
        case TextAnim::Ripple: {
          alpha = (int)((1.0f - ease(p)) * 255.0f);
          const float wave = std::sin(time_ * 2.2f + fi * 0.5f) * 4.0f;
          dy = -ease(p) * 26.0f + wave;
          break;
        }
        default: break;
      }
    }
    if (!visible) continue;
    if (alpha < 3) continue;
    if (alpha > 255) alpha = 255;
    g.setOpacity(alpha);
    int drawCode = codes_[i];
    int px = (int)std::lround(lineX0_ + (float)xs_[i]);
    if (klingon) {
      const int letter = (int)(((uint32_t)i * 5u + tick_) % 26u);
      g.setFont(klingonFont_);
      drawCode = 'A' + letter;
      const int off = (cw_[i] - kAdv_[letter]) / 2;
      px = (int)std::lround(lineX0_ + (float)(xs_[i] + off));
    } else {
      g.setFont(font_);
    }
    const int py = (int)std::lround(lineY0_ + dy);
    g.drawChar(px, py, drawCode);
  }
  g.setOpacity(255);
  g.clearTextEffects();
}

void TextScene::drawBanner(g2::Graphics2D &g, int y, int rows, int width,
                           const char *text, float elapsed, float duration) {
  if (!text || !*text) return;
  const float fadeIn = 0.35f, fadeOut = 0.55f;
  float a = 1.0f;
  if (elapsed < fadeIn) a = elapsed / fadeIn;
  if (elapsed > duration - fadeOut) a = (duration - elapsed) / fadeOut;
  a = clampf(a, 0.0f, 1.0f);
  if (a <= 0.01f) return;
  g.setBlendMode(g2::BlendMode::ALPHA);
  g.setAntialias(true);
  g.setOpacity(255);
  g.clearTextEffects();
  g.setFont(&fonts::Sarasa21);
  int codes[TEXT_MAX_BYTES] = {};
  int n = decodeUtf8(text, codes, TEXT_MAX_BYTES);
  int totalW = 0;
  for (int i = 0; i < n; i++) totalW += advanceOf(g, codes[i]);
  const int maxW = width - 28;
  if (totalW > maxW) {
    g.setFont(&fonts::Sarasa12);
    totalW = 0;
    for (int i = 0; i < n; i++) totalW += advanceOf(g, codes[i]);
  }
  const g2::TextMetrics m = g.textMetrics(text);
  const int cx = width / 2;
  const int cy = 302;
  const int bx = cx - totalW / 2 - 12;
  const int bw = totalW + 24;
  const int bh = m.inkHeight + 18;
  const int by = cy - bh / 2;
  const int panelA = (int)(a * 165.0f);
  g.setOpacity(255);
  g.fillRoundRect(bx, by, bw, bh, 10, g2::makeColor(8, 12, 24, panelA));
  const int reveal = (int)clampf(elapsed / 0.8f, 0.0f, 1.0f) * n;
  g.setTextColor(g2::makeColor(245, 250, 255, 255));
  g.setAntialias(false);
  int px = cx - totalW / 2;
  const int py = cy - (int)(0.5f * (float)m.inkHeight) - m.inkY;
  for (int i = 0; i < n && i < reveal; i++) {
    g.setOpacity((int)(a * 255.0f));
    g.drawChar(px, py, codes[i]);
    px += advanceOf(g, codes[i]);
  }
  g.setOpacity(255);
  g.clearTextEffects();
}

}  // namespace app
