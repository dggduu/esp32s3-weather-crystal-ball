// The original snowy cottage: gable roof, warm windows, chimney and porch.
// This file is the reference for a hand-written model: derive from Model,
// build fixed geometry once, and submit it through the standard materials.

#include <cmath>
#include <cstdint>

#include "model_builder.hpp"
#include "model_house.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

constexpr float HOUSE_W = 0.62f, HOUSE_D = 0.44f, HOUSE_H = 0.32f, HOUSE_Z = -0.06f;
constexpr float ROOF_RISE = 0.25f;
constexpr float EAVE_HALF = HOUSE_W * 0.5f + 0.055f;
constexpr float EAVE_Y = HOUSE_H - 0.005f;
constexpr float RIDGE_Y = HOUSE_H + ROOF_RISE;
constexpr float HOUSE_FRONT = HOUSE_Z + HOUSE_D * 0.5f;
constexpr float HOUSE_BACK = HOUSE_Z - HOUSE_D * 0.5f;

class HouseModelImpl : public Model {
 public:
  HouseModelImpl() { buildMeshes(); }

  const char *id() const override { return "house"; }
  const char *title() const override { return "Snowy cottage"; }

  void build(g3::Graphics3D &r, const ModelMaterials &m, ModelStage stage,
             const ModelContext &ctx) const override {
    if (stage == ModelStage::Sky) return;
    if (stage == ModelStage::Unlit) {
      if (m.detail) {
        r.setMaterial(*m.detail);
        submitPrimitive(r, detailVB_, detailIdx_, detailIC_);
      }
      return;
    }
    const bool snowy = ctx.snowCover > 0.5f;
    // Stone base, timber walls, roof/gables, chimney and porch.
    if (m.stone) {
      r.setMaterial(*m.stone);
      r.putCube({0.0f, 0.028f, HOUSE_Z}, {HOUSE_W + 0.05f, 0.056f, HOUSE_D + 0.05f});
    }
    if (m.wall) {
      r.setMaterial(*m.wall);
      r.putCube({0.0f, HOUSE_H * 0.5f, HOUSE_Z}, {HOUSE_W, HOUSE_H, HOUSE_D});
    }
    if (m.lit) {
      r.setMaterial(*m.lit);
      submitPrimitive(r, houseVB_, houseIdx_, houseIC_);
    }
    if (snowy && m.snow) {
      r.setMaterial(*m.snow);
      submitPrimitive(r, snowVB_, snowIdx_, snowIC_);
    }
    if (m.brick) {
      r.setMaterial(*m.brick);
      r.putCube({0.16f, 0.54f, -0.06f}, {0.115f, 0.38f, 0.115f});
    }
    if (snowy && m.snow) {
      r.setMaterial(*m.snow);
      r.putCube({0.16f, 0.742f, -0.06f}, {0.135f, 0.024f, 0.135f});
    }
    if (m.trunk) {
      r.setMaterial(*m.trunk);
      r.putCube({0.16f, 0.757f, -0.06f}, {0.055f, 0.018f, 0.055f});
    }
    if (m.stone) {
      r.setMaterial(*m.stone);
      r.putCube({0.0f, 0.022f, HOUSE_FRONT + 0.07f}, {0.26f, 0.044f, 0.12f});
    }
    if (snowy && m.snow) {
      r.setMaterial(*m.snow);
      r.putCube({0.0f, 0.050f, HOUSE_FRONT + 0.085f}, {0.22f, 0.016f, 0.075f});
    }
  }

  int ventCount() const override { return 1; }
  SmokeVent vent(int i) const override {
    return i == 0 ? SmokeVent{{0.16f, 0.79f, -0.06f}, 12.0f} : SmokeVent{};
  }

 private:
  void buildMeshes() {
    static constexpr int MAX_HV = 128, MAX_HI = 192;
    static constexpr int MAX_DV = 160, MAX_DI = 240;
    houseVC_ = houseIC_ = detailVC_ = detailIC_ = 0;

    {
      MeshBuf b{houseVerts_, houseIdx_, 0, 0, MAX_HV, MAX_HI};
      const float zF = HOUSE_FRONT + 0.055f, zB = HOUSE_BACK - 0.055f;
      const g3::vec3f nl = g3::normalize(g3::vec3f{-ROOF_RISE, EAVE_HALF, 0.0f});
      const g3::vec3f nr = g3::normalize(g3::vec3f{ROOF_RISE, EAVE_HALF, 0.0f});
      const Color roofCol = modelColor(0x6b3d2c);
      const Color gableCol = modelColor(0xc79a6e);
      const Color snowCol = modelColor(0xeef4ff);

      const g3::vec3f L0 = {-EAVE_HALF, EAVE_Y, zF}, L1 = {-EAVE_HALF, EAVE_Y, zB};
      const g3::vec3f R0 = {EAVE_HALF, EAVE_Y, zF}, R1 = {EAVE_HALF, EAVE_Y, zB};
      const g3::vec3f A0 = {0.0f, RIDGE_Y, zF}, A1 = {0.0f, RIDGE_Y, zB};
      b.quad(L0, A0, A1, L1, nl, roofCol);
      b.quad(R0, R1, A1, A0, nr, roofCol);

      auto leftPoint = [&](float t, float z) {
        g3::vec3f p{-EAVE_HALF * (1.0f - t), EAVE_Y + ROOF_RISE * t, z};
        return p + nl * 0.018f;
      };
      auto rightPoint = [&](float t, float z) {
        g3::vec3f p{EAVE_HALF * (1.0f - t), EAVE_Y + ROOF_RISE * t, z};
        return p + nr * 0.018f;
      };
      const float s0 = 0.07f, s1 = 0.965f, szF = zF - 0.014f, szB = zB + 0.014f;
      b.tri({-HOUSE_W * 0.5f, HOUSE_H, HOUSE_FRONT}, {HOUSE_W * 0.5f, HOUSE_H, HOUSE_FRONT},
            {0.0f, RIDGE_Y, HOUSE_FRONT}, g3::vec3f{0.0f, 0.0f, 1.0f}, gableCol);
      b.tri({HOUSE_W * 0.5f, HOUSE_H, HOUSE_BACK}, {-HOUSE_W * 0.5f, HOUSE_H, HOUSE_BACK},
            {0.0f, RIDGE_Y, HOUSE_BACK}, g3::vec3f{0.0f, 0.0f, -1.0f}, gableCol);
      houseVC_ = b.nv;
      houseIC_ = b.ni;

      MeshBuf sb{snowVerts_, snowIdx_, 0, 0, 16, 24};
      sb.quad(leftPoint(s0, szF), leftPoint(s1, szF), leftPoint(s1, szB), leftPoint(s0, szB),
              nl, snowCol);
      sb.quad(rightPoint(s0, szF), rightPoint(s0, szB), rightPoint(s1, szB),
              rightPoint(s1, szF), nr, snowCol);
      snowVC_ = sb.nv;
      snowIC_ = sb.ni;
    }

    {
      MeshBuf b{detailVerts_, detailIdx_, 0, 0, MAX_DV, MAX_DI};
      const float zf = HOUSE_FRONT;
      b.wallQuad(0, zf + 0.004f, -0.075f, 0.075f, 0.005f, 0.185f, 1.0f,
                 modelColor(0x4a2e20));
      b.wallQuad(0, zf + 0.0055f, -0.036f, 0.036f, 0.105f, 0.162f, 1.0f,
                 modelColor(0xffe6a8));
      b.window(0, zf, -0.20f, 0.055f, 0.145f, 0.252f, 1.0f);
      b.window(0, zf, 0.20f, 0.055f, 0.145f, 0.252f, 1.0f);
      b.window(1, HOUSE_W * 0.5f, HOUSE_Z, 0.062f, 0.145f, 0.252f, 1.0f);
      b.window(1, -HOUSE_W * 0.5f, HOUSE_Z, 0.062f, 0.145f, 0.252f, -1.0f);
      detailVC_ = b.nv;
      detailIC_ = b.ni;
    }
    houseVB_ = g3::VertexBuffer{(uint16_t)houseVC_, houseVerts_};
    snowVB_ = g3::VertexBuffer{(uint16_t)snowVC_, snowVerts_};
    detailVB_ = g3::VertexBuffer{(uint16_t)detailVC_, detailVerts_};
  }

  g3::Vertex houseVerts_[128] = {};
  uint16_t houseIdx_[192] = {};
  int houseVC_ = 0, houseIC_ = 0;
  g3::Vertex snowVerts_[16] = {};
  uint16_t snowIdx_[24] = {};
  int snowVC_ = 0, snowIC_ = 0;
  g3::Vertex detailVerts_[160] = {};
  uint16_t detailIdx_[240] = {};
  int detailVC_ = 0, detailIC_ = 0;
  g3::VertexBuffer houseVB_ = {};
  g3::VertexBuffer snowVB_ = {};
  g3::VertexBuffer detailVB_ = {};
};

}  // namespace

const Model *createHouseModel() {
  static const HouseModelImpl model;
  return &model;
}

const ModelDescriptor &houseModelDescriptor() {
  static const ModelDescriptor desc = {"house", "Snowy cottage", &createHouseModel};
  return desc;
}

}  // namespace app
