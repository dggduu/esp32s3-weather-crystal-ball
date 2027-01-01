#ifndef EARTH_MODEL_HPP
#define EARTH_MODEL_HPP

// Lat/lon UV sphere for the ESP32 earth mode. Vertices and indices are
// allocated in PSRAM (platform::alloc LARGE) so the internal SRAM stays free
// for the Wi-Fi/TLS stacks and the display DMA buffers.
#include <cstdint>

#include "earth_math.hpp"
#include "shapoco/gfx3d/gfx3d.hpp"

namespace earth {

class EarthModel {
 public:
  EarthModel(int segmentsU, int segmentsV);
  EarthModel(const EarthModel &) = delete;
  EarthModel &operator=(const EarthModel &) = delete;

  int segmentsU() const { return segmentsU_; }
  int segmentsV() const { return segmentsV_; }
  int vertexCount() const { return vertexCount_; }
  int indexCount() const { return indexCount_; }
  int triangleCount() const { return indexCount_ / 3; }

  const g3::VertexBuffer &vertexBuffer() const { return vb_; }
  g3::Primitive primitive() const;

 private:
  void build();

  int segmentsU_ = 0;
  int segmentsV_ = 0;
  int vertexCount_ = 0;
  int indexCount_ = 0;
  g3::Vertex *vertices_ = nullptr;
  uint16_t *indices_ = nullptr;
  g3::VertexBuffer vb_{};
};

}  // namespace earth

#endif  // EARTH_MODEL_HPP
