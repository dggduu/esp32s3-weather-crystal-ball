#ifndef APP_SNOWGLOBE_HPP
#define APP_SNOWGLOBE_HPP

// The snow globe: a real 3D diorama rendered with the ShapoGFX 3D renderer on
// a round 360x360 display. The camera orbits the cottage by about 60 degrees
// (slowly back and forth) so that the perspective and the depth between the
// house, trees, pond and snow are visible. Snow and chimney smoke are 3D
// particles projected onto the screen; the glass dome, vignette and bezel are
// drawn on top as a 2D overlay for every strip.
//
// A soft, sunlit cartoon vertex stage (toon_shader.hpp) and a hand-painted sky
// backdrop (sun/moon, drifting clouds, twinkling stars) give the scene an
// anime look.
// Four times of day (dawn, day, dusk, night) blend smoothly into each other
// when the screen is tapped.

#include <cstddef>
#include <cstdint>

#include "model.hpp"
#include "particles.hpp"
#include "seasons.hpp"
#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx3d/gfx3d.hpp"
#include "shapoco/gfx3d/shader.hpp"
#include "weather.hpp"

namespace app {

namespace g2 = shapoco::gfx2d;
namespace g3 = shapoco::gfx3d;

// One time-of-day look: sky, lights and tints, blended smoothly on a switch.
struct TimeLook {
  g3::colorf skyTop, skyMid, skyHorizon, skyLow;
  g3::colorf ambient, sun;
  g3::vec3f lightDir;
  g3::colorf ground, base, snow, pine, trunk, wall, stone, brick, house, detail;
  g3::colorf cloud, cloudShade, celestial, celestialGlow, star;
  g3::colorf clear;
  float starVis = 0.0f;
  float celestialR = 0.2f;
  float moon = 0.0f;  // 0: sun, 1: crescent moon
};

class SnowGlobe {
 public:
  // The screen art is authored in a 360x360 space centered on (180, 180).
  static constexpr float CX = 180.0f, CY = 180.0f;
  static constexpr float ART = 360.0f;
  static constexpr float GLASS_R = 160.0f;  // interior radius of the glass
  static constexpr float RIM_R = 180.0f;

  bool init(int width, int height);

  int modelCount() const;
  int modelIndex() const { return model_; }
  const char *modelId() const;
  bool setModel(int index);
  bool setModelByName(const char *nameOrIndex);
  void invalidate() {}

  // Season: spring -> summer -> autumn -> winter, blended like the time of day.
  static constexpr int SEASON_COUNT = 4;
  Season season() const { return season_; }
  const char *seasonName() const;
  void setSeason(int index, bool instant = false);
  void nextSeason();
  bool setSeasonByName(const char *name);

  // Once per frame: advance the weather effects and build the 3D scene.
  void update(float dt, const WeatherFx &fx, const Perturb &p);
  // Draw one strip of the screen (rows [y, y + rows)) with render context ctx.
  void draw(g2::Graphics2D &g, int y, int rows, int ctx);

  // Orbit camera offset relative to the default front view (radians):
  // yaw = horizontal orbit angle, pitch = vertical elevation offset.
  // Called once per frame from app::update(); replaces the old auto-sway.
  void setCameraOrbit(float yawRad, float pitchRad) {
    orbitYaw_ = yawRad;
    orbitPitch_ = pitchRad;
  }

  // Local time of day (0..24) forwarded to the active model for day/night
  // behaviour weighting (set once per frame from the app clock).
  void setLocalHour(float hour) { hour_ = hour; }

  void shake(float strength);
  // World point -> screen pixel (for 2D overlays anchored to 3D content).
  bool projectToScreen(const g3::vec3f &p, float &sx, float &sy) const {
    float w = 0.0f;
    return project(p, sx, sy, w);
  }
  // Forward a named action to the active model (dog). False if unsupported.
  bool modelAction(const char *name) {
    const Model *m = modelAt(model_);
    return m ? m->action(name) : false;
  }
  const Model *activeModel() const { return modelAt(model_); }
  int flakeCount() const { return flakeCount_; }
  float shakeEnergy() const { return energy_; }

  int triangleCount() const { return stats_.triCount; }
  int trianglesDropped() const { return stats_.triDropped; }

  // Time of day: dawn -> day -> dusk -> night, cycled by a tap on the screen.
  static constexpr int TIME_COUNT = 4;
  int timeSlot() const { return timeSlot_; }
  const char *timeSlotName() const;
  void setTimeSlot(int index, bool instant = false);
  void nextTimeSlot();
  bool setTimeSlotByName(const char *name);

 private:
  struct Flake3 {
    g3::vec3f p = {}, v = {};
    float size = 1, alpha = 1, phase = 0, freq = 1, age = 0, life = 0;
    // fading: lifetime shortened (weather easing out / floor melt), still
    // rendered while its last fade-out plays; resting: stopped on the floor.
    bool fading = false, resting = false;
  };
  struct Puff {
    g3::vec3f p = {}, v = {};
    float age = 0, life = 0, r0 = 0, r1 = 0, alpha = 0, phase = 0;
    bool alive = false;
  };
  struct Sprite {
    float x = 0, y = 0, r = 0;
    g2::Color color = 0;
  };
  struct RainDrop {
    g3::vec3f p = {}, v = {};
    float speed = 1.5f, alpha = 0.5f;
    float age = 0, life = 0;
    bool fading = false, resting = false;
  };
  struct RainSeg {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    g2::Color color = 0;
    uint8_t width = 1;
  };
  bool initAssets();
  void buildGroundTextures();
  void buildGroundTextureFor(const SeasonLook &look, uint16_t *nativeDst);
  void composeGroundTexture();
  void buildSkyMesh();
  void applyLook(const TimeLook &look);
  void updateCamera();
  void buildScene();
  void updateSnow(float dt, const WeatherFx &fx, const Perturb &p);
  void updateSmoke(float dt, const WeatherFx &fx);
  void updateRain(float dt, const WeatherFx &fx, const Perturb &p);
  void updateSeasonParticles(float dt, const WeatherFx &fx, const Perturb &p);
  void updateModelParticles(float dt);
  void buildSprites();
  void buildSeasonSprites();
  void buildModelSprites();
  void buildRainSegs();
  void spawnDrop(RainDrop &d);
  void drawStatic(g2::Graphics2D &g) const;
  void buildOverlay();
  bool project(const g3::vec3f &p, float &sx, float &sy, float &w) const;
  void spawnFlake(Flake3 &f, bool anywhere);
  void updateModelVent();
  float rnd();
  float rndRange(float a, float b) { return a + (b - a) * rnd(); }
  // Particle / sky animation angles are wrapped through a shared sine table
  // instead of calling libm sinf/cosf per particle per frame: on the ESP32-S3
  // those are software routines whose cost also grows with large arguments
  // (scene time keeps increasing), and every flake/puff/drop evaluates two of
  // them per frame.
  void buildSineTable();
  float fastSin(float a) const {
    const int i = (int)(a * (kSinTableSize / 6.28318530718f) + 0.5f);
    return sinTab_[(uint32_t)i & (uint32_t)(kSinTableSize - 1)];
  }
  float fastCos(float a) const { return fastSin(a + 1.57079632679f); }
  // Sort one sprite list into SPRITE_BANDS row buckets so that a strip draw
  // only visits the sprites whose rows can intersect it instead of testing
  // every sprite of every layer in every strip of the frame.
  static void bucketSprites(const Sprite *sprites, int count, int height,
                            uint16_t *order, uint16_t *start, float &maxR);

  int width_ = 0, height_ = 0;
  float scale_ = 1.0f, cx_ = 0.0f, cy_ = 0.0f;
  float time_ = 0.0f;
  float camYaw_ = 0.0f;
  float camElev_ = 0.46f;  // clamped camera elevation (rad), set by updateCamera()
  float orbitYaw_ = 0.0f, orbitPitch_ = 0.0f;
  float hour_ = 12.0f;      // local hour forwarded to models (day/night)
  float snowfall_ = 0.0f;   // smoothed snowfall forwarded to models
  int timeSlot_ = 3;
  TimeLook from_{}, to_{}, timeLook_{}, look_{};
  float fadeT_ = 1.0f;
  Season season_ = Season::Winter, fromSeason_ = Season::Winter,
         toSeason_ = Season::Winter;
  SeasonLook seasonFx_{};
  float seasonFadeT_ = 1.0f;
  // Smoothed weather state (cloud cover, fog, rain, thunder activity) and the
  // lightning flash that lasts a few frames.
  float cloud_ = 0.80f, fog_ = 0.03f, rain_ = 0.0f, lightning_ = 0.0f;
  g3::colorf fogColor_ = {};  // haze colour for the low-visibility fog veil
  float precip_ = 0.64f;  // smoothed snow + rain amount (dims the scene)
  float flash_ = 0.0f, strikeTimer_ = 0.0f;
  // Screen-space lightning bolt of the current strike.
  static constexpr int MAX_BOLT_POINTS = 12;
  float boltX_[MAX_BOLT_POINTS] = {}, boltY_[MAX_BOLT_POINTS] = {};
  int boltPoints_ = 0;
  g3::Graphics3D g3d_;
  void *arena_ = nullptr;
  g3::Stats stats_ = {};
  g3::mat4f viewProj_ = g3::mat4f::identity();
  float focalPx_ = 1.0f;
  bool ready_ = false;
  bool rendering_ = false;
  // The static 2D overlay (vignette, glass reflections, bezel) is drawn once
  // into an ARGB4444 picture at start-up, instead of being rasterized again
  // in every strip of every frame. It does not depend on the time of day, so
  // a time-of-day fade never has to rebuild it.
  g2::Graphics2D overlayG_ = {};
  void *overlayArena_ = nullptr;
  uint16_t *overlayPixels_ = nullptr;
  g2::Surface overlaySurf_ = {};
  g2::Texture overlayTex_ = {};
  bool overlayReady_ = false;
  int model_ = 0;

  // Ground texture (128x128 RGB565_SWAPPED) and the four native-format
  // seasonal pictures it is composed from (PSRAM on the board).
  void *texPixels_ = nullptr;
  uint16_t *seasonTex_ = nullptr;
  g2::Texture groundTex_ = {};
  int groundSeasonA_ = -1, groundSeasonB_ = -1;
  float groundBlend_ = -1.0f;

  // Materials (kept alive: the renderer holds pointers until endRender)
  g3::Material matGround_ = {};
  g3::Material matDetail_ = {};
  g3::Material matLit_ = {};
  g3::Material matWall_ = {};
  g3::Material matStone_ = {};
  g3::Material matSnow_ = {};
  g3::Material matPine_ = {};
  g3::Material matTrunk_ = {};
  g3::Material matBrick_ = {};
  g3::Material matBase_ = {};
  g3::Material matSky_ = {};
  g3::Shader toonShader_ = {};

  // Chimney mouth and smoke rate of the selected model.
  g3::vec3f smokeVent_ = {0.16f, 0.79f, -0.06f};
  float smokeRate_ = 12.0f;

  // Sky backdrop, celestial body, stars and clouds (rebuilt as the look fades)
  static constexpr int MAX_SKY_V = 416, MAX_SKY_I = 1024;
  g3::Vertex skyVerts_[MAX_SKY_V] = {};
  uint16_t skyIdx_[MAX_SKY_I] = {};
  int skyVC_ = 0, skyIC_ = 0;
  g3::VertexBuffer skyVB_ = {};

  // 3D snow
  static constexpr int MAX_FLAKES = 200;
  Flake3 flakes_[MAX_FLAKES] = {};
  int flakeCount_ = 0;   // active entries, compacted in [0, flakeCount_)
  int target_ = 0;       // desired active snow count
  float snowLoad_ = 0.62f;
  float snowEmit_ = 0.0f;
  float energy_ = 0;
  g3::vec3f shakeAccel_ = {};  // decaying acceleration applied to all particles
  float windX_ = 0, windZ_ = 0;
  bool first_ = true;
  uint32_t rng_ = 0x5eed1234u;

  // 3D chimney smoke
  static constexpr int MAX_PUFFS = 24;
  Puff puffs_[MAX_PUFFS] = {};
  float emit_ = 0;

  // Screen-space particles, projected once per frame in update() so that the
  // strip drawing only loops over a flat list (no per-strip projection,
  // square roots or alpha maths).
  static constexpr int MAX_SMOKE_SPRITES = MAX_PUFFS * 3;
  static constexpr int MAX_FAR_SPRITES = MAX_FLAKES;
  static constexpr int MAX_NEAR_SPRITES = MAX_FLAKES * 3;
  Sprite smokeSprites_[MAX_SMOKE_SPRITES] = {};
  Sprite farSprites_[MAX_FAR_SPRITES] = {};
  Sprite nearSprites_[MAX_NEAR_SPRITES] = {};
  int smokeSpriteCount_ = 0, farSpriteCount_ = 0, nearSpriteCount_ = 0;
  static constexpr int SPRITE_BANDS = 24;
  uint16_t smokeOrder_[MAX_SMOKE_SPRITES] = {};
  uint16_t farOrder_[MAX_FAR_SPRITES] = {};
  uint16_t nearOrder_[MAX_NEAR_SPRITES] = {};
  uint16_t smokeStart_[SPRITE_BANDS + 1] = {};
  uint16_t farStart_[SPRITE_BANDS + 1] = {};
  uint16_t nearStart_[SPRITE_BANDS + 1] = {};
  float smokeMaxR_ = 0.0f, farMaxR_ = 0.0f, nearMaxR_ = 0.0f;
  static constexpr int kSinTableSize = 1024;  // power of two
  float sinTab_[kSinTableSize] = {};

  // Seasonal petals/leaves: a small fixed pool of 3D particles, projected
  // into screen sprites once per frame just like the snow.
  struct SeasonParticle {
    g3::vec3f p = {}, v = {};
    float size = 1, phase = 0, freq = 1, alpha = 1;
    float age = 0, life = 0;
    uint8_t kind = 0, variant = 0;
    bool fading = false, resting = false;
  };
  void spawnSeason(SeasonParticle &q, uint8_t kind);
  static constexpr int MAX_SEASON_PARTICLES = 64;
  SeasonParticle seasonParts_[MAX_SEASON_PARTICLES] = {};
  Sprite seasonSprites_[MAX_SEASON_PARTICLES] = {};
  uint16_t seasonOrder_[MAX_SEASON_PARTICLES] = {};
  uint16_t seasonStart_[SPRITE_BANDS + 1] = {};
  float seasonMaxR_ = 0.0f;
  int seasonPartCount_ = 0;
  float seasonLoad_ = 0.0f, seasonEmit_ = 0.0f;
  int seasonSpriteCount_ = 0;

  // Model-owned 3D particles projected into screen sprites.
  static constexpr int MAX_MODEL_PARTICLES = 64;
  Sprite modelSprites_[MAX_MODEL_PARTICLES] = {};
  uint16_t modelOrder_[MAX_MODEL_PARTICLES] = {};
  uint16_t modelStart_[SPRITE_BANDS + 1] = {};
  float modelMaxR_ = 0.0f;
  int modelSpriteCount_ = 0;

  // Rain drops and their projected screen segments (off-screen memory).
  static constexpr int MAX_DROPS = 140;
  RainDrop *drops_ = nullptr;
  RainSeg *rainSegs_ = nullptr;
  int dropCount_ = 0;
  float rainLoad_ = 0.0f, rainEmit_ = 0.0f;
  int rainSegCount_ = 0;
};

}  // namespace app

#endif
