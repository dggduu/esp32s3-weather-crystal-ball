#include "earth_texture.hpp"
#include "snow_log.hpp"

#include <cstdio>

#include "app.hpp"
#include "storage.hpp"

namespace earth {

namespace g2 = shapoco::gfx2d;

bool EarthTexture::loadOne(const char *rel, void *&pixels, g2::Texture &tex) {
  const size_t bytes = static_cast<size_t>(kWidth) * kHeight * 2u;
  pixels = platform::alloc(bytes, platform::Memory::LARGE);
  if (!pixels) {
    SNOW_LOG("earth: no PSRAM for %s (%u bytes)\n", rel, (unsigned)bytes);
    return false;
  }
  size_t got = 0;
  if (!storage::readFile(rel, pixels, bytes, &got) || got != bytes) {
    SNOW_LOG("earth: cannot read %s (%u/%u bytes)\n", rel, (unsigned)got, (unsigned)bytes);
    pixels = nullptr;
    return false;
  }
  tex.format = g2::PixelFormat::RGB565_SWAPPED;
  tex.width = static_cast<int16_t>(kWidth);
  tex.height = static_cast<int16_t>(kHeight);
  tex.stride = static_cast<uint32_t>(kWidth * 2);
  tex.pixels = pixels;
  return true;
}

bool EarthTexture::load() {
  const bool a = loadOne("/earth/earth_day_512x256.tex", day_, dayTex_);
  const bool b = loadOne("/earth/earth_night_512x256.tex", night_, nightTex_);
  const bool c = loadOne("/earth/earth_clouds_512x256.tex", cloud_, cloudTex_);
  return a && b && c;
}

}  // namespace earth
