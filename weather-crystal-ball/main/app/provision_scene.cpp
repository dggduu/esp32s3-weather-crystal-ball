#include "provision_scene.hpp"

#include <cmath>

#include "network.hpp"
#include "sarasa_fonts.hpp"
#include "shapoco/gfx2d/font.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

const Font kFontUrl = &fonts::Sarasa21;
const Font kFontUrl2 = &fonts::Sarasa12;

void drawCentered(Graphics2D &g, Font font, Color color, float cx, float cy,
                  const char *str) {
  g.setFont(font);
  g.setTextColor(color);
  const TextMetrics m = g.textMetrics(str);
  const float x = cx - 0.5f * (float)m.inkWidth - (float)m.inkX;
  const float y = cy - 0.5f * (float)m.inkHeight - (float)m.inkY;
  g.drawString((int)std::lround(x), (int)std::lround(y), str);
}

}  // namespace

bool ProvisionScene::init(int width, int height) {
  width_ = width;
  height_ = height;
  return width_ > 0 && height_ > 0;
}

void ProvisionScene::draw(Graphics2D &g, int y, int rows, int core) const {
  (void)core;
  const Color black = makeColor(0, 0, 0, 255);
  const Color white = makeColor(255, 255, 255, 255);
  g.setBlendMode(BlendMode::ALPHA);
  g.setOpacity(255);
  g.setAntialias(false);
  // Cover this strip with a clean white background.
  g.fillRect(0, y, width_, rows, white);

  const float cx = (float)width_ * 0.5f;
  const float cy = (float)height_ * 0.5f;
  drawCentered(g, kFontUrl, black, cx, cy - 10.0f, "http://snowglobe.local");
  drawCentered(g, kFontUrl2, black, cx, cy + 14.0f, "http://192.168.7.1");
  g.setOpacity(255);
}

void ProvisionScene::drawConnecting(Graphics2D &g, int y, int rows,
                                    int core) const {
  (void)core;
  const Color black = makeColor(0, 0, 0, 255);
  const Color white = makeColor(255, 255, 255, 255);
  g.setBlendMode(BlendMode::ALPHA);
  g.setOpacity(255);
  g.setAntialias(false);
  g.fillRect(0, y, width_, rows, white);

  const float cx = (float)width_ * 0.5f;
  const float cy = (float)height_ * 0.5f;
  drawCentered(g, kFontUrl, black, cx, cy, "Connecting...");
  g.setOpacity(255);
}

}  // namespace app
