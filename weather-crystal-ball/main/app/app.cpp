// The application: a snow globe on a round 360x360 screen, seen from above.
// Before Wi-Fi provisioning only a plain white screen with the centered URL is
// drawn; once station mode connects, the main snowglobe scene appears. Weather
// for the selected city comes from the Open-Meteo cache (falling back to
// defaultWeather()); the IMU through app::setImu tilts gravity and shakes
// the snow up. The diorama is a registered model (model.hpp), a cottage first.
//
// Commands (app::hooks.command; -x of the preview, serial console later):
//   model [NAME]        select the diorama model (house | dog | tree | standee)
//   image [next|prev|N] select a standee gallery image (short TouchKey press
//                       with the HUD hidden = next image, cyclic)
//   time [NAME]         dawn | day | dusk | night | next (manual until auto changes)
//   season [NAME]       spring | summer | autumn | winter | next
//                       (TouchKey: single=HUD on/off, long 3s=reset camera view)
//   sky NAME            clear | partly-cloudy | cloudy | fog | light-snow |
//                       snow | heavy-snow | sleet | rain | thunder
//   wind MPS DEG        winding in m/s and direction it comes FROM (degrees)
//   temp C              air temperature
//   hour H [M]          local time
//   sim                 back to the default weather
//   shake [0..1]        simulate a shake
//   imu AX AY AZ        feed an accelerometer sample (g); "imu off" stops
//   hud [off|next|prev|city NAME]  show/hide the glass HUD or pick a city
//                       (switching the city also drives the globe's weather
//                       from that city's current-hour forecast)
//   stats               print fps, flakes, weather

// When the clock and the selected city's report are available, the time of
// day (dawn -> day -> dusk -> night) follows the city's local time and
// sunrise/sunset. Without them the globe stays at night.

#include "app.hpp"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <new>

#include "city_store.hpp"
#include "features.hpp"
#include "hud.hpp"
#include "imu_orientation.hpp"
#include "json_lite.hpp"
#include "model.hpp"
#include "network.hpp"
#include "orbit_camera.hpp"
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
#include "provision_scene.hpp"
#endif
#include "storage.hpp"
#include "weather_service.hpp"
// Only the Kconfig-selected diorama model is compiled into the firmware.
#if CONFIG_SNOWGLOBE_MODEL_EARTH
// Earth mode compiles no diorama model.
#elif defined(CONFIG_SNOWGLOBE_MODEL_DOG)
#include "model_dog.hpp"
#elif defined(CONFIG_SNOWGLOBE_MODEL_TREE)
#include "model_tree.hpp"
#elif defined(CONFIG_SNOWGLOBE_MODEL_STANDEE)
#include "model_standee.hpp"
#else
#include "model_house.hpp"
#endif
#if defined(CONFIG_SNOWGLOBE_MODEL_DOG)
#include "dog_bubble.hpp"
#endif
#include "snowglobe.hpp"
#if CONFIG_SNOWGLOBE_MODEL_EARTH
#include "earth_scene.hpp"
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
#include "text_scene.hpp"
#include "text_store.hpp"
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
#include "timed_text.hpp"
#endif

namespace app {

namespace {

SnowGlobe globe;
Hud hud;
#if CONFIG_SNOWGLOBE_MODEL_EARTH
EarthScene earth;
bool earthReady = false;
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
TextScene textScene;
bool textReady = false;
std::atomic<bool> textPlayReq{false};
std::atomic<bool> textStopReq{false};
#endif
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
ProvisionScene provision;
#endif
OrbitController orbitCam;
bool ready = false;
bool hudReady = false;
bool provReady = false;
enum class Scene { Provisioning, Connecting, Main };
Scene scene = Scene::Provisioning;
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
bool loggedRealWeather = false;
#endif
int startHour = 21, startMinute = 30;

// Pending resource selection requested from the web portal / CLI (applied on
// the render task in update()). Protected by a tiny spin lock because the
// HTTP server task writes it while the render task consumes it.
struct PendingSelect {
  bool valid = false;
  ResourceKind kind = ResourceKind::Model;
  char id[64] = {};
};
std::atomic<bool> pendingLock{false};
PendingSelect pendingSelect;
uint32_t lastStorageRev = 0;

void lockPending() {
  while (pendingLock.exchange(true, std::memory_order_acquire)) {
  }
}
void unlockPending() { pendingLock.store(false, std::memory_order_release); }

void setPendingSelect(ResourceKind kind, const char *id) {
  lockPending();
  pendingSelect.valid = true;
  pendingSelect.kind = kind;
  std::snprintf(pendingSelect.id, sizeof(pendingSelect.id), "%s", id ? id : "");
  unlockPending();
}

// The single diorama model compiled into this firmware (Kconfig choice
// SNOWGLOBE_MODEL under "Diorama model compiled into the firmware").
const ModelDescriptor *compiledModelDescriptor() {
#if CONFIG_SNOWGLOBE_MODEL_EARTH
  return nullptr;
#elif defined(CONFIG_SNOWGLOBE_MODEL_DOG)
  return &dogModelDescriptor();
#elif defined(CONFIG_SNOWGLOBE_MODEL_TREE)
  return &treeModelDescriptor();
#elif defined(CONFIG_SNOWGLOBE_MODEL_STANDEE)
  return &standeeModelDescriptor();
#else
  return &houseModelDescriptor();
#endif
}

const char *bootDefaultModelId() {
  const ModelDescriptor *d = compiledModelDescriptor();
  return d && d->id ? d->id : "house";
}

// Compiled model lookup. Only the Kconfig-selected implementation is linked;
// its runtime availability is still controlled by the manifest file
// /littlefs/model/<id>.json (data/model/<id>.json in the littlefs image).
const ModelDescriptor *builtinModelFor(const char *id) {
  if (!id || !*id) return nullptr;
  const ModelDescriptor *d = compiledModelDescriptor();
  if (d && d->id && !std::strcmp(d->id, id)) return d;
  return nullptr;
}

// Rescan /littlefs/model/*.json and rebuild the model registry. The file name
// stem is the model id (house / dog / tree / standee); the optional JSON body
// may override the display title: {"title":"雪屋"}.
void rescanModels() {
  clearModels();
  char files[16][storage::kMaxName];
  const int n = storage::listFiles("/model", ".json", files, 16);
  int ignored = 0;
  for (int i = 0; i < n; i++) {
    char id[32] = {};
    std::snprintf(id, sizeof(id), "%s", files[i]);
    char *dot = std::strrchr(id, '.');
    if (dot) *dot = 0;
    const ModelDescriptor *builtin = builtinModelFor(id);
    if (!builtin) {
      // The littlefs image ships manifests for every model, but only the
      // Kconfig-selected one is linked in; ignore the rest quietly.
      ignored++;
      continue;
    }
    char title[64] = {};
    std::snprintf(title, sizeof(title), "%s",
                  builtin->title && *builtin->title ? builtin->title : builtin->id);
    char rel[128];
    std::snprintf(rel, sizeof(rel), "/model/%s", files[i]);
    char text[512];
    size_t len = 0;
    if (storage::readText(rel, text, sizeof(text), &len) && len > 0) {
      json_lite::Document *doc = new (std::nothrow) json_lite::Document();
      if (doc) {
        if (doc->parse(text, len) && doc->root &&
            doc->root->type == json_lite::Node::OBJECT) {
          const char *t = doc->string(doc->get(doc->root, "title"), nullptr);
          if (t && *t) std::snprintf(title, sizeof(title), "%s", t);
        }
        delete doc;
      }
    }
    ModelDescriptor d = {builtin->id, title, builtin->create};
    registerModel(d);
  }
  if (modelCount() == 0) {
    // Littlefs image without the compiled model's manifest: keep the globe usable.
    const ModelDescriptor *fallback = compiledModelDescriptor();
    if (fallback) registerModel(*fallback);
    std::printf("snowglobe: no manifest for compiled model, falling back to %s\n",
                bootDefaultModelId());
  }
  std::printf("snowglobe: %d model(s) available from /model (%d manifest(s) for uncompiled models ignored)\n",
              modelCount(), ignored);
}

// --- IMU sample ring (single producer: the board's 100 Hz IMU task) --------
// The render loop runs at ~12-20 fps, so a single "latest sample" would alias
// most hand-shake acceleration peaks away. The producer appends every sample
// to a small ring; updatePerturb() drains the batch and looks at its peaks.
constexpr int kImuRing = 16;
constexpr int kImuBatchMax = 16;
ImuSample imuRing[kImuRing];
std::atomic<uint32_t> imuWritten{0};  // total samples published
uint32_t imuReadPos = 0;              // consumer cursor (render task only)

void publishImu(const ImuSample &s) {
  const uint32_t w = imuWritten.load(std::memory_order_relaxed);
  imuRing[w % (uint32_t)kImuRing] = s;
  imuWritten.store(w + 1, std::memory_order_release);
}

// Copy the samples published since the last call (at most max, newest kept).
int readImuBatch(ImuSample *out, int max) {
  const uint32_t w = imuWritten.load(std::memory_order_acquire);
  uint32_t r = imuReadPos;
  if (w == r) return 0;
  if (w - r > (uint32_t)kImuRing) r = w - (uint32_t)kImuRing;  // overrun
  int n = 0;
  while (r != w && n < max) {
    out[n++] = imuRing[r % (uint32_t)kImuRing];
    r++;
  }
  imuReadPos = w;
  return n;
}

// Newest sample without advancing the batch cursor (orbit camera).
bool readImu(ImuSample &out) {
  const uint32_t w = imuWritten.load(std::memory_order_acquire);
  if (w == 0) return false;
  out = imuRing[(w - 1) % (uint32_t)kImuRing];
  return true;
}

// --- State ------------------------------------------------------------------
Weather weather;      // the weather shown now
WeatherFx fx;         // its effect on the globe
Weather editWeather;  // editable copy for the commands
bool manualWeather = false;  // serial sky/temp/wind/hour override until "sim"
float simClock = 0.0f;
bool manualTimeSlot = false;
int lastAutoTimeSlot = -1;

// Time of day used when the Time feature is disabled (Kconfig choice under
// "Feature switches"). The serial command "time <slot>" can still override it.
#if !CONFIG_SNOWGLOBE_FEATURE_TIME
#if defined(CONFIG_SNOWGLOBE_FIXED_TIME_DAWN)
constexpr int kFixedTimeSlot = 0;
#elif defined(CONFIG_SNOWGLOBE_FIXED_TIME_DUSK)
constexpr int kFixedTimeSlot = 2;
#elif defined(CONFIG_SNOWGLOBE_FIXED_TIME_NIGHT)
constexpr int kFixedTimeSlot = 3;
#else
constexpr int kFixedTimeSlot = 1;  // day
#endif
#endif

Perturb perturb;  // gravity/spin for the snow
float imuWeight = 0.0f;
float shakeCooldown = 0.0f;
ImuSample imuLast;
int gDogHour = 12;  // local hour for day/night dog behaviour

// Forward an interaction event (IMU gesture / TouchKey) to the active model.
void sendModelInput(ModelGesture g, float strength, float value = 0.0f) {
  const Model *m = modelAt(globe.modelIndex());
  if (!m) return;
  ModelInput in;
  in.gesture = g;
  in.strength = strength;
  in.value = value;
  in.hour = (float)gDogHour;
  m->onInput(in);
}

// Forward a voice event (wake word or a spoken command name) to the model.
void sendModelVoice(ModelGesture g, float strength, const char *command) {
  const Model *m = modelAt(globe.modelIndex());
  if (!m) return;
  ModelInput in;
  in.gesture = g;
  in.strength = strength;
  in.hour = (float)gDogHour;
  std::snprintf(in.command, sizeof(in.command), "%s", command ? command : "");
  m->onInput(in);
}

// Stats
float statsSince = 0;
int frames = 0;
float fps = 0;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }
inline float ease(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
inline float smoothFrom(float a, float b, float x) { return ease((x - a) / (b - a)); }

// Weather shown by the globe: real Open-Meteo data for the selected city when
// the network task has cached a report, otherwise the default snowy evening.
Weather snowOnlyWeather() {
  Weather w = defaultWeather();
  w.sky = Sky::Snow;
  w.tempC = -4.0f;
  w.humidity = 0.85f;
  w.windMps = 2.0f;
  w.windFromDeg = 250.0f;
  w.valid = true;
  return w;
}

void updateWeatherSource() {
  // A manual override from the serial console (sky/temp/wind/hour) wins until
  // the user runs "sim" or selects/edits a city; without this the cached
  // report would overwrite it every frame.
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
  static uint32_t lastCityRev = 0;
  const uint32_t cityRev = city::revision();
  if (cityRev != lastCityRev) {
    lastCityRev = cityRev;
    manualWeather = false;
  }
#endif
  if (manualWeather) return;
#if CONFIG_SNOWGLOBE_SNOW_ONLY
  // Snow-only build switch: always snowing, no weather data at all.
  weather = snowOnlyWeather();
  editWeather = weather;
#elif CONFIG_SNOWGLOBE_FEATURE_WEATHER
  city::Snapshot cs;
  city::snapshot(cs);
  weather::Report rep;
  if (cs.selectedId[0] && weather::cacheGet(cs.selectedId, rep) && rep.valid) {
    weather = rep.current;
    editWeather = weather;
    if (!loggedRealWeather) {
      loggedRealWeather = true;
      std::printf("snowglobe: weather from %s for city %s: %s %.1f C\n",
                  net::weatherProviderName(), cs.selectedId,
                  skyName(weather.sky), (double)weather.tempC);
    }
  } else {
    weather = defaultWeather();
    editWeather = weather;
    editWeather.valid = true;
    static bool loggedDefaultWeather = false;
    if (!loggedDefaultWeather) {
      loggedDefaultWeather = true;
      std::printf("snowglobe: default weather %s %.1f C\n",
                  skyName(weather.sky), (double)weather.tempC);
    }
  }
#else
  // Weather feature disabled: no provider data reaches the globe.
  weather = defaultWeather();
  editWeather = weather;
  editWeather.valid = true;
#endif
  fx = weatherToFx(weather);
}

#if CONFIG_SNOWGLOBE_FEATURE_TIME
bool selectedWeatherReport(weather::Report &rep) {
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
  city::Snapshot cs;
  city::snapshot(cs);
  return cs.selectedId[0] && weather::cacheGet(cs.selectedId, rep) && rep.valid;
#else
  (void)rep;
  return false;
#endif
}

bool cityLocalTime(int utcOffsetMin, std::tm &out) {
  const std::time_t now = std::time(nullptr);
  if (now < 1700000000 || utcOffsetMin < -12 * 60 || utcOffsetMin > 14 * 60) {
    return false;
  }
  const std::time_t localNow =
      now + static_cast<std::time_t>(utcOffsetMin) * 60;
  if (!gmtime_r(&localNow, &out)) return false;
  return out.tm_year >= 2024 - 1900;
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_TIME

#if CONFIG_SNOWGLOBE_TEST_MODE
// Test mode demo cities: 8 different weather types and all 4 time slots.
struct TestCityDef {
  const char *name;
  Sky sky;
  float tempC, humidity, windMps, windFromDeg;
  int slot;  // 0 dawn, 1 day, 2 dusk, 3 night
  int hour, minute;
};
const TestCityDef kTestCities[] = {
    {"北京", Sky::Clear, 12.0f, 0.42f, 2.0f, 240.0f, 1, 12, 0},         // 晴 · 白天
    {"拉萨", Sky::PartlyCloudy, 6.0f, 0.35f, 4.0f, 270.0f, 0, 6, 30},    // 多云 · 黎明
    {"上海", Sky::Cloudy, 15.0f, 0.72f, 3.5f, 120.0f, 2, 17, 40},        // 阴 · 黄昏
    {"哈尔滨", Sky::HeavySnow, -16.0f, 0.85f, 5.0f, 330.0f, 3, 21, 30},  // 大雪 · 夜晚
    {"广州", Sky::Rain, 22.0f, 0.90f, 4.5f, 160.0f, 1, 14, 0},           // 雨 · 白天
    {"厦门", Sky::Thunder, 25.0f, 0.92f, 6.0f, 150.0f, 3, 23, 10},       // 雷暴 · 夜晚
    {"乌鲁木齐", Sky::LightSnow, -5.0f, 0.75f, 3.0f, 300.0f, 0, 7, 0},   // 小雪 · 黎明
    {"三亚", Sky::LightRain, 26.0f, 0.85f, 3.5f, 180.0f, 2, 18, 0},      // 小雨 · 黄昏
};
constexpr int kTestCityCount = (int)(sizeof(kTestCities) / sizeof(kTestCities[0]));

// Season shown by test mode at boot: a compile-time choice in Kconfig
// (SNOWGLOBE_TEST_SEASON_*), winter by default (the normal boot season).
#if defined(CONFIG_SNOWGLOBE_TEST_SEASON_SPRING)
constexpr Season kTestSeason = Season::Spring;
#elif defined(CONFIG_SNOWGLOBE_TEST_SEASON_SUMMER)
constexpr Season kTestSeason = Season::Summer;
#elif defined(CONFIG_SNOWGLOBE_TEST_SEASON_AUTUMN)
constexpr Season kTestSeason = Season::Autumn;
#else
constexpr Season kTestSeason = Season::Winter;
#endif

Weather testWeatherFor(int idx) {
  if (idx < 0 || idx >= kTestCityCount) idx = 0;
  const TestCityDef &d = kTestCities[idx];
  Weather w;
  w.sky = d.sky;
  w.tempC = d.tempC;
  w.humidity = d.humidity;
  w.windMps = d.windMps;
  w.windFromDeg = d.windFromDeg;
  w.hour = d.hour;
  w.minute = d.minute;
  w.sunriseMin = 6 * 60;
  w.sunsetMin = 18 * 60;
  w.valid = true;
  return w;
}
#endif

#if CONFIG_SNOWGLOBE_FEATURE_TIME
int autoTimeSlotFor(const weather::Report &rep, const std::tm &tm) {
  int rise = 7 * 60 + 20;
  int set = 17 * 60 + 10;
  if (rep.valid) {
    const int r = rep.current.sunriseMin;
    const int s = rep.current.sunsetMin;
    if (r >= 0 && r < 24 * 60 && s >= 0 && s < 24 * 60 && r != s) {
      rise = r;
      set = s;
    }
  }
  constexpr int kTwilightMin = 45;
  constexpr int kDayMin = 24 * 60;
  const int m = tm.tm_hour * 60 + tm.tm_min;
  const auto inWindow = [m](int start, int len) {
    int d = (m - start) % kDayMin;
    if (d < 0) d += kDayMin;
    return d < len;
  };
  if (inWindow(rise - kTwilightMin, kTwilightMin * 2)) return 0;  // dawn
  if (inWindow(set - kTwilightMin, kTwilightMin * 2)) return 2;   // dusk
  int sinceRise = (m - rise) % kDayMin;
  if (sinceRise < 0) sinceRise += kDayMin;
  const int dayLen = ((set - rise) % kDayMin + kDayMin) % kDayMin;
  return sinceRise < dayLen ? 1 : 3;  // day / night
}
#endif  // CONFIG_SNOWGLOBE_FEATURE_TIME

int currentAutoTimeSlot() {
#if CONFIG_SNOWGLOBE_FEATURE_TIME
  weather::Report rep;
  std::tm tm = {};
  if (selectedWeatherReport(rep) && cityLocalTime(rep.utcOffsetMin, tm)) {
    return autoTimeSlotFor(rep, tm);
  }
  // SNTP synced but weather has not arrived yet: use the device clock (CST-8)
  // and the default sunrise/sunset.
  if (net::timeSynced() && platform::localTime(tm)) {
    weather::Report def;
    return autoTimeSlotFor(def, tm);
  }
  return 1;  // default before time/weather is known: daytime
#else
  return kFixedTimeSlot;
#endif
}

// Inertial disturbance + gesture detection from the IMU batch.
//
// The board publishes samples at ~100 Hz into the ring; each frame drains the
// samples that arrived since the last frame. The strongest transient in the
// batch drives the continuous shake force, the newest sample drives gravity /
// spin, and the gesture detector looks at the *peaks* over the batch so a hand
// shake is never missed just because its peak fell between two frames.
void updatePerturb(float dt) {
  static float gSlow[3] = {0.0f, 1.0f, 0.0f};
  static bool gSlowInit = false;
  perturb.drag = 1.7f;  // reference air drag coefficient (1/s)

  ImuSample batch[kImuBatchMax];
  const int bn = readImuBatch(batch, kImuBatchMax);
  if (bn <= 0 || !batch[bn - 1].valid) {
    // No usable sample this frame (sensor absent or task stalled): fade the
    // inertial terms out; without any valid sample gravity points down.
    const float kf = dt > 0 ? std::exp(-dt * 10.0f) : 0.0f;
    perturb.shakeForceX *= kf;
    perturb.shakeForceY *= kf;
    perturb.shakeForceZ *= kf;
    if (!imuLast.valid) {
      perturb.gx = lerpf(perturb.gx, 0.0f, dt > 0 ? 1.0f - std::exp(-dt * 6.0f) : 1.0f);
      perturb.gy = lerpf(perturb.gy, 1.0f, dt > 0 ? 1.0f - std::exp(-dt * 6.0f) : 1.0f);
      perturb.gravity = 1.0f;
      perturb.spin *= dt > 0 ? std::exp(-dt * 8.0f) : 0.0f;
      gSlowInit = false;
      imuWeight = 0.0f;
    }
    return;
  }

  const ImuSample s = batch[bn - 1];
  float amagMax = 0.0f, amagMin = 1e9f, gmagMax = 0.0f, gzPeak = 0.0f;
  for (int i = 0; i < bn; i++) {
    const ImuSample &b = batch[i];
    if (!b.valid) continue;
    const float am = std::sqrt(b.ax * b.ax + b.ay * b.ay + b.az * b.az);
    const float gm = std::sqrt(b.gx * b.gx + b.gy * b.gy + b.gz * b.gz);
    if (am > amagMax) amagMax = am;
    if (am < amagMin) amagMin = am;
    if (gm > gmagMax) gmagMax = gm;
    if (std::fabs(b.gz) > std::fabs(gzPeak)) gzPeak = b.gz;
  }
  if (amagMax <= 0.0f) {
    amagMax = amagMin = std::sqrt(s.ax * s.ax + s.ay * s.ay + s.az * s.az);
    gmagMax = std::sqrt(s.gx * s.gx + s.gy * s.gy + s.gz * s.gz);
    gzPeak = s.gz;
  }

  if (!gSlowInit) {
    gSlow[0] = s.ax; gSlow[1] = s.ay; gSlow[2] = s.az;
    gSlowInit = true;
  }
  const float kSlow = dt > 0 ? 1.0f - std::exp(-dt / 0.6f) : 1.0f;
  gSlow[0] += (s.ax - gSlow[0]) * kSlow;
  gSlow[1] += (s.ay - gSlow[1]) * kSlow;
  gSlow[2] += (s.az - gSlow[2]) * kSlow;

  // Strongest linear transient in this batch (motion right -> particles lag
  // left) mapped onto SnowGlobe 3D axes (gx->world X, gy->world Z).
  float devMax = 0.0f;
  float dgx = 0.0f, dgy = 0.0f, dgz = 0.0f;
  for (int i = 0; i < bn; i++) {
    const ImuSample &b = batch[i];
    if (!b.valid) continue;
    const float dx = b.ax - gSlow[0], dy = b.ay - gSlow[1], dz = b.az - gSlow[2];
    const float d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > devMax) {
      devMax = d2;
      dgx = dx; dgy = dy; dgz = dz;
    }
  }
  const float tfx = clampf(dgx * 12.0f, -12.0f, 12.0f);
  const float tfz = clampf(dgy * 12.0f, -12.0f, 12.0f);
  const float tfy = clampf(-dgz * 9.0f, -10.0f, 10.0f);
  const float kf = dt > 0 ? 1.0f - std::exp(-dt / 0.05f) : 1.0f;
  perturb.shakeForceX = lerpf(perturb.shakeForceX, tfx, kf);
  perturb.shakeForceY = lerpf(perturb.shakeForceY, tfy, kf);
  perturb.shakeForceZ = lerpf(perturb.shakeForceZ, tfz, kf);
  imuLast = s;

  const float ax = s.ax, ay = s.ay;
  const float plane = std::sqrt(ax * ax + ay * ay);
  const float w = smoothFrom(0.10f, 0.50f, plane);
  // Accelerometer reads +1 g "up" when flat; tilted, its in-plane part shows
  // which way is downhill.
  float tx = 0.0f, ty = 1.0f;
  if (plane > 0.001f) {
    tx = lerpf(0.0f, ax / plane, w);
    ty = lerpf(1.0f, ay / plane, w);
  }
  const float k = dt > 0 ? 1.0f - std::exp(-dt * 6.0f) : 1.0f;
  perturb.gx = lerpf(perturb.gx, tx, k);
  perturb.gy = lerpf(perturb.gy, ty, k);
  const float gl = std::sqrt(perturb.gx * perturb.gx + perturb.gy * perturb.gy);
  if (gl > 0.001f) {
    perturb.gx /= gl;
    perturb.gy /= gl;
  }
  perturb.gravity = 0.55f + 0.45f * (1.0f - w);  // tilted: flakes slide more than fall
  perturb.spin = lerpf(perturb.spin, gzPeak, dt > 0 ? 1.0f - std::exp(-dt * 7.0f) : 1.0f);
  imuWeight = w;

  // Mutex window: after one gesture fires, other gestures are ignored briefly
  // so a single motion (e.g. a shake) does not chain-trigger several events.
  static float gestureLock = 0.0f;
  if (dt > 0.0f && gestureLock > 0.0f) gestureLock -= dt;

  // Shake: a clear acceleration peak (>= ~1.45 g) or a fast rotation
  // (>= ~230 dps) fires the big shake. Thresholds are deliberately below
  // "violent": an ordinary hand shake peaks around 1.4-2.2 g.
  if (shakeCooldown <= 0.0f && (amagMax > 1.45f || gmagMax > 4.0f)) {
    const float s1 = clampf((amagMax - 1.25f) / 1.0f, 0.0f, 1.0f);
    const float s2 = clampf(gmagMax / 8.0f, 0.0f, 1.0f);
    const float str = clampf(0.35f + 0.65f * (s1 > s2 ? s1 : s2), 0.35f, 1.0f);
    globe.shake(str);
    sendModelInput(ModelGesture::Shake, str);
    shakeCooldown = 0.45f;
    gestureLock = 0.25f;
  }

  // --- Dog gestures (hysteresis + cooldowns + mutex window) ----------------
  static float gentleT = 0, tiltT = 0, spinT = 0, flipT = 0, stillT = 0;
  static float gentleCd = 0, tiltCd = 0, spinCd = 0, flipCd = 0, stillCd = 0;
  static float bounceT = 0, peakT = 0, bounceCd = 0;
  static int peakCount = 0;
  static bool peakOn = false;
  if (dt > 0.0f) {
    if (gentleCd > 0) gentleCd -= dt;
    if (tiltCd > 0) tiltCd -= dt;
    if (spinCd > 0) spinCd -= dt;
    if (flipCd > 0) flipCd -= dt;
    if (stillCd > 0) stillCd -= dt;
    if (bounceCd > 0) bounceCd -= dt;
  }
  // Gentle sway: small smooth motion, no sharp spikes (petting).
  const bool quiet = gmagMax < 2.2f && plane < 0.45f;
  if (quiet && amagMax > 1.06f && amagMax < 1.55f) gentleT += dt;
  else gentleT = 0.0f;
  if (gentleT > 0.55f && gentleCd <= 0.0f && shakeCooldown <= 0.0f &&
      gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Gentle, clampf((amagMax - 1.05f) / 0.5f, 0.2f, 1.0f));
    gentleT = 0.0f;
    gentleCd = 3.0f;
    gestureLock = 0.25f;
  }
  // Tilt hold: device held tilted for over a second.
  if (plane > 0.55f) tiltT += dt;
  else tiltT = 0.0f;
  if (tiltT > 1.0f && tiltCd <= 0.0f && gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Tilt, clampf((plane - 0.5f) / 0.6f, 0.2f, 1.0f), plane);
    tiltT = 0.0f;
    tiltCd = 3.0f;
    gestureLock = 0.25f;
  }
  // Spin around the screen axis.
  if (std::fabs(gzPeak) > 2.2f) spinT += dt;
  else spinT = 0.0f;
  if (spinT > 0.35f && spinCd <= 0.0f && gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Spin, clampf(std::fabs(gzPeak) / 6.0f, 0.3f, 1.0f), gzPeak);
    spinT = 0.0f;
    spinCd = 2.5f;
    gestureLock = 0.25f;
  }
  // Flipped over (screen facing down).
  if (s.az < -0.35f) flipT += dt;
  else flipT = 0.0f;
  if (flipT > 0.40f && flipCd <= 0.0f && gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Flip, 0.8f, s.az);
    flipT = 0.0f;
    flipCd = 4.0f;
    gestureLock = 0.30f;
  }
  // Rhythmic bounce: count vertical acceleration peaks.
  if (amagMax > 1.28f && !peakOn) {
    peakOn = true;
    peakCount++;
    peakT = 0.0f;
  }
  if (amagMin < 1.12f) peakOn = false;
  peakT += dt;
  bounceT += dt;
  (void)bounceT;
  if (peakT > 0.8f) peakCount = 0;
  if (peakCount >= 3 && bounceCd <= 0.0f && gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Bounce, clampf(0.4f + 0.15f * (float)peakCount, 0.4f, 1.0f));
    peakCount = 0;
    bounceCd = 2.5f;
    gestureLock = 0.25f;
  }
  // Stillness: lie down, then doze off.
  if (std::fabs(amagMax - 1.0f) < 0.08f && gmagMax < 0.8f && plane < 0.25f) stillT += dt;
  else stillT = 0.0f;
  if (stillT > 8.0f && stillCd <= 0.0f && gestureLock <= 0.0f) {
    sendModelInput(ModelGesture::Still, 1.0f, stillT);
    stillT = 0.0f;
    stillCd = 12.0f;
    gestureLock = 0.25f;
  }
}

void printStats() {
  std::printf("snowglobe: model %s, season %s, time %s, %d flakes, %s snow %.2f rain %.2f cloud %.2f fog %.2f wind (%.1f, %.1f) gust %.2f, %.1f fps, 3d %d tris (%d dropped)\n",
              globe.modelId(), globe.seasonName(), globe.timeSlotName(), globe.flakeCount(),
              skyName(weather.sky), fx.snowfall, fx.rainfall, fx.cloud, fx.fog,
              (double)fx.windX, (double)fx.windY, (double)fx.gust, (double)fps,
              globe.triangleCount(), globe.trianglesDropped());
}

// Serial weather commands. `manual` = keep this weather until "sim" or a
// city selection/edit clears the override; !manual = drop the override and go
// back to the automatic source (cached report / default weather).
void applyWeatherCommand(const Weather &w, bool manual) {
  if (!manual) {
    manualWeather = false;
    updateWeatherSource();
    return;
  }
  Weather next = w;
  next.valid = true;
  weather = next;
  editWeather = next;
  manualWeather = true;
  fx = weatherToFx(weather);
}

void command(const char *line) {
  char name[32] = {};
  float a = 0, b = 0, c = 0;
  if (std::sscanf(line, "model %31s", name) == 1) {
    if (!globe.setModelByName(name)) {
      std::printf("snowglobe: no model '%s'; models:", name);
      for (int i = 0; i < modelCount(); i++) {
        const Model *m = modelAt(i);
        if (m) std::printf(" %d %s", i, m->id());
      }
      std::printf("\n");
    } else {
      storage::setSelection("model", globe.modelId());
      std::printf("snowglobe: model %s\n", globe.modelId());
    }
  } else if (!std::strncmp(line, "model", 5) && (line[5] == 0 || line[5] == ' ')) {
    std::printf("snowglobe: models:");
    for (int i = 0; i < modelCount(); i++) {
      const Model *m = modelAt(i);
      if (m) std::printf(" %d %s", i, m->id());
    }
    std::printf(" (current %d %s)\n", globe.modelIndex(), globe.modelId());
  } else if (!std::strncmp(line, "image", 5) && (line[5] == 0 || line[5] == ' ')) {
    const Model *m = modelAt(globe.modelIndex());
    if (!m || m->imageCount() <= 0) {
      std::printf("snowglobe: no model image\n");
    } else {
      const int count = m->imageCount();
      const char *arg = line + 5;
      while (*arg == ' ') arg++;
      int idx = m->imageIndex();
      if (!*arg) {
        std::printf("snowglobe: image %d/%d %s\n", idx + 1, count,
                    m->imageName());
      } else if (!std::strcmp(arg, "next") || !std::strcmp(arg, "prev")) {
        const int dir = !std::strcmp(arg, "next") ? 1 : -1;
        idx = (idx + dir + count) % count;
        m->setImage(idx);
        std::printf("snowglobe: image %d/%d %s\n", idx + 1, count,
                    m->imageName());
      } else if (std::sscanf(arg, "%d", &idx) == 1 && idx >= 1 &&
                 idx <= count) {
        m->setImage(idx - 1);
        std::printf("snowglobe: image %d/%d %s\n", idx, count,
                    m->imageName());
      } else {
        std::printf("snowglobe: image [next|prev|1..%d] (%d images)\n", count,
                    count);
      }
    }
  } else if (std::sscanf(line, "time %31s", name) == 1) {
    if (!globe.setTimeSlotByName(name)) {
      std::printf("snowglobe: unknown time '%s'; times: dawn day dusk night next\n", name);
    } else {
      manualTimeSlot = true;
      lastAutoTimeSlot = currentAutoTimeSlot();
      std::printf("snowglobe: time %s (manual until auto slot changes)\n",
                  globe.timeSlotName());
    }
  } else if (!std::strncmp(line, "time", 4) && (line[4] == 0 || line[4] == ' ')) {
    const int autoSlot = currentAutoTimeSlot();
    static const char *kAutoNames[] = {"dawn", "day", "dusk", "night"};
    std::printf("snowglobe: time %s (%d/%d), auto %s%s\n", globe.timeSlotName(),
                globe.timeSlot(), SnowGlobe::TIME_COUNT, kAutoNames[autoSlot],
                manualTimeSlot ? " (manual)" : "");
  } else if (std::sscanf(line, "season %31s", name) == 1) {
    if (!globe.setSeasonByName(name)) {
      std::printf("snowglobe: unknown season '%s'; seasons: spring summer autumn winter next\n",
                  name);
    } else {
      std::printf("snowglobe: season %s\n", globe.seasonName());
    }
  } else if (!std::strncmp(line, "season", 6) && (line[6] == 0 || line[6] == ' ')) {
    std::printf("snowglobe: season %s (%d/%d)\n", globe.seasonName(), (int)globe.season(),
                SnowGlobe::SEASON_COUNT);
  } else if (std::sscanf(line, "sky %31s", name) == 1) {
    Sky sky;
    if (!parseSky(name, sky)) {
      std::printf("snowglobe: unknown sky '%s'\n", name);
    } else {
      Weather w = editWeather;
      w.sky = sky;
      w.valid = true;
      applyWeatherCommand(w, true);
      std::printf("snowglobe: sky %s\n", skyName(sky));
    }
  } else if (std::sscanf(line, "wind %f %f", &a, &b) >= 1) {
    Weather w = editWeather;
    w.windMps = a < 0 ? 0 : a;
    if (b) w.windFromDeg = b;
    std::printf("snowglobe: wind %.1f m/s from %.0f deg\n", (double)w.windMps, (double)w.windFromDeg);
    applyWeatherCommand(w, true);
  } else if (std::sscanf(line, "temp %f", &a) == 1) {
    Weather w = editWeather;
    w.tempC = a;
    std::printf("snowglobe: temp %.1f C\n", (double)w.tempC);
    applyWeatherCommand(w, true);
  } else if (std::sscanf(line, "hour %f %f", &a, &b) >= 1) {
    Weather w = editWeather;
    const int m = (int)(a * 60 + 0.5f + b);
    w.hour = ((m / 60) % 24 + 24) % 24;
    w.minute = ((m % 60) + 60) % 60;
    std::printf("snowglobe: time %02d:%02d\n", w.hour, w.minute);
    applyWeatherCommand(w, true);
  } else if (!std::strncmp(line, "sim", 3)) {
    Weather w = {};
    applyWeatherCommand(w, false);
    std::printf("snowglobe: default weather\n");
  } else if (std::sscanf(line, "shake %f", &a) == 1) {
    const float str = clampf(a, 0.0f, 1.0f);
    globe.shake(str);
    std::printf("snowglobe: shake %.2f\n", (double)str);
  } else if (!std::strncmp(line, "shake", 5)) {
    globe.shake(0.8f);
    std::printf("snowglobe: shake 0.80\n");
  } else if (!std::strncmp(line, "imu off", 7)) {
    ImuSample s = {};
    publishImu(s);
    std::printf("snowglobe: imu off\n");
  } else if (std::sscanf(line, "imu %f %f %f", &a, &b, &c) == 3) {
    ImuSample s = {};
    s.ax = a;
    s.ay = b;
    s.az = c;
    s.valid = true;
    publishImu(s);
    std::printf("snowglobe: imu accel (%.2f, %.2f, %.2f) g\n", (double)a, (double)b, (double)c);
  } else if (std::sscanf(line, "gyro %f %f %f", &a, &b, &c) == 3) {
    ImuSample s = imuLast;
    s.gx = a;  // rad/s in board frame
    s.gy = b;
    s.gz = c;
    s.valid = true;
    publishImu(s);
    std::printf("snowglobe: imu gyro (%.3f, %.3f, %.3f) rad/s\n", (double)a,
                (double)b, (double)c);
  } else if (!std::strncmp(line, "cam", 3)) {
    const char *arg = line + 3;
    while (*arg == ' ') arg++;
    if (!std::strcmp(arg, "reset")) {
      orbitCam.resetView();
      std::printf("snowglobe: camera reset\n");
    } else {
      std::printf("snowglobe: cam yaw %.2f deg, pitch %.2f deg, calibrated %d, "
                  "stationary %d, biasYaw %.3f deg/s\n",
                  (double)orbitCam.yawDeg(), (double)orbitCam.pitchDeg(),
                  orbitCam.calibrated() ? 1 : 0,
                  orbitCam.stationary() ? 1 : 0,
                  (double)orbitCam.biasYawDps());
    }
  } else if (!std::strncmp(line, "hud", 3) && (line[3] == 0 || line[3] == ' ')) {
    const char *arg = line + 3;
    while (*arg == ' ') arg++;
    if (!*arg) {
      hud.show();
      const char *city = hud.cityName();
      if (city[0]) std::printf("snowglobe: hud on, city %s\n", city);
      else std::printf("snowglobe: hud on\n");
    } else if (!std::strcmp(arg, "off")) {
      hud.hide();
      std::printf("snowglobe: hud off\n");
    } else if (!std::strcmp(arg, "next") || !std::strcmp(arg, "prev")) {
      hud.nextCity(!std::strcmp(arg, "next") ? 1 : -1);
      const char *city = hud.cityName();
      if (city[0]) std::printf("snowglobe: hud city %s\n", city);
      else std::printf("snowglobe: hud has no city (weather feature off)\n");
    } else if (std::sscanf(arg, "city %31s", name) == 1) {
      if (!hud.setCityByName(name)) {
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
        std::printf("snowglobe: no city '%s'; cities: BEIJING SHANGHAI CHENGDU HARBIN\n",
                    name);
#else
        std::printf("snowglobe: no city '%s' (weather feature off)\n", name);
#endif
      } else {
        std::printf("snowglobe: hud city %s\n", hud.cityName());
      }
    } else {
      std::printf("snowglobe: hud [off|next|prev|city NAME]\n");
    }
  } else if (!std::strncmp(line, "play", 4) && (line[4] == 0 || line[4] == ' ')) {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
    textPlay();
    std::printf("snowglobe: text overlay play (%d lines)\n", textScene.lineCount());
#else
    std::printf("snowglobe: text mode disabled\n");
#endif
  } else if (!std::strncmp(line, "text", 4) && (line[4] == 0 || line[4] == ' ')) {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
    const char *arg = line + 4;
    while (*arg == ' ') arg++;
    if (!*arg || !std::strcmp(arg, "status")) {
      std::printf("snowglobe: text %s, line %d/%d\n",
                  textScene.playing() ? "playing" : "idle",
                  textScene.currentLine() + 1, textScene.lineCount());
    } else if (!std::strcmp(arg, "play") || !std::strcmp(arg, "start")) {
      textPlay();
      std::printf("snowglobe: text play\n");
    } else if (!std::strcmp(arg, "stop")) {
      textStop();
      std::printf("snowglobe: text stop\n");
    } else if (!std::strcmp(arg, "reload")) {
      textScene.reload();
      std::printf("snowglobe: text reloaded (%d lines)\n", textScene.lineCount());
    } else {
      std::printf("snowglobe: text [play|stop|reload|status]\n");
    }
#else
    std::printf("snowglobe: text mode disabled\n");
#endif
  } else if (!std::strncmp(line, "timed", 5) && (line[5] == 0 || line[5] == ' ')) {
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
    const char *arg = line + 5;
    while (*arg == ' ') arg++;
    TimedTextConfig tc;
    timedText().get(tc);
    if (!std::strcmp(arg, "on")) {
      tc.enabled = true;
      timedText().set(tc);
      std::printf("snowglobe: timed text on (%d scheduled times, %u s)\n",
                  tc.count, (unsigned)tc.durationSec);
    } else if (!std::strcmp(arg, "off")) {
      tc.enabled = false;
      timedText().set(tc);
      std::printf("snowglobe: timed text off\n");
    } else if (!std::strcmp(arg, "show")) {
      timedText().triggerNext();
      char banner[TIMED_TEXT_MAX_BYTES] = {};
      float elapsed = 0.0f, duration = 0.0f;
      timedText().activeBanner(banner, sizeof(banner), elapsed, duration);
      std::printf("snowglobe: timed text show '%s'\n", banner);
    } else {
      std::printf("snowglobe: timed %s, %d scheduled times, %u s each\n",
                  tc.enabled ? "on" : "off", tc.count,
                  (unsigned)tc.durationSec);
    }
#else
    std::printf("snowglobe: timed text mode disabled\n");
#endif
  } else if (!std::strncmp(line, "dog", 3) && (line[3] == 0 || line[3] == ' ')) {
    const char *arg = line + 3;
    while (*arg == ' ') arg++;
    const Model *m = globe.activeModel();
    if (!*arg) {
      std::printf("snowglobe: model %s actions:", globe.modelId());
      if (m) {
        for (int i = 0; i < m->actionCount(); i++) std::printf(" %s", m->actionName(i));
      }
      std::printf("\n");
    } else if (!std::strcmp(arg, "mood")) {
      std::printf("snowglobe: dog mood %s\n", m ? m->moodName() : "--");
    } else if (!std::strcmp(arg, "status")) {
      std::printf("snowglobe: dog mood=%s behavior=%s posture=%s location=%s action=%s\n",
                  m ? m->moodName() : "--", m ? m->behaviorName() : "--",
                  m ? m->postureName() : "--", m ? m->locationName() : "--",
                  m ? m->currentAction() : "--");
    } else if (!std::strncmp(arg, "voice", 5) && (arg[5] == 0 || arg[5] == ' ')) {
      const char *v = arg + 5;
      while (*v == ' ') v++;
      if (!*v || !std::strcmp(v, "wake")) {
        sendModelVoice(ModelGesture::VoiceWake, 0.9f, "");
        std::printf("snowglobe: dog voice wake\n");
      } else if (!std::strcmp(v, "stop")) {
        sendModelVoice(ModelGesture::VoiceCommand, 0.9f, "none");
        std::printf("snowglobe: dog voice stop\n");
      } else {
        sendModelVoice(ModelGesture::VoiceCommand, 0.9f, v);
        std::printf("snowglobe: dog voice command '%s'\n", v);
      }
    } else if (!std::strcmp(arg, "double")) {
      sendModelInput(ModelGesture::KeyDouble, 0.9f);
      std::printf("snowglobe: dog double press (play)\n");
    } else if (!std::strncmp(arg, "gesture", 7) && (arg[7] == 0 || arg[7] == ' ')) {
      const char *g = arg + 7;
      while (*g == ' ') g++;
      ModelGesture mg = ModelGesture::Key;
      bool ok = true;
      if (!std::strcmp(g, "gentle")) mg = ModelGesture::Gentle;
      else if (!std::strcmp(g, "shake")) mg = ModelGesture::Shake;
      else if (!std::strcmp(g, "flick")) mg = ModelGesture::Flick;
      else if (!std::strcmp(g, "bounce")) mg = ModelGesture::Bounce;
      else if (!std::strcmp(g, "tilt")) mg = ModelGesture::Tilt;
      else if (!std::strcmp(g, "spin")) mg = ModelGesture::Spin;
      else if (!std::strcmp(g, "flip")) mg = ModelGesture::Flip;
      else if (!std::strcmp(g, "still")) mg = ModelGesture::Still;
      else if (!std::strcmp(g, "key")) mg = ModelGesture::Key;
      else ok = false;
      if (ok) {
        sendModelInput(mg, 0.8f);
        std::printf("snowglobe: dog gesture %s\n", g);
      } else {
        std::printf("snowglobe: unknown gesture '%s'\n", g);
      }
    } else if (!dogAction(arg)) {
      std::printf("snowglobe: model %s has no action '%s'\n", globe.modelId(), arg);
    } else {
      std::printf("snowglobe: dog action %s\n", arg);
    }
  } else if (!std::strncmp(line, "stats", 5)) {
    printStats();
  } else if (!std::strncmp(line, "help", 4)) {
    std::printf(
        "snowglobe commands: model [NAME] | image [next|prev|N] | time [dawn|day|dusk|night|next] |\n"
        "                   season [spring|summer|autumn|winter|next] | sky NAME |\n"
        "                   wind MPS DEG | temp C | hour H [M] | sim | shake [0..1] |\n"
        "                   imu AX AY AZ | imu off | gyro GX GY GZ | cam [reset] |\n"
        "                   hud [off|next|prev|city NAME] | stats |\n"
        "                   text [play|stop|reload] |\n"
        "                   timed [on|off|show] | dog [ACTION|mood|status|double|gesture NAME|voice [wake|ACTION]]\n"
        "keys: hidden: long 0.8s=HUD on (short no-op); HUD: short=city, 3s=IMU cal\n");
  } else {
    std::printf("snowglobe: unknown command: %s\n", line);
  }
}

}  // namespace

void setWeather(const Weather &w) { applyWeatherCommand(w, true); }

bool netBusy() { return net::networkBusy(); }

bool setModel(const char *nameOrId) { return globe.setModelByName(nameOrId); }

bool requestResourceSelect(ResourceKind kind, const char *id) {
  if (!id || !*id) return false;
  setPendingSelect(kind, id);
  return true;
}

bool setSeason(const char *nameOrNext) { return globe.setSeasonByName(nameOrNext); }

void setImu(const ImuSample &s) { publishImu(s); }

void textPlay() {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  textStopReq.store(false, std::memory_order_relaxed);
  textPlayReq.store(true, std::memory_order_relaxed);
#endif
}

void textStop() {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  textPlayReq.store(false, std::memory_order_relaxed);
  textStopReq.store(true, std::memory_order_relaxed);
#endif
}

bool textPlaying() {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  return textReady && textScene.playing();
#else
  return false;
#endif
}

int textCurrentLine() {
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  return textReady ? textScene.currentLine() : -1;
#else
  return -1;
#endif
}

bool dogAction(const char *name) { return globe.modelAction(name); }

const char *dogModelName() { return globe.modelId(); }
const char *activeModeId() {
#if CONFIG_SNOWGLOBE_MODEL_EARTH
  return "earth";
#else
  return globe.modelId();
#endif
}

int dogActionCount() {
  const Model *m = globe.activeModel();
  return m ? m->actionCount() : 0;
}

const char *dogActionName(int index) {
  const Model *m = globe.activeModel();
  return m ? m->actionName(index) : "";
}

int activeModelImageCount() {
  const Model *m = globe.activeModel();
  return m ? m->imageCount() : 0;
}

int activeModelImageIndex() {
  const Model *m = globe.activeModel();
  return m ? m->imageIndex() : -1;
}

const char *activeModelImageName(int index) {
  const Model *m = globe.activeModel();
  return m ? m->imageNameAt(index) : "";
}

void setup(int width, int height) {
  if (LOG_SECONDS > 0.0f) std::printf("snowglobe: init %dx%d\n", width, height);

  // Orbit camera mounting follows the Kconfig IMU orientation. The IMU device
  // layer applies R's inverse (sample = -R * raw), so the angular-rate frame
  // of the camera is wB = -det(R) * sample -> mount = -det(R) * I.
  {
    const float s = imu::kScreenOrientation.det > 0 ? -1.0f : 1.0f;
    const float mount[3][3] = {{s, 0, 0}, {0, s, 0}, {0, 0, s}};
    orbitCam.setMountMatrix(mount);
  }

#if CONFIG_SNOWGLOBE_MODEL_EARTH
  // Earth is a separate compile-time display mode: only the Earth scene and
  // the provisioning/SNTP path are initialized; the snowglobe, HUD, weather
  // HUD, text/timed-text/file features and diorama models are not.
  earthReady = earth.init(width, height);
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  provReady = provision.init(width, height);
  const bool earthSavedCreds = net::hasSavedCredentials();
  scene = provReady ? (earthSavedCreds ? Scene::Connecting : Scene::Provisioning)
                    : Scene::Main;
#else
  provReady = false;
  scene = Scene::Main;
#endif
  ready = earthReady;
  hooks.command = command;
  hooks.netBusy = netBusy;
  std::printf("earth: mode %s (%dx%d)\n", earthReady ? "ready" : "init failed", width, height);
  return;
#endif

  // Register the compiled model when its littlefs manifest (/model/*.json)
  // exists before the scene is built; the compiled model is registered as a
  // fallback if the manifest is missing.
  rescanModels();
  if (!globe.init(width, height)) {
    std::printf("snowglobe: init failed (memory)\n");
    return;
  }
  // Boot model: selection saved in littlefs wins, else the Kconfig default,
  // else the first model present in littlefs.
  {
    char sel[32] = {};
    storage::getSelection("model", sel, sizeof(sel), "");
    bool booted = sel[0] && globe.setModelByName(sel);
    if (!booted) booted = globe.setModelByName(bootDefaultModelId());
    if (!booted && modelCount() > 0) {
      const Model *m = modelAt(0);
      if (m) booted = globe.setModelByName(m->id());
    }
    if (booted && sel[0] && std::strcmp(sel, globe.modelId()) != 0) {
      storage::setSelection("model", globe.modelId());
    }
    lastStorageRev = storage::revision();
    std::printf("snowglobe: boot model %s (%d model(s) available)\n",
                globe.modelId(), globe.modelCount());
  }
  hudReady = hud.init(width, height);
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  textReady = textScene.init(width, height);
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
  timedText().init();
#endif
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  provReady = provision.init(width, height);
  const bool savedCreds = net::hasSavedCredentials();
  scene = provReady ? (savedCreds ? Scene::Connecting : Scene::Provisioning)
                    : Scene::Main;
#else
  // No Weather and no Time: Wi-Fi is not needed, skip the provisioning
  // screen entirely and boot straight into the main scene.
  provReady = false;
  scene = Scene::Main;
#endif
#if CONFIG_SNOWGLOBE_TEST_MODE
  // Test mode: boot straight into the globe with 8 demo cities (no Wi-Fi wait).
  scene = Scene::Main;
  if (hudReady) {
    Hud::CitySlot slots[kTestCityCount];
    for (int i = 0; i < kTestCityCount; i++) {
      Hud::CitySlot &s = slots[i];
      s = Hud::CitySlot{};
      std::snprintf(s.id, sizeof(s.id), "T%d", i + 1);
      std::snprintf(s.name, sizeof(s.name), "%s", kTestCities[i].name);
      s.current = testWeatherFor(i);
      s.weatherValid = true;
      for (int k = 0; k < 4; k++) {
        s.hours[k].valid = true;
        s.hours[k].hour = (kTestCities[i].hour + k) % 24;
        s.hours[k].tempC = kTestCities[i].tempC + (k == 1 ? 1.0f : (k == 2 ? 0.5f : 0.0f));
        s.hours[k].sky = kTestCities[i].sky;
      }
    }
    hud.setTestCities(slots, kTestCityCount);
  }
  // Test mode requires the Weather feature (Kconfig depends / features.hpp).
  weather = testWeatherFor(0);
  editWeather = weather;
  fx = weatherToFx(weather);
#if CONFIG_SNOWGLOBE_FEATURE_TIME
  globe.setTimeSlot(kTestCities[0].slot, true);
  lastAutoTimeSlot = kTestCities[0].slot;
#endif
  globe.setSeason((int)kTestSeason, true);
  std::printf("snowglobe: TEST MODE enabled (%d demo cities, season %s)\n",
              kTestCityCount, globe.seasonName());
#else
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  if (!provReady) {
    std::printf("snowglobe: provisioning scene init failed, skipping to main\n");
  } else if (savedCreds) {
    std::printf("snowglobe: saved Wi-Fi found, white 'Connecting...' screen\n");
  } else {
    std::printf("snowglobe: provisioning screen ready (white URL page)\n");
  }
#else
  std::printf("snowglobe: provisioning disabled (no Weather/Time), booting main\n");
#endif
#endif
  ready = true;
  hooks.command = command;
  hooks.netBusy = netBusy;

  std::tm tm = {};
  if (platform::localTime(tm)) {
    startHour = tm.tm_hour;
    startMinute = tm.tm_min;
  }
#if !CONFIG_SNOWGLOBE_TEST_MODE
  weather = defaultWeather();
  editWeather = weather;
  fx = weatherToFx(weather);
#endif
#if !CONFIG_SNOWGLOBE_FEATURE_TIME
  // No clock: start in the fixed time-of-day chosen in Kconfig.
  globe.setTimeSlot(kFixedTimeSlot, true);
  lastAutoTimeSlot = kFixedTimeSlot;
#endif
#if CONFIG_SNOWGLOBE_SNOW_ONLY
  weather = snowOnlyWeather();
  editWeather = weather;
  fx = weatherToFx(weather);
#endif
  manualWeather = false;
  perturb = Perturb{};
}

void applyPendingSelect() {
  PendingSelect req;
  lockPending();
  req = pendingSelect;
  pendingSelect.valid = false;
  unlockPending();
  if (!req.valid) return;
  switch (req.kind) {
    case ResourceKind::Model: {
      if (globe.setModelByName(req.id)) {
        storage::setSelection("model", globe.modelId());
        std::printf("snowglobe: model -> %s\n", globe.modelId());
      } else {
        std::printf("snowglobe: model '%s' not available\n", req.id);
      }
      break;
    }
    case ResourceKind::Standee: {
      // Select on the standee model even when another model is active, so
      // the choice is persisted and shown as soon as standee is switched in.
      const Model *m = nullptr;
      for (int k = 0; k < modelCount(); k++) {
        const Model *cand = modelAt(k);
        if (cand && !std::strcmp(cand->id(), "standee")) {
          m = cand;
          break;
        }
      }
      if (m && m->imageCount() > 0) {
        for (int i = 0; i < m->imageCount(); i++) {
          if (!std::strcmp(m->imageNameAt(i), req.id)) {
            m->setImage(i);
            std::printf("snowglobe: standee image %d/%d %s\n", i + 1,
                        m->imageCount(), m->imageName());
            break;
          }
        }
      }
      break;
    }
    case ResourceKind::Text: {
      storage::setSelection("text", req.id);
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
      if (textReady) textScene.stop();
      text::clearSaved();  // drop NVS override, bumps revision -> TextScene reloads
      std::printf("snowglobe: text resource -> %s\n", req.id);
#endif
      break;
    }
    case ResourceKind::TimedText: {
      storage::setSelection("timed_text", req.id);
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
      timedText().reloadFromResource();
#endif
      std::printf("snowglobe: timed_text resource -> %s\n", req.id);
      break;
    }
  }
}

void applyStorageChanges() {
  const uint32_t rev = storage::revision();
  if (rev == lastStorageRev) return;
  lastStorageRev = rev;
  // Model manifests under /model may have been added / removed: rebuild the
  // registry and keep the active model if it still exists, else fall back.
  char cur[32] = {};
  std::snprintf(cur, sizeof(cur), "%s", globe.modelId());
  rescanModels();
  if (!globe.setModelByName(cur)) {
    bool ok = false;
    if (modelCount() > 0) {
      const Model *first = modelAt(0);
      if (first) ok = globe.setModelByName(first->id());
    }
    if (ok) {
      storage::setSelection("model", globe.modelId());
      std::printf("snowglobe: model -> %s (manifest change)\n", globe.modelId());
    }
  }
  const Model *m = modelAt(globe.modelIndex());
  if (m) m->reloadAssets();
  // Text resources may have been replaced: let an idle TextScene reload.
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  text::bumpRevision();
#endif
}

void update(const Frame &frame) {
  if (!ready) return;
  const float dt = frame.dt > 0.0f ? (frame.dt > 0.1f ? 0.1f : frame.dt) : 0.0f;
  simClock = frame.time;
  if (shakeCooldown > 0.0f) shakeCooldown -= dt;

  applyPendingSelect();
  applyStorageChanges();

  // Battery voltage (base feature): sampled every 2 s and pushed to the HUD
  // top-right indicator. Boards without battery sensing report false and the
  // indicator stays hidden.
  {
    static float nextBatteryPoll = 0.0f;
    static float lastLoggedVolts = -1.0f;
    if (frame.time >= nextBatteryPoll) {
      nextBatteryPoll = frame.time + 2.0f;
      float volts = 0.0f;
      const bool ok = platform::batteryVoltage(volts) && volts > 0.5f &&
                      volts < 6.0f;
      if (hudReady) hud.setBattery(ok, ok ? volts : 0.0f);
      if (ok && (lastLoggedVolts < 0.0f ||
                 std::fabs(volts - lastLoggedVolts) >= 0.05f)) {
        lastLoggedVolts = volts;
        const int pct = batteryPercent(volts);
        std::printf("snowglobe: battery %.2f V (%d%%)%s\n", (double)volts, pct,
                    pct <= 15 ? " [LOW]" : "");
      }
    }
  }

  // Orbit camera follows IMU gyroscope from boot (runs even on Connecting /
  // Provisioning screens so startup calibration finishes immediately).
  {
    ImuSample imuS = {};
    const bool hasImu = readImu(imuS) && imuS.valid;
    const float g[3] = {imuS.gx, imuS.gy, imuS.gz};
    const float a[3] = {imuS.ax, imuS.ay, imuS.az};
    const bool calBefore = orbitCam.calibrated();
    orbitCam.update(dt, g, a, hasImu);
    if (!calBefore && orbitCam.calibrated()) {
      std::printf("snowglobe: IMU gyro calibrated (boot bias yaw %.3f deg/s)\n",
                  (double)orbitCam.biasYawDps());
    }
    globe.setCameraOrbit(orbitCam.yawRad(), orbitCam.pitchRad());
#if CONFIG_SNOWGLOBE_MODEL_EARTH
    earth.setCameraOrbit(orbitCam.yawRad(), orbitCam.pitchRad());
#endif
  }

  // Boot flow (only with the Provisioning feature):
  //   Connecting (saved creds, white "Connecting..." screen)
  //     -> Main on connected, or Provisioning on failure;
  //   Provisioning (white URL page) -> Main after successful provisioning;
  //   Main -> Provisioning on "重新配网".
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  if (scene == Scene::Connecting) {
    if (net::takeConnectedEvent()) {
      net::takeProvisionEvent();
      scene = Scene::Main;
      std::printf("snowglobe: station connected -> main scene\n");
    } else if (net::takeProvisionEvent()) {
      scene = Scene::Provisioning;
      std::printf("snowglobe: saved Wi-Fi failed -> provisioning screen\n");
      return;
    } else {
      return;
    }
  } else if (scene == Scene::Provisioning) {
    net::takeProvisionEvent();
    if (net::takeConnectedEvent()) {
      scene = Scene::Main;
      std::printf("snowglobe: station connected -> main scene\n");
    } else {
      return;
    }
  } else if (net::takeReprovisionEvent()) {
    scene = Scene::Provisioning;
    net::takeProvisionEvent();
    std::printf("snowglobe: reprovision requested -> provisioning screen\n");
    return;
  }
#endif

  updatePerturb(dt);

  // A touch held for more than 5 s means the user picked the crystal ball up
  // and is waving it: no HUD/overlay is shown for the rest of that hold.
  static float keyHoldSec = 0.0f;
  keyHoldSec = frame.keyHeld ? (keyHoldSec + dt) : 0.0f;
  const bool holdSuppressHud = frame.keyHeld && keyHoldSec > 5.0f;

#if CONFIG_SNOWGLOBE_MODEL_EARTH
  // Earth mode: separate compile-time mode with its own HUD (EarthHud, derived
  // from HudBase). Touch mapping:
  //   short press : toggle auto-rotation
  //   long press  : toggle the centered information overlay (auto-closes)
  //   hold > 5 s  : treat as picked up / waving, hide the overlay and do not
  //                 show it again until the key is released
  if (earthReady) {
    if (frame.keys & KEY_RELEASE) earth.noteActivity();
    if (!holdSuppressHud) {
      if (frame.keys & KEY_SHORT) {
        earth.toggleAutoRotate();
        earth.noteActivity();
        std::printf("earth: auto-rotate %s (short press)\n",
                    earth.autoRotate() ? "on" : "off");
      }
      if (frame.keys & KEY_LONG) {
        earth.toggleOverlay();
        earth.noteActivity();
        std::printf("earth: overlay %s (long press)\n",
                    earth.overlayVisible() ? "on" : "off");
      }
    } else if (earth.overlayVisible()) {
      earth.hideOverlay();
      std::printf("earth: overlay hidden (hold >5s, picked up)\n");
    }
    earth.update(dt);
  }
  return;
#endif

  // Touch-key hold timing from board (snowglobe mode):
  //   HUD hidden (default): short press (<0.8 s) = start / replay the text
  //                         overlay (falls back to next gallery image when the
  //                         script is empty);
  //                         long press (0.8 s hold) = show HUD.
  //   HUD visible:          short press = next city;
  //                         3 s hold = IMU recalibration (zero-bias + view zero);
  //                         inactivity timeout = auto-hide HUD (HudBase::tick).
  static bool hudOpenedOnHold = false;

  if (frame.keys & KEY_RELEASE) {
    hudOpenedOnHold = false;
    if (hud.visible()) hud.noteActivity();
  }
  if (frame.keys & KEY_LONG) {
    if (!hud.visible() && !holdSuppressHud) {
      hud.show();
      hudOpenedOnHold = true;
      std::printf("snowglobe: hud on (long press)\n");
    }
  }
  if (frame.keys & KEY_SHORT) {
    if (hud.visible()) {
#if CONFIG_SNOWGLOBE_FEATURE_WEATHER
      // Weather feature on (normal or test mode): cycle the city/demo slot.
      hud.nextCity(1);
#if CONFIG_SNOWGLOBE_TEST_MODE
      std::printf("snowglobe: test city %d %s (short press)\n",
                  hud.cityIndex() + 1, hud.cityName());
#else
      std::printf("snowglobe: hud city %s (short press)\n", hud.cityName());
#endif
#endif
      hud.noteActivity();
#if defined(CONFIG_SNOWGLOBE_DOG_TOUCH) && CONFIG_SNOWGLOBE_DOG_TOUCH
    } else if (!std::strcmp(globe.modelId(), "dog")) {
      // Dog model active: one short press calls the dog, two within 0.45 s
      // tease it into playing.
      static float lastDogKeyT = -10.0f;
      const bool dbl = (simClock - lastDogKeyT) < 0.45f;
      lastDogKeyT = simClock;
      if (dbl) {
        sendModelInput(ModelGesture::KeyDouble, 0.9f);
        std::printf("snowglobe: dog play (double press)\n");
      } else {
        sendModelInput(ModelGesture::Key, 1.0f);
        std::printf("snowglobe: dog call (short press)\n");
      }
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
    } else if (CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY && textReady && textScene.lineCount() > 0) {
      // Hidden HUD: short press starts / replays the text overlay on top of
      // the 3D scene (one line at a time). Disable with
      // CONFIG_SNOWGLOBE_TEXT_CLICK_PLAY=n to keep the press for the gallery.
      textScene.start();
      std::printf("snowglobe: text overlay play (short press, %d lines)\n",
                  textScene.lineCount());
#endif
    } else {
      // No text script: cycle the active model's image set (standee gallery).
      const Model *m = modelAt(globe.modelIndex());
      if (m && m->imageCount() > 1) {
        const int next = (m->imageIndex() + 1) % m->imageCount();
        m->setImage(next);
        std::printf("snowglobe: image %d/%d %s (short press)\n", next + 1,
                    m->imageCount(), m->imageName());
      }
    }
  }
  if (frame.keys & KEY_LONG3S) {
    if (hud.visible() && !hudOpenedOnHold) {
      orbitCam.recalibrate();
      hud.noteActivity();
      std::printf("snowglobe: IMU recalibrating + view zero (hold 3s)\n");
    }
  }
  if (holdSuppressHud) {
    if (hud.visible()) {
      hud.hide();
      hudOpenedOnHold = false;
      std::printf("snowglobe: hud off (hold >5s, picked up)\n");
    }
  } else if (hud.tick(dt)) {
    hudOpenedOnHold = false;
    std::printf("snowglobe: hud off (auto close)\n");
  }

#if CONFIG_SNOWGLOBE_TEST_MODE
  {
    int idx = hud.cityIndex();
    if (idx < 0 || idx >= kTestCityCount) idx = 0;
    weather = testWeatherFor(idx);
    editWeather = weather;
    fx = weatherToFx(weather);
#if CONFIG_SNOWGLOBE_FEATURE_TIME
    globe.setTimeSlot(kTestCities[idx].slot, false);
#endif
    if (hudReady) {
#if CONFIG_SNOWGLOBE_FEATURE_TIME
      hud.update(dt, true, kTestCities[idx].hour, kTestCities[idx].minute);
#else
      hud.update(dt, false, 0, 0);
#endif
    }
  }
#else
  updateWeatherSource();

#if CONFIG_SNOWGLOBE_FEATURE_TIME
  weather::Report selectedRep;
  std::tm cityTm = {};
  bool cityClockValid =
      selectedWeatherReport(selectedRep) &&
      cityLocalTime(selectedRep.utcOffsetMin, cityTm);
  if (!cityClockValid && net::timeSynced() && platform::localTime(cityTm)) {
    // SNTP synced but no weather report yet: fall back to device local time
    // (CST-8) and default sunrise/sunset for the HUD clock and time slot.
    selectedRep = weather::Report{};
    cityClockValid = true;
  }
  const int autoSlot =
      cityClockValid ? autoTimeSlotFor(selectedRep, cityTm) : 1;  // default day
  if (autoSlot != lastAutoTimeSlot) {
    lastAutoTimeSlot = autoSlot;
    if (manualTimeSlot) {
      manualTimeSlot = false;
    }
    globe.setTimeSlot(autoSlot, false);
    std::printf("snowglobe: time %s (auto)\n", globe.timeSlotName());
  }

  if (hudReady) {
    hud.update(dt, cityClockValid, cityClockValid ? cityTm.tm_hour : 0,
               cityClockValid ? cityTm.tm_min : 0);
  }
  gDogHour = cityClockValid ? cityTm.tm_hour : 12;
#else
  if (hudReady) hud.update(dt, false, 0, 0);
  gDogHour = 12;
#endif
#endif
  globe.setLocalHour((float)gDogHour);

#if CONFIG_SNOWGLOBE_FEATURE_TEXT
  if (textReady) {
    // Play/stop requests arrive from the HTTP task: apply them on the render
    // task so playback never races with update()/draw().
    if (textStopReq.exchange(false, std::memory_order_relaxed)) textScene.stop();
    if (textPlayReq.exchange(false, std::memory_order_relaxed)) textScene.start();
    textScene.update(dt);
  }
#endif
  globe.update(dt, fx, perturb);
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
  {
    std::tm now = {};
    int hh = -1, mm = -1;
    uint32_t dayKey = 0;
    if (platform::localTime(now)) {
      hh = now.tm_hour;
      mm = now.tm_min;
      dayKey = (uint32_t)((now.tm_year + 1900) * 10000 +
                          (now.tm_mon + 1) * 100 + now.tm_mday);
    }
    timedText().update(dt, hh, mm, dayKey);
  }
#endif

  frames++;
  if (frame.time - statsSince >= 1.0f) {
    fps = (float)frames / (frame.time - statsSince);
    frames = 0;
    statsSince = frame.time;
  }
  static float logSince = 0;
  if (LOG_SECONDS > 0.0f && frame.time - logSince >= (float)LOG_SECONDS) {
    logSince = frame.time;
    printStats();
  }
}

void draw(g2::Graphics2D &g, int y, int rows, int core) {
  if (!ready) return;
#if CONFIG_SNOWGLOBE_MODEL_EARTH
  if (scene == Scene::Main && earthReady) {
    earth.draw(g, y, rows, core);
    return;
  }
#endif
  if (scene == Scene::Main) {
    globe.draw(g, y, rows, core);
#if defined(CONFIG_SNOWGLOBE_DOG_BUBBLE) && CONFIG_SNOWGLOBE_DOG_BUBBLE
    {
      const Model *m = globe.activeModel();
      ModelBubble b;
      if (m && m->bubble(b) && b.valid) {
        float sx = 0.0f, sy = 0.0f;
        if (globe.projectToScreen(b.anchor, sx, sy)) {
          DogBubble::draw(g, y, rows, sx, sy, b);
        }
      }
    }
#endif
    if (hudReady) hud.draw(g, y, rows);
    // Text script is a 2D floating overlay drawn directly on the 3D scene.
#if CONFIG_SNOWGLOBE_FEATURE_TEXT
    if (textReady && textScene.playing()) textScene.draw(g, y, rows, core);
#endif
#if CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT
    {
      char banner[TIMED_TEXT_MAX_BYTES] = {};
      float elapsed = 0.0f, duration = 0.0f;
      if (timedText().activeBanner(banner, sizeof(banner), elapsed, duration)) {
        drawTimedTextBanner(g, y, rows, 360, banner, elapsed, duration);
      }
    }
#endif
    return;
  }
#if CONFIG_SNOWGLOBE_FEATURE_PROVISION
  if (provReady) {
    if (scene == Scene::Connecting) {
      provision.drawConnecting(g, y, rows, core);
    } else {
      provision.draw(g, y, rows, core);
    }
  } else {
    g.fillRect(0, y, 360, rows, 0xFFFFFFFF);
  }
#else
  (void)y;
  (void)rows;
#endif
}

}  // namespace app
