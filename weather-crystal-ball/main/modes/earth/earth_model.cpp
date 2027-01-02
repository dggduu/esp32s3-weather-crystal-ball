#include "earth_model.hpp"
#include "snow_log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app.hpp"

namespace earth {

EarthModel::EarthModel(int segmentsU, int segmentsV) {
  segmentsU_ = std::clamp(segmentsU, 8, 128);
  segmentsV_ = std::clamp(segmentsV, 4, 64);
  while (segmentsU_ > 8 && 6LL * segmentsU_ * (segmentsV_ - 1) > 65535LL) segmentsU_--;
  build();
}

void EarthModel::build() {
  const int cols = segmentsU_ + 1;
  const int rows = segmentsV_ + 1;
  vertexCount_ = cols * rows;
  indexCount_ = 6 * segmentsU_ * (segmentsV_ - 1);
  vertices_ = static_cast<g3::Vertex *>(
      platform::alloc(static_cast<size_t>(vertexCount_) * sizeof(g3::Vertex),
                      platform::Memory::LARGE));
  indices_ = static_cast<uint16_t *>(
      platform::alloc(static_cast<size_t>(indexCount_) * sizeof(uint16_t),
                      platform::Memory::LARGE));
  if (!vertices_ || !indices_) {
    SNOW_LOG("earth: model allocation failed (%d verts, %d idx)\n",
                vertexCount_, indexCount_);
    vertexCount_ = indexCount_ = 0;
    return;
  }

  int vi = 0;
  for (int j = 0; j < rows; ++j) {
    const float v = static_cast<float>(j) / static_cast<float>(segmentsV_);
    const float latDeg = 90.0f - 180.0f * v;
    for (int i = 0; i < cols; ++i) {
      const float u = static_cast<float>(i) / static_cast<float>(segmentsU_);
      const float lonDeg = -180.0f + 360.0f * u;
      const g3::vec3f p = latLonToUnit(latDeg, lonDeg);
      g3::Vertex &vert = vertices_[vi++];
      vert.position = p;
      vert.normal = p;
      vert.uv = {u, v};
      vert.color = g3::VERTEX_WHITE;
    }
  }

  auto id = [cols](int i, int j) -> uint16_t {
    return static_cast<uint16_t>(j * cols + i);
  };
  int ii = 0;
  auto pushTri = [&](uint16_t a, uint16_t b, uint16_t c) {
    indices_[ii++] = a;
    indices_[ii++] = b;
    indices_[ii++] = c;
  };
  for (int j = 0; j < segmentsV_; ++j) {
    for (int i = 0; i < segmentsU_; ++i) {
      const uint16_t a = id(i, j), b = id(i + 1, j), c = id(i, j + 1),
                     d = id(i + 1, j + 1);
      if (j == 0) {
        pushTri(a, c, d);
      } else if (j == segmentsV_ - 1) {
        pushTri(a, c, b);
      } else {
        pushTri(a, c, d);
        pushTri(a, d, b);
      }
    }
  }

  vb_ = g3::VertexBuffer{};
  vb_.vertexCount = static_cast<uint16_t>(vertexCount_);
  vb_.vertices = vertices_;
  vb_.packed = nullptr;
  vb_.fixed = nullptr;
}

g3::Primitive EarthModel::primitive() const {
  g3::Primitive p{};
  p.type = g3::PrimitiveType::TRIANGLES;
  p.flags = 0;
  p.indexCount = static_cast<uint16_t>(indexCount_);
  p.vertexBuffer = &vb_;
  p.indices = indices_;
  p.material = nullptr;
  return p;
}

}  // namespace earth
