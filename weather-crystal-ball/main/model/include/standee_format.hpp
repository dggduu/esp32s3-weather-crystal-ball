#ifndef APP_STANDEE_FORMAT_HPP
#define APP_STANDEE_FORMAT_HPP

// Binary standee asset format (.sst) stored in littlefs (/littlefs/standee/).
// Written by tools/img2standee.py (single image) and
// tools/img2standee_batch.py (one .sst per image) and loaded at runtime by
// main/models/model_standee.
//
// Layout (little endian, packed):
//   Header (104 bytes)
//   uint16_t texPixels[texWidth * texHeight]      ARGB4444 words
//   RimVertex rimVerts[rimVertCount]              36 bytes each:
//       float pos[3], normal[3], uv[2]; uint32_t color (ARGB8888)
//   uint16_t rimIndices[rimIndexCount]
//
// The header mirrors the fields that used to be emitted as C++ constants in
// image_resource.hpp / sequence_resource.hpp.

#include <cstdint>

namespace app::standee_file {

constexpr char kMagic[4] = {'S', 'S', 'T', '1'};
constexpr uint16_t kVersion = 1;
constexpr uint16_t kFlagMirrorBack = 1u << 0;
constexpr int kPaletteCount = 9;
constexpr int kNameLen = 32;
constexpr int kMaxTexSize = 512;
constexpr int kMaxRimVerts = 4096;
constexpr int kMaxRimIndices = 16384;
constexpr size_t kRimVertexBytes = 36;  // 9 * 4 bytes (pos, normal, uv, color)

// Palette order shared with tools/img2standee.py PALETTE_FIELDS.
enum PaletteIndex : int {
  SkyTop = 0,
  SkyMid = 1,
  SkyHorizon = 2,
  SkyLow = 3,
  PedestalTop = 4,
  PedestalGold = 5,
  PedestalGoldShade = 6,
  PedestalBody = 7,
  PedestalBase = 8,
};

struct Header {
  char magic[4];
  uint16_t version;
  uint16_t flags;
  uint16_t texWidth;
  uint16_t texHeight;
  float width;
  float height;
  float thickness;
  float yOffset;
  uint32_t edgeColor;  // ARGB8888
  uint32_t palette[kPaletteCount];  // ARGB8888
  uint16_t rimVertCount;
  uint16_t rimIndexCount;
  char name[kNameLen];  // UTF-8 display name (not necessarily NUL terminated)
};

static_assert(sizeof(Header) == 104, "standee header layout mismatch");

}  // namespace app::standee_file

#endif  // APP_STANDEE_FORMAT_HPP
