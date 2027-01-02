#ifndef EARTH_TEXTURE_HPP
#define EARTH_TEXTURE_HPP

// Loads the three earth layers from littlefs (/earth/*.tex) into PSRAM.
// Files are 512x256 RGB565_SWAPPED, generated from the NASA / Solar System
// Scope sources by weather-crystal-ball/tools/prepare_earth_textures.py.
#include <cstdint>

#include "shapoco/gfx2d/surface.hpp"

namespace earth {

class EarthTexture {
 public:
  static constexpr int kWidth = 512;
  static constexpr int kHeight = 256;

  bool load();
  const shapoco::gfx2d::Texture *dayTexture() const { return day_ ? &dayTex_ : nullptr; }
  const shapoco::gfx2d::Texture *nightTexture() const { return night_ ? &nightTex_ : nullptr; }
  const shapoco::gfx2d::Texture *cloudTexture() const { return cloud_ ? &cloudTex_ : nullptr; }
  bool complete() const { return day_ && night_ && cloud_; }

 private:
  bool loadOne(const char *rel, void *&pixels, shapoco::gfx2d::Texture &tex);
  void *day_ = nullptr;
  void *night_ = nullptr;
  void *cloud_ = nullptr;
  shapoco::gfx2d::Texture dayTex_{};
  shapoco::gfx2d::Texture nightTex_{};
  shapoco::gfx2d::Texture cloudTex_{};
};

}  // namespace earth
#endif
