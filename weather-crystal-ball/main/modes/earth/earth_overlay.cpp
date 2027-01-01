#include "earth_overlay.hpp"

#include <cmath>
#include <cstdio>

#include "sarasa_fonts.hpp"

namespace earth {

namespace g2 = shapoco::gfx2d;

namespace {
inline g2::Color rgba(uint32_t rgb, int a) {
  return g2::makeColor((int)((rgb >> 16) & 255), (int)((rgb >> 8) & 255), (int)(rgb & 255), a);
}

void textCentered(g2::Graphics2D &g, const g2::lv_font_t &font, g2::Color c, float cx, float cy,
                  const char *str) {
  g.setFont(&font);
  g.setTextColor(c);
  const g2::TextMetrics m = g.textMetrics(str);
  const int x = (int)std::lround(cx - 0.5f * (float)m.inkWidth - (float)m.inkX);
  const int y = (int)std::lround(cy - 0.5f * (float)m.inkHeight - (float)m.inkY);
  g.drawString(x, y, str);
}

void textCenteredShadow(g2::Graphics2D &g, const g2::lv_font_t &font, g2::Color c, float cx,
                        float cy, const char *str) {
  textCentered(g, font, rgba(0x02060d, 210), cx + 0.8f, cy + 1.0f, str);
  textCentered(g, font, c, cx, cy, str);
}
}  // namespace

void EarthOverlay::draw(g2::Graphics2D &g, int y, int rows, const EarthOverlayData &d) const {
  const int top = 112, bottom = 240;
  if (y + rows <= top || y >= bottom) return;

  const g2::RectF panel{76.0f, (float)top, 208.0f, (float)(bottom - top)};
  g.fillRoundRect(panel, 14.0f, rgba(0x07101e, 198));
  g.drawRoundRect(panel, 14.0f, rgba(0x7fa8e6, 110));

  const float cx = 180.0f;
  textCenteredShadow(g, fonts::Sarasa12, rgba(0xeaf1fb, 255), cx, 126.0f,
                     d.hasCity ? d.city : "Earth");
  if (d.localValid) {
    textCenteredShadow(g, fonts::Sarasa21, rgba(0xffffff, 255), cx, 149.0f, d.time);
    char line[48];
    if (d.tz[0]) std::snprintf(line, sizeof(line), "%s  %s", d.date, d.tz);
    else std::snprintf(line, sizeof(line), "%s", d.date);
    textCenteredShadow(g, fonts::Sarasa12, rgba(0xc8d8f2, 235), cx, 172.0f, line);
  } else {
    textCenteredShadow(g, fonts::Sarasa21, rgba(0xffffff, 255), cx, 149.0f, "--:--");
    textCenteredShadow(g, fonts::Sarasa12, rgba(0xc8d8f2, 235), cx, 172.0f, "时间未同步");
  }
  textCenteredShadow(g, fonts::Sarasa12, rgba(0xc8d8f2, 235), cx, 188.0f,
                     d.coords[0] ? d.coords : "--");
  textCenteredShadow(g, fonts::Sarasa12, rgba(0xbfe3ff, 245), cx, 204.0f,
                     d.autoRotate ? "自动旋转 开" : "自动旋转 关");
  textCenteredShadow(g, fonts::Sarasa12, rgba(0x8fa4c4, 220), cx, 220.0f,
                     "短按 自动旋转 · 长按 信息");
}

}  // namespace earth
