#include "earth_renderer.hpp"

#include "config.hpp"
#include <cmath>

namespace earth {

bool EarthRenderer::init(int width, int height, int detail, void *arena, size_t arenaBytes) {
  width_ = width;
  height_ = height;
  arenaBytes_ = arenaBytes;
  // Embedded-friendly presets: 0 = 32x16 (default), 1 = 48x24, 2 = 64x32.
  int segU = 32, segV = 16;
  if (detail == 1) { segU = 48; segV = 24; }
  else if (detail >= 2) { segU = 64; segV = 32; }
  model_ = new EarthModel(segU, segV);
  if (!model_ || model_->vertexCount() == 0) return false;

  g3::Config cfg = g3::defaultConfig(static_cast<int16_t>(width_), static_cast<int16_t>(height_),
                                     arena, arenaBytes_);
  cfg.renderContexts = app::DRAW_CORES;
  cfg.spanCapacity = 192;
  g3d_.init(cfg);
  if (!g3d_.isInitialized()) return false;

  const float fovRad = kFovYDeg * kDeg2Rad;
  const float aspect = static_cast<float>(width_) / static_cast<float>(height_);
  projection_ = g3::mat4f::perspective(fovRad, aspect, kNearPlane, kFarPlane);
  g3d_.setPerspectiveProjection(fovRad, aspect, kNearPlane, kFarPlane);
  focalPx_ = 0.5f * static_cast<float>(height_) / std::tan(fovRad * 0.5f);
  atmosphere_.init(width_, height_);
  ready_ = true;
  return true;
}

void EarthRenderer::setTextures(const g2::Texture *day, const g2::Texture *night,
                                const g2::Texture *cloud) {
  effect_.configure(day, night, cloud);
}

void EarthRenderer::endFrame() {
  if (!rendering_) return;
  g3d_.endRender();
  stats_ = g3d_.getStats();
  rendering_ = false;
}

namespace {
// Satellite orbit: eye on a sphere around the Earth, looking at the centre.
inline g3::vec3f orbitEye(float camYaw, float camPitch, float dist) {
  const float cp = std::cos(camPitch), sp = std::sin(camPitch);
  return {dist * cp * std::sin(camYaw), dist * sp, dist * cp * std::cos(camYaw)};
}
}  // namespace

void EarthRenderer::beginFrame(float modelSpinYaw, float camYawRad, float camPitchRad,
                               float cameraDistance, const g3::vec3f &toSunModel,
                               float cloudDriftRad) {
  if (!ready()) return;
  endFrame();

  const g3::vec3f eye = orbitEye(camYawRad, camPitchRad, cameraDistance);
  view_ = g3::mat4f::lookAt(eye, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
  viewProj_ = projection_ * view_;  // cached for projectLatLon()
  const g3::mat4f model = g3::mat4f::rotation(modelSpinYaw, {0.0f, 1.0f, 0.0f});
  const g3::vec3f toSunWorld = model.transformDir(toSunModel);
  const g3::vec3f toSunView = view_.transformDir(toSunWorld);
  const g3::vec3f lightTravelModel = {-toSunModel.x, -toSunModel.y, -toSunModel.z};

  // The atmosphere passes are screen-space span shaders; shrink their camera
  // facing quads to just the area they can write (ring / disc bounding box)
  // so the span loop skips most of the screen instead of every pixel.
  const float globeR = globeScreenRadius(cameraDistance);
  const float haloHalfWorld = (globeR * 1.26f + 10.0f) * cameraDistance / focalPx_;
  const float veilHalfWorld = (globeR + 4.0f) * cameraDistance / focalPx_;

  g3d_.beginScene();

  // Camera-facing halo quad in view space at the Earth's distance. Its span
  // shader only uses screen coordinates, so the quad stays centred while
  // the camera orbits.
  g3d_.loadIdentity();
  g3d_.translate(0.0f, 0.0f, -cameraDistance);
  g3d_.beginLayer(g3::LayerFlags::NO_DEPTH);
  atmosphere_.update(globeR, toSunView);
  g3d_.scale(haloHalfWorld / atmosphere_.quadHalfSize(),
             haloHalfWorld / atmosphere_.quadHalfSize(), 1.0f);
  g3d_.setMaterial(atmosphere_.haloMaterial());
  g3d_.putPrimitive(atmosphere_.primitive());

  // Satellite view + Earth spin. The sun is enabled after the model rotation
  // so its direction is transformed into view space (and stays attached to
  // the geography while the Earth spins and the camera orbits).
  g3d_.loadIdentity();
  g3d_.lookAt(eye, {0.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f});
  g3d_.rotate(modelSpinYaw, 0.0f, 1.0f, 0.0f);
  g3d_.enableParallelLight(lightTravelModel, {1.0f, 1.0f, 1.0f, 1.0f});

  const g3::Primitive sphere = model_->primitive();

  // Layer 1: opaque day Earth.
  g3d_.beginLayer();
  g3d_.setMaterial(effect_.dayMaterial());
  g3d_.putPrimitive(sphere);

  // Layer 2: night city lights (additive).
  if (effect_.enabled()) {
    g3d_.beginLayer(g3::LayerFlags::NO_DEPTH);
    g3d_.setMaterial(effect_.nightMaterial());
    g3d_.putPrimitive(sphere);
  }

  // Layer 3: clouds (additive, slightly larger sphere, drifting around the
  // polar axis relative to the surface).
  if (effect_.cloudConfigured() && effect_.cloudsEnabled()) {
    g3d_.beginLayer(g3::LayerFlags::NO_DEPTH);
    g3d_.pushState();
    g3d_.rotate(cloudDriftRad, 0.0f, 1.0f, 0.0f);
    g3d_.scale(1.012f, 1.012f, 1.012f);
    g3d_.enableParallelLight(lightTravelModel, {1.0f, 1.0f, 1.0f, 1.0f});
    g3d_.setMaterial(effect_.cloudMaterial());
    g3d_.putPrimitive(sphere);
    g3d_.popState();
  }

  // Layer 4: surface haze veil in view space, in front of the Earth.
  g3d_.loadIdentity();
  g3d_.translate(0.0f, 0.0f, -cameraDistance);
  g3d_.beginLayer(g3::LayerFlags::NO_DEPTH);
  g3d_.scale(veilHalfWorld / atmosphere_.quadHalfSize(),
             veilHalfWorld / atmosphere_.quadHalfSize(), 1.0f);
  g3d_.setMaterial(atmosphere_.veilMaterial());
  g3d_.putPrimitive(atmosphere_.primitive());

  g3d_.endScene();
  g3d_.beginRender();
  rendering_ = true;
}

void EarthRenderer::renderStrip(g2::Graphics2D &g, int y, int rows, int ctx) {
  if (!rendering_) return;
  const g2::Surface target = g.target();
  if (!target.pixels) return;
  g3d_.render(ctx, 0, static_cast<int16_t>(y), static_cast<int16_t>(width_),
              static_cast<int16_t>(rows), target, 0, 0);
}

bool EarthRenderer::projectLatLon(float latDeg, float lonDeg, float modelSpinYaw,
                                  float camYawRad, float camPitchRad,
                                  float cameraDistance, float &screenX,
                                  float &screenY, bool &visible) const {
  const g3::vec3f modelPoint = latLonToUnit(latDeg, lonDeg);
  const g3::mat4f model = g3::mat4f::rotation(modelSpinYaw, {0.0f, 1.0f, 0.0f});
  const g3::vec3f world = model.transformDir(modelPoint);
  const g3::vec3f eye = orbitEye(camYawRad, camPitchRad, cameraDistance);
  // Visible while the point faces the orbiting camera: world . (eye - world) > 0,
  // i.e. world . eye > 1 for a unit sphere.
  visible = (world.x * eye.x + world.y * eye.y + world.z * eye.z) > 1.03f;

  // beginFrame() cached projection_ * view_ for the current camera.
  g3::vec2f out{};
  if (!g3::projectToScreen(viewProj_, world, width_, height_, out)) {
    visible = false;
    return false;
  }
  screenX = out.x;
  screenY = out.y;
  return true;
}

float EarthRenderer::globeScreenRadius(float cameraDistance) const {
  const float d = cameraDistance < 1.001f ? 1.001f : cameraDistance;
  return focalPx_ / std::sqrt(d * d - 1.0f);
}

}  // namespace earth
