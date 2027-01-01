#include "earth_scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "app.hpp"
#include "city_store.hpp"
#include "weather_service.hpp"

namespace app {

namespace g2 = shapoco::gfx2d;
namespace g3 = shapoco::gfx3d;

namespace {
constexpr float kDefaultDistance = 4.75f;  // globe radius ~124 px, leaves room for stars
constexpr float kAutoRotateSpeed = 0.13962634f;  // 8 deg/s
constexpr float kPitchLimit = 1.45f;
constexpr float kTwoPi = 6.28318530718f;

inline float wrapPi(float a) {
  a = std::fmod(a + 3.14159265359f, kTwoPi);
  if (a < 0.0f) a += kTwoPi;
  return a - 3.14159265359f;
}
inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}
}  // namespace

bool EarthScene::init(int width, int height) {
  width_ = width;
  height_ = height;
  if (!textures_.load()) {
    std::printf("earth: textures missing in littlefs (/earth/*.tex)\n");
    return false;
  }
  constexpr size_t kArenaBytes = 160u * 1024u;  // 32x16 sphere, 5 layers, 2 render contexts
  arena_ = platform::alloc(kArenaBytes, platform::Memory::FAST);
  if (!arena_) {
    std::printf("earth: arena allocation failed\n");
    return false;
  }
  if (!renderer_.init(width_, height_, 0, arena_, kArenaBytes)) {
    std::printf("earth: renderer init failed\n");
    return false;
  }
  renderer_.setTextures(textures_.dayTexture(), textures_.nightTexture(),
                        textures_.cloudTexture());
  renderer_.effect().setEnabled(true);  // fixed day/night mode
  renderer_.effect().setCloudsEnabled(true);
  hud_.setAutoCloseSeconds(6.0f);

  buildStars();
  refreshLocation();
  computeBaseView();
  refreshTime();
  earth_geo::start();
  ready_ = renderer_.ready();
  std::printf("earth: %s mode ready (%dx%d, sphere %dx%d, arena %u KiB)\n",
              ready_ ? "earth" : "earth(failed)", width_, height_,
              renderer_.sphereSegmentsU(), renderer_.sphereSegmentsV(),
              (unsigned)(kArenaBytes / 1024));
  return ready_;
}

void EarthScene::buildStars() {
  // Stars live on a celestial sphere around the Earth and are projected
  // through the current camera view every frame, so they shift naturally when
  // the satellite camera orbits (IMU view tracking).
  uint32_t state = 0x9E3779B9u;
  auto rnd = [&]() -> uint32_t {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  };
  for (int i = 0; i < kStarCount; ++i) {
    Star &st = stars_[i];
    const float u1 = static_cast<float>(rnd() & 0xFFFFu) / 65535.0f;
    const float u2 = static_cast<float>(rnd() & 0xFFFFu) / 65535.0f;
    const float z = 2.0f * u1 - 1.0f;
    const float phi = 6.28318530718f * u2;
    const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
    st.dir = {r * std::cos(phi), z, r * std::sin(phi)};
    const float b = static_cast<float>(rnd() & 0xFFFFu) / 65535.0f;
    const float gain = 0.22f + 0.78f * b * b * b;
    const float warm = static_cast<float>(rnd() & 0xFFu) / 255.0f;
    st.r = static_cast<uint8_t>(std::min(255.0f, 225.0f * gain * (0.86f + 0.14f * warm)));
    st.g = static_cast<uint8_t>(std::min(255.0f, 225.0f * gain * 0.92f));
    st.b = static_cast<uint8_t>(std::min(255.0f, 225.0f * gain * (1.0f - 0.10f * warm)));
    st.size = (b > 0.94f) ? 2 : 1;
  }
}

void EarthScene::refreshLocation() {
  if (ipValid_) {
    const bool changed = !ipApplied_ || std::strcmp(ipLoc_.city, overlayData_.city) != 0;
    ipApplied_ = true;
    cityLat_ = ipLoc_.lat;
    cityLon_ = ipLoc_.lon;
    std::snprintf(cityId_, sizeof(cityId_), "ip");
    const char *name = ipLoc_.city[0] ? ipLoc_.city
                                       : (ipLoc_.country[0] ? ipLoc_.country : "Earth");
    std::snprintf(overlayData_.city, sizeof(overlayData_.city), "%s", name);
    overlayData_.hasCity = true;
    const char latDir = cityLat_ >= 0.0f ? 'N' : 'S';
    const char lonDir = cityLon_ >= 0.0f ? 'E' : 'W';
    std::snprintf(overlayData_.coords, sizeof(overlayData_.coords),
                  "%.2f\xC2\xB0 %c   %.2f\xC2\xB0 %c", std::fabs(cityLat_), latDir,
                  std::fabs(cityLon_), lonDir);
    if (ipLoc_.hasOffset) {
      timezoneMin_ = ipLoc_.utcOffsetMin;
      haveTimezone_ = true;
    }
    if (changed) {
      computeBaseView();
      std::printf("earth: location from IP -> %s, %s (%.2f, %.2f)\n", ipLoc_.city,
                  ipLoc_.country, (double)ipLoc_.lat, (double)ipLoc_.lon);
    }
    return;
  }

  city::City c{};
  if (!city::getSelected(c)) {
    std::snprintf(c.id, sizeof(c.id), "beijing");
    std::snprintf(c.name, sizeof(c.name), "北京");
    c.latitude = 39.9042f;
    c.longitude = 116.4074f;
  }
  const bool changed = std::strcmp(c.id, cityId_) != 0;
  std::snprintf(cityId_, sizeof(cityId_), "%s", c.id);
  cityLat_ = c.latitude;
  cityLon_ = c.longitude;
  std::snprintf(overlayData_.city, sizeof(overlayData_.city), "%s",
                c.name[0] ? c.name : "Earth");
  overlayData_.hasCity = true;

  const char latDir = cityLat_ >= 0.0f ? 'N' : 'S';
  const char lonDir = cityLon_ >= 0.0f ? 'E' : 'W';
  std::snprintf(overlayData_.coords, sizeof(overlayData_.coords),
                "%.2f\xC2\xB0 %c   %.2f\xC2\xB0 %c", std::fabs(cityLat_), latDir,
                std::fabs(cityLon_), lonDir);

  weather::Report rep;
  if (weather::cacheGet(c.id, rep) && rep.valid) {
    timezoneMin_ = rep.utcOffsetMin;
    haveTimezone_ = true;
  } else {
    haveTimezone_ = false;
  }

  if (changed) {
    computeBaseView();
  }
}

void EarthScene::computeBaseView() {
  // Satellite-style view: the Earth spins around its polar axis (spinYaw),
  // the camera orbits at (camYaw, camPitch). Spin the city longitude to +Z
  // and place the camera at the city's latitude so it starts centred.
  baseCamYaw_ = 0.0f;
  baseCamPitch_ = clampf(cityLat_ * earth::kDeg2Rad, -1.30f, 1.30f);
  spinYaw_ = wrapPi(-cityLon_ * earth::kDeg2Rad);
}

void EarthScene::refreshTime() {
  std::tm tm{};
  bool ok = false;
  if (haveTimezone_) {
    const std::time_t now = std::time(nullptr);
    const std::time_t local = now + (std::time_t)timezoneMin_ * 60;
    if (const std::tm *g = std::gmtime(&local)) { tm = *g; ok = true; }
    ok = ok && tm.tm_year >= 2024 - 1900;
    const int off = timezoneMin_ * 60;
    const bool neg = off < 0;
    const int a = neg ? -off : off;
    std::snprintf(overlayData_.tz, sizeof(overlayData_.tz), "UTC%s%02d:%02d",
                  neg ? "-" : "+", a / 3600, (a % 3600) / 60);
  } else {
    ok = platform::localTime(tm);
    overlayData_.tz[0] = 0;
  }
  overlayData_.localValid = ok;
  if (ok) {
    std::snprintf(overlayData_.time, sizeof(overlayData_.time), "%02d:%02d:%02d",
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    std::snprintf(overlayData_.date, sizeof(overlayData_.date), "%04d-%02d-%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
  } else {
    overlayData_.time[0] = 0;
    overlayData_.date[0] = 0;
  }
}

void EarthScene::update(float dt) {
  if (!ready_) return;
  const float step = clampf(dt, 0.0f, 0.1f);
  time_ += step;
  refreshTimer_ += step;
  if (refreshTimer_ >= 0.25f) {
    refreshTimer_ = 0.0f;
    earth_geo::Location ipLoc;
    if (earth_geo::take(ipLoc)) {
      ipLoc_ = ipLoc;
      ipValid_ = true;
      refreshLocation();
      refreshTime();
    } else {
      refreshLocation();
      refreshTime();
    }
  }

  if (autoRotate_ && step > 0.0f) {
    spinYaw_ = wrapPi(spinYaw_ + kAutoRotateSpeed * step);
  }
  cloudDrift_ = std::fmod(cloudDrift_ + 0.010f * step, kTwoPi);

  const float camYaw = baseCamYaw_ + orbitYaw_;
  const float camPitch = clampf(baseCamPitch_ + orbitPitch_, -kPitchLimit, kPitchLimit);

  // Sun direction follows the real UTC clock set by SNTP. Until the clock has
  // been synchronised (year >= 2024) the last valid direction (or a neutral
  // equinox noon fallback) is kept, and the overlay shows "time not synced".
  const std::time_t now = std::time(nullptr);
  std::tm utc{};
  if (const std::tm *g = std::gmtime(&now)) utc = *g;
  if (utc.tm_year >= 2024 - 1900) {
    const int dayOfYear = utc.tm_yday + 1;
    const double hours = utc.tm_hour + utc.tm_min / 60.0 + utc.tm_sec / 3600.0;
    const earth::SubsolarPoint sun = earth::computeSubsolarPoint(dayOfYear, hours);
    toSunModel_ = earth::latLonToUnit(sun.declinationDeg, sun.subsolarLonDeg);
    sunValid_ = true;
  } else if (!sunValid_) {
    const earth::SubsolarPoint fallback = earth::computeSubsolarPoint(80, 12.0);
    toSunModel_ = earth::latLonToUnit(fallback.declinationDeg, fallback.subsolarLonDeg);
  }

  overlayData_.autoRotate = autoRotate_;
  hud_.setData(overlayData_);
  if (hud_.tick(step)) {
    std::printf("earth: overlay off (auto close)\n");
  }
  markerVisible_ = false;
  renderer_.projectLatLon(cityLat_, cityLon_, spinYaw_, camYaw, camPitch,
                          kDefaultDistance, markerX_, markerY_, markerVisible_);
  renderer_.beginFrame(spinYaw_, camYaw, camPitch, kDefaultDistance, toSunModel_,
                       cloudDrift_);
}

void EarthScene::drawMarker(shapoco::gfx2d::Graphics2D &g) const {
  if (!markerVisible_) return;
  const float pulse = 0.5f + 0.5f * std::sin(time_ * 2.6f);
  const float ringR = 7.0f + 4.0f * pulse;
  g.fillCircleRing({markerX_, markerY_}, ringR, 1.5f,
                   g2::makeColor(255, 205, 110, (int)(90.0f + 80.0f * (1.0f - pulse))));
  g.fillCircle({markerX_, markerY_}, 5.5f, g2::makeColor(8, 12, 22, 220));
  g.fillCircle({markerX_, markerY_}, 3.2f, g2::makeColor(255, 200, 92, 255));
  g.fillCircle({markerX_, markerY_}, 1.3f, g2::makeColor(255, 250, 232, 255));
}

void EarthScene::draw(g2::Graphics2D &g, int y, int rows, int core) {
  if (!ready_) return;
  g.setBlendMode(g2::BlendMode::ALPHA);
  g.setOpacity(255);
  g.setAntialias(false);
  g.fillRect(0, y, width_, rows, g2::makeColor(3, 7, 15, 255));
  // Project the celestial sphere through the current satellite camera view.
  const g3::mat4f &view = renderer_.viewMatrix();
  const float focal = renderer_.focalPx();
  const float cx = width_ * 0.5f, cy = height_ * 0.5f;
  for (int i = 0; i < kStarCount; ++i) {
    const Star &st = stars_[i];
    const g3::vec3f v = view.transformDir(st.dir);
    if (v.z > -0.10f) continue;  // behind the camera
    const float inv = 1.0f / -v.z;
    const int sx = static_cast<int>(std::lround(cx + focal * v.x * inv));
    const int sy = static_cast<int>(std::lround(cy - focal * v.y * inv));
    if (sx < 0 || sx >= width_ || sy < y || sy >= y + rows) continue;
    g.fillRect(sx, sy, st.size, st.size, g2::makeColor(st.r, st.g, st.b, 255));
  }
  renderer_.renderStrip(g, y, rows, core);
  drawMarker(g);
  hud_.draw(g, y, rows);
}

}  // namespace app
