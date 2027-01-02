#ifndef APP_MODELS_HPP
#define APP_MODELS_HPP

// The swappable diorama model inside the snow globe.
//
// Coordinate convention (fixed world space, Y up):
//   - ground plane at y = 0, front toward +Z, centred near (0, 0, 0)
//   - the globe glass dome is centred at (0, 0.30, 0) with radius 1.0
//   - the scene never translates, rotates or scales a model when swapped
//
// Adding a new diorama model:
//   1. Put the model inside its mode folder: main/modes/<mode>/model/ with
//      include/model_<name>.hpp and src/model_<name>.cpp (keep the mode
//      self-contained: logic, model, web page and resources together).
//   2. Derive from Model, override id(), title(), features() (optional),
//      build(), and ventCount()/vent() (optional for chimneys).
//   3. Export a ModelDescriptor factory function (e.g. fooModelDescriptor()).
//   4. Add a Kconfig choice entry in main/Kconfig.projbuild, add a mode block
//      in main/CMakeLists.txt (model sources, modes/<mode>/setup.cpp listing
//      register<Mode>Mode in MODE_REGISTERS) and add
//      data/modes/<mode>/model/<id>.json to the littlefs image. The mode's
//      setup.cpp calls app::setCompiledModel() at boot (see registry).
//
// Only the Kconfig-selected model is compiled into the firmware.

#include <cstdint>

#include "shapoco/gfx2d/graphics2d.hpp"
#include "shapoco/gfx3d/gfx3d.hpp"

namespace app {

namespace g3 = shapoco::gfx3d;

// Seasonal index order shared by ModelContext::seasonWeights.
enum class ModelSeason : uint8_t {
  Spring = 0,
  Summer = 1,
  Autumn = 2,
  Winter = 3,
  Count = 4,
};

// A chimney mouth (or other emitter) in the model's fixed world coordinates.
struct SmokeVent {
  g3::vec3f p = {};
  float rate = 12.0f;  // puffs per second
};

// A lightweight 3D particle emitted and simulated by a model (e.g. sakura
// petals, autumn leaves, fireflies, embers, magic dust). The scene projects
// and renders these particles inside the glass dome.
struct ModelParticle {
  g3::vec3f p = {};              // world position inside the dome
  float size = 0.011f;           // world-space radius
  uint32_t color = 0xFFFFFFFFu;  // ARGB8888 (alpha controls opacity)
};

// Standard material slots owned by the scene and re-tinted for time of day,
// season and weather so every model follows the ambient lighting automatically.
struct ModelMaterials {
  const g3::Material *lit = nullptr;     // lit, per-vertex colours
  const g3::Material *detail = nullptr;  // unlit, per-vertex colours (windows, glow)
  const g3::Material *wall = nullptr;    // lit timber wall
  const g3::Material *stone = nullptr;   // lit stone base / porch
  const g3::Material *brick = nullptr;   // lit chimney
  const g3::Material *snow = nullptr;    // lit snow caps
  const g3::Material *trunk = nullptr;   // lit dark wood / bark
  const g3::Material *pine = nullptr;    // lit foliage tint
  const g3::Material *base = nullptr;    // lit globe pedestal / underside
  const g3::Material *sky = nullptr;     // unlit double-sided vertex-color skybox
};

// Declares which default diorama props the scene should draw alongside this
// model. Models that provide their own skybox, solid ground/base, scenery or
// particles can disable the scene's defaults here.
struct ModelFeatures {
  bool usesSceneSky = true;              // default dynamic day/night/weather skybox
  bool usesSceneGround = true;           // default textured ground disc + rim cylinder
  bool usesSceneTrees = true;            // default cottage pine trees
  bool usesSceneDrifts = true;           // default snow drifts around the cottage
  bool usesSceneSeasonParticles = true;  // default generic petals/leaves pool
};

// Per-frame environment state supplied to Model::build().
struct ModelContext {
  float snowCover = 1.0f;  // 0 (no snow) .. 1 (full winter snow)
  float leafCover = 0.0f;  // 0 .. 1 (autumn ground leaf litter)
  float time = 0.0f;       // elapsed scene time in seconds
  float hour = 12.0f;      // local time of day (0..24) for day/night behaviour
  float snowfall = 0.0f;   // smoothed snowfall amount (0..1) for weather context
  // Normalized blend weights for Spring, Summer, Autumn, Winter (sum ~ 1.0).
  float seasonWeights[(int)ModelSeason::Count] = {0.0f, 0.0f, 0.0f, 1.0f};
  // Active camera pose (for models that render camera-facing skyboxes).
  g3::vec3f camEye = {0.0f, 1.8f, 3.6f};
  g3::vec3f camTarget = {0.0f, 0.30f, 0.0f};
  float camFov = 0.60f;
  float camAspect = 1.0f;

  float seasonWeight(ModelSeason s) const {
    const int i = (int)s;
    if (i < 0 || i >= (int)ModelSeason::Count) return 0.0f;
    return seasonWeights[i];
  }
};

// Input events forwarded from the app (IMU gestures, TouchKey, voice, serial,
// web) to the active model. Models without interactions ignore them.
enum class ModelGesture : uint8_t {
  Gentle = 0,   // gentle sway: petting
  Shake,        // vigorous shake
  Flick,        // single sharp flick
  Bounce,       // rhythmic up/down bounces
  Tilt,         // device held tilted for a while
  Spin,         // device rotated around its screen axis
  Flip,         // device flipped over
  Still,        // no motion for a while
  Key,          // short TouchKey press (call / pet)
  KeyDouble,    // double short TouchKey press (tease / play)
  VoiceWake,    // voice wake word: look at the owner / camera
  VoiceCommand, // voice command: execute the action named in `command`
};

struct ModelInput {
  ModelGesture gesture = ModelGesture::Key;
  float strength = 0.5f;  // 0..1
  float value = 0.0f;     // angle / duration / auxiliary value
  float hour = 12.0f;     // local time of day (0..24) for day/night behaviour
  char command[16] = {};  // VoiceCommand: action name (sit, lie, spin, ...)
};

// A short-lived 2D speech/emotion bubble anchored to a world-space point of
// the model (drawn by the app overlay).
struct ModelBubble {
  bool valid = false;
  g3::vec3f anchor = {};  // world position (dog head)
  uint8_t icon = 0;       // 0 none, 1 heart, 2 note, 3 exclaim, 4 question,
                          // 5 zzz, 6 drop, 7 sparkle, 8 snowflake
  char text[24] = {};     // optional short caption
  float age = 0.0f;       // seconds since shown
  float life = 2.0f;      // total seconds
  uint32_t serial = 0;    // changes when a new bubble starts
};

enum class ModelStage : uint8_t {
  Sky,    // custom skybox / backdrop (called before ground and unlit geometry)
  Unlit,  // before scene lights are enabled (glowing windows, unlit accents)
  Lit,    // after scene lights are enabled (walls, roofs, trunks, solid base)
};

class Model {
 public:
  virtual ~Model() = default;
  virtual const char *id() const = 0;
  virtual const char *title() const = 0;

  // Which default scene elements should accompany this model.
  virtual ModelFeatures features() const { return ModelFeatures{}; }

  // Submit the model's geometry to the scene at its fixed placement.
  // Called once per stage per frame (Unlit then Lit).
  virtual void build(g3::Graphics3D &r, const ModelMaterials &m, ModelStage stage,
                     const ModelContext &ctx) const = 0;

  // Optional smoke emitter hooks (return 0 if the model has no chimney).
  virtual int ventCount() const { return 0; }
  virtual SmokeVent vent(int) const { return SmokeVent{}; }

  // Optional model-owned 3D particles (petals, fallen leaves, fireflies,
  // embers, etc.). Override both methods to give a model custom particles.
  virtual void updateParticles(float dt, const ModelContext &ctx,
                               const g3::vec3f &wind,
                               const g3::vec3f &shakeAccel) {
    (void)dt;
    (void)ctx;
    (void)wind;
    (void)shakeAccel;
  }
  virtual int getParticles(ModelParticle *out, int maxCount) const {
    (void)out;
    (void)maxCount;
    return 0;
  }

  // Optional image set (the standee gallery). A model with one image reports
  // imageCount() == 1 and ignores setImage(). While the HUD is hidden the app
  // uses these to cycle the active image with a short TouchKey press.
  virtual int imageCount() const { return 1; }
  virtual int imageIndex() const { return 0; }
  virtual const char *imageName() const { return ""; }
  virtual const char *imageNameAt(int index) const { (void)index; return imageName(); }
  virtual void setImage(int index) const { (void)index; }
  // Called when files on the littlefs resource partition changed (upload /
  // delete / selection change); models backed by files rescan and reload.
  virtual void reloadAssets() const {}

  // Optional named actions (the dog: sit, spin, wag, bark, bow, shake,
  // dance, stretch, jump, run, trot). Models without actions keep defaults.
  virtual bool action(const char *name) const { (void)name; return false; }
  virtual int actionCount() const { return 0; }
  virtual const char *actionName(int index) const {
    (void)index;
    return "";
  }

  // Optional interaction hooks (the dog: IMU gestures / TouchKey / mood).
  virtual void onInput(const ModelInput &in) const { (void)in; }
  virtual bool bubble(ModelBubble &out) const {
    (void)out;
    return false;
  }
  // Current mood/activity name for status pages ("calm", "happy", ...).
  virtual const char *moodName() const { return ""; }
  // Optional dog controller state names for status pages / debugging.
  virtual const char *behaviorName() const { return ""; }
  virtual const char *postureName() const { return ""; }
  virtual const char *locationName() const { return ""; }
  virtual const char *currentAction() const { return ""; }
};

using ModelFactory = const Model *(*)();

struct ModelDescriptor {
  const char *id;
  const char *title;
  ModelFactory create;
};

bool registerModel(const ModelDescriptor &desc);
// The compiled-in diorama model descriptor; registered by the selected mode's
// setup code (main/modes/<mode>/setup.cpp) at boot. nullptr when the compiled
// mode has no diorama model (e.g. Earth).
void setCompiledModel(const ModelDescriptor *desc);
const ModelDescriptor *compiledModel();
// Optional 2D overlay drawer for Model::bubble (installed by the mode owning
// the model, e.g. dog); nullptr when the active mode has none.
using BubbleDrawFn = void (*)(shapoco::gfx2d::Graphics2D &g, int y, int rows,
                              float sx, float sy, const ModelBubble &b);
void setBubbleDrawer(BubbleDrawFn fn);
BubbleDrawFn bubbleDrawer();
// Remove all registered models (used when rescanning littlefs manifests).
void clearModels();
int modelCount();
const ModelDescriptor *modelDescriptorAt(int index);
const Model *modelAt(int index);
const Model *findModel(const char *nameOrIndex);

}  // namespace app

#endif
