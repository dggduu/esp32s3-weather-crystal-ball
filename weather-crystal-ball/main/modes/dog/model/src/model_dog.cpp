// An animated dog: a skinned, decimated glTF model (assets/dog.glb, built by
// tools/make_dog_model.py) driven by ShapoGFX's skeletal rig. The model comes
// from the three reference clips (trot, run, jump), all on the same skeleton;
// this file blends them and plays a behaviour routine inside the diorama.
//
// Architecture (light-weight layered state machine):
//
//   IMU / TouchKey / Voice / Serial / Web
//                     v
//                DogEvent
//                     v
//              DogController
//             |- Behaviour FSM    (Idle / Wander / Rest / Interaction / Reaction)
//             |- Emotion          (DogEmotion: mood + intensity + decay)
//             |- Action Scheduler (OneShot / Loop / Sequence, preemption, cooldowns)
//             `- Behaviour Selector (weighted random: base * mood * context * repeat)
//                     v
//            Existing Dog Model (rig pose, procedural Act, ROOT displacement)
//                     v
//                 ShapoGFX
//
// DogBehavior, DogPosture and DogLocation are maintained independently: an
// animation is an action, never a behaviour state. All procedural actions are
// layered on the rig pose with model-space bone rotations (rig_.rotate()) and
// root displacement; no new GLB clips are added. The lowest skinned vertex is
// snapped onto the ground plane every frame so no action floats or sinks.
//
// Interactions (IMU gestures / TouchKey / voice / serial / web) are converted
// to DogEvent and processed with priorities:
//   strong IMU > owner interaction / voice > normal IMU > emotion > autonomous > idle.
//
// Geometry, skin and animation data live in the generated header dog_model.hpp
// (static const, flash only). The pose state is a small rig::Instance in
// PSRAM. The textured surface follows the scene's soft cartoon lighting through
// the shared toon vertex stage (toon_shader.hpp), so the dog matches the
// diorama's look.

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "dog_model.hpp"
#include "model_builder.hpp"
#include "model_dog.hpp"
#include "shapoco/gfx3d/rig.hpp"
#include "shapoco/gfx3d/shader.hpp"
#include "toon_shader.hpp"

namespace app {

namespace {

using namespace shapoco::gfx2d;

namespace g3 = shapoco::gfx3d;
namespace rig = shapoco::gfx3d::rig;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float smooth(float t) {
  t = clampf(t, 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
// Move `v` toward `target` at `rate` (units per second), clamped to it.
inline float approach(float v, float target, float rate, float dt) {
  if (v < target) {
    v += rate * dt;
    return v > target ? target : v;
  }
  if (v > target) {
    v -= rate * dt;
    return v < target ? target : v;
  }
  return v;
}
inline float wrap01(float t) {
  t -= std::floor(t);
  return t;
}
inline float wrapPi(float a) {
  a = std::fmod(a + 3.14159265f, 6.28318530f);
  if (a < 0.0f) a += 6.28318530f;
  return a - 3.14159265f;
}

// Clip lengths in seconds (24 fps): Trot 14 ticks, Run 11 ticks, Jump 52 ticks.
constexpr float TROT_DUR = 0.583f;
constexpr float RUN_DUR = 0.458f;
constexpr float JUMP_DUR = 2.167f;

// Display scale of the dog in the diorama. The glTF is ~0.86 units tall at
// the shoulders and ~1.1 long, which filled most of the globe at 1.0; 0.45
// makes it a small pet (about 0.39 tall) beside the pines and drifts.
constexpr float DOG_SCALE = 0.45f;

// The dog stays on the ground disc inside the pine ring and snow drifts.
// The keep-out radii are measured from the dog's root (which sits under its
// belly) so the smaller dog can use most of the floor without clipping props.
constexpr float FLOOR_R = 0.50f;          // max distance from the centre
constexpr float DRIFT_KEEP = 0.20f;       // keep clear of the snow drifts
constexpr float TREE_KEEP = 0.38f;        // keep clear of the tree trunks
constexpr float WALK_SPEED = 0.20f;       // world units per second (trot)
constexpr float RUN_SPEED = 0.46f;        // world units per second (run)
constexpr float TURN_RATE = 4.2f;         // heading slew, rad/s

// Doghouse placement (world coordinates). It sits at the back of the floor,
// facing the viewer (+Z); the dog can walk in through the front doorway.
constexpr float HOUSE_X = 0.0f;
constexpr float HOUSE_Z = -0.44f;
constexpr float DOOR_Z = -0.22f;     // standing spot in front of the door
constexpr float PEEK_Z = -0.35f;     // head pokes out of the doorway
constexpr float INSIDE_Z = -0.45f;   // hidden spot inside the house
constexpr float PI_F = 3.14159265f;

// Scene props the dog must not walk through (copied from snowglobe.cpp:
// DRIFTS and TREES, in world units on the ground plane).
constexpr float DRIFT_XZ[][2] = {
    {-0.34f, 0.18f}, {0.35f, 0.15f}, {0.28f, -0.34f}, {-0.25f, -0.35f}, {0.10f, 0.34f},
};
constexpr float TREE_XZ[][2] = {
    {-0.62f, -0.40f}, {-0.74f, -0.04f}, {0.62f, 0.30f}, {0.56f, -0.44f}, {-0.14f, -0.66f},
};

// Vertical baseline of the baked gait clips (model units, before DOG_SCALE):
// the trot clip dips ~0.06 below the floor, the jump clip starts ~0.03 below.
// Procedural poses are ground-snapped by the lowest skinned vertex instead.
constexpr float TROT_BASE = 0.06f;
constexpr float RUN_BASE = 0.0f;
constexpr float JUMP_BASE = 0.03f;

// Model-space axes (Y up, dog faces +Z, +X is the dog's left).
const g3::vec3f AX_X = {1.0f, 0.0f, 0.0f};
const g3::vec3f AX_Y = {0.0f, 1.0f, 0.0f};
const g3::vec3f AX_Z = {0.0f, 0.0f, 1.0f};

// --- Behaviour / emotion / event types --------------------------------------

enum class DogBehavior : uint8_t { Idle, Wander, Rest, Interaction, Reaction };
enum class DogPosture : uint8_t { Stand, Sit, Lie, Sleep };
enum class DogLocation : uint8_t { Outside, Inside, Doorway };
enum class HouseState : uint8_t { Outside, Entering, Inside, Peeking, Exiting };

// Procedural action library (the names are exposed through kActionNames).
enum class Act : uint8_t {
  None = 0,
  Sit, Spin, Wag, Bark, Bow, Shake, Dance, Stretch,
  Lie, Sleep, Wake, Sniff, Dig, Look, Tilt, Beg, Paw, Roll, Chew,
  TailChase, Zoomies, ShakeOff, Jump,
  Count
};

enum class DogMood : uint8_t {
  Calm, Happy, Excited, Startled, Dizzy, Sleepy, Curious, Proud,
};

struct DogEmotion {
  DogMood mood = DogMood::Calm;
  float intensity = 0.0f;  // 0..1
  float decayRate = 0.25f; // intensity lost per second
  float hold = 0.0f;       // seconds before decay starts

  void set(DogMood m, float i, float decay, float holdSec = 0.0f) {
    mood = m;
    intensity = clampf(i, 0.0f, 1.0f);
    decayRate = decay;
    hold = holdSec;
  }
  void update(float dt) {
    if (mood == DogMood::Calm) return;
    if (hold > 0.0f) {
      hold -= dt;
      return;
    }
    intensity -= decayRate * dt;
    if (intensity <= 0.0f) {
      intensity = 0.0f;
      mood = DogMood::Calm;
    }
  }
};

enum class DogEventType : uint8_t {
  None = 0,
  Gentle,        // gentle sway: petting
  Shake,         // vigorous shake (strong IMU)
  Flick,         // single sharp flick
  Bounce,        // rhythmic bounce
  Tilt,          // sustained tilt
  Spin,          // sustained rotation
  Flip,          // inverted
  Still,         // long stillness
  Call,          // TouchKey short press
  Play,          // TouchKey double press
  VoiceWake,     // voice wake word
  VoiceCommand,  // voice command
  Count,
};

// Lower value = higher priority.
enum class EventPriority : uint8_t {
  StrongImu = 0,
  Owner = 1,
  NormalImu = 2,
  Emotion = 3,
  Autonomous = 4,
  Idle = 5,
};

struct DogEvent {
  DogEventType type = DogEventType::None;
  float intensity = 0.5f;
  float value = 0.0f;
  float hour = 12.0f;
  float time = 0.0f;
  uint8_t priority = (uint8_t)EventPriority::NormalImu;
  Act command = Act::None;
  bool valid = false;
};

// --- Action library ---------------------------------------------------------

enum class ActMode : uint8_t { OneShot, Loop, Sequence };

struct ActionSpec {
  Act id;
  const char *name;
  float duration;
  ActMode mode;
  bool hold;        // stays in the pose until interrupted
  DogPosture posture;
  Act next;         // Sequence: action chained on completion
};

const ActionSpec kActionSpecs[] = {
    {Act::None, "none", 0.0f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Sit, "sit", 3.0f, ActMode::OneShot, false, DogPosture::Sit, Act::None},
    {Act::Spin, "spin", 1.0f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Wag, "wag", 1.8f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Bark, "bark", 1.2f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Bow, "bow", 1.8f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Shake, "shake", 1.4f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Dance, "dance", 2.4f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Stretch, "stretch", 2.0f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Lie, "lie", 3600.0f, ActMode::Loop, true, DogPosture::Lie, Act::None},
    {Act::Sleep, "sleep", 3600.0f, ActMode::Loop, true, DogPosture::Sleep, Act::None},
    {Act::Wake, "wake", 1.1f, ActMode::Sequence, false, DogPosture::Stand, Act::None},
    {Act::Sniff, "sniff", 2.2f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Dig, "dig", 1.6f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Look, "look", 2.2f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Tilt, "tilt", 1.8f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Beg, "beg", 2.2f, ActMode::OneShot, false, DogPosture::Sit, Act::None},
    {Act::Paw, "paw", 1.6f, ActMode::OneShot, false, DogPosture::Sit, Act::None},
    {Act::Roll, "roll", 2.0f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Chew, "chew", 6.0f, ActMode::Loop, false, DogPosture::Lie, Act::None},
    {Act::TailChase, "tail_chase", 2.4f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Zoomies, "zoomies", 3.5f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::ShakeOff, "shake_off", 1.6f, ActMode::OneShot, false, DogPosture::Stand, Act::None},
    {Act::Jump, "jump", JUMP_DUR, ActMode::OneShot, false, DogPosture::Stand, Act::None},
};
constexpr int kActionSpecCount = (int)(sizeof(kActionSpecs) / sizeof(kActionSpecs[0]));

const ActionSpec &specOf(Act a) {
  const int i = (int)a;
  if (i < 0 || i >= kActionSpecCount) return kActionSpecs[0];
  return kActionSpecs[i];
}

// Action names exposed to the serial console and the web page. The order is
// the button order; `run`, `trot`, `peek`, `enter`, `exit`, `call` are
// controller commands handled by action() rather than procedural poses.
const char *const kActionNames[] = {
    "sit", "spin", "wag", "bark", "bow", "shake", "dance", "stretch",
    "jump", "run", "trot",
    "lie", "sleep", "wake", "sniff", "dig", "look", "tilt", "beg", "paw",
    "roll", "chew", "zoomies", "tail_chase", "shake_off",
    "peek", "enter", "exit", "call"};

Act actFromName(const char *name) {
  if (!name) return Act::None;
  if (!std::strcmp(name, "rest")) return Act::Lie;
  if (!std::strcmp(name, "tailchase")) return Act::TailChase;
  if (!std::strcmp(name, "shakeoff")) return Act::ShakeOff;
  for (int i = 1; i < kActionSpecCount; i++) {
    if (!std::strcmp(name, kActionSpecs[i].name)) return kActionSpecs[i].id;
  }
  return Act::None;
}

float eventCooldown(DogEventType t) {
  switch (t) {
    case DogEventType::Gentle: return 2.4f;
    case DogEventType::Shake: return 0.85f;
    case DogEventType::Flick: return 0.45f;
    case DogEventType::Bounce: return 1.6f;
    case DogEventType::Tilt: return 2.0f;
    case DogEventType::Spin: return 1.8f;
    case DogEventType::Flip: return 2.6f;
    case DogEventType::Still: return 8.0f;
    case DogEventType::Call: return 0.35f;
    case DogEventType::Play: return 0.6f;
    case DogEventType::VoiceWake: return 0.5f;
    case DogEventType::VoiceCommand: return 0.15f;
    default: return 0.0f;
  }
}

uint8_t eventPriority(DogEventType t) {
  switch (t) {
    case DogEventType::Shake: return (uint8_t)EventPriority::StrongImu;
    case DogEventType::Call:
    case DogEventType::Play:
    case DogEventType::VoiceWake:
    case DogEventType::VoiceCommand:
      return (uint8_t)EventPriority::Owner;
    default: return (uint8_t)EventPriority::NormalImu;
  }
}

// --- Autonomous behaviour candidates ----------------------------------------

enum AutoKind : uint8_t { AK_ACT = 0, AK_WANDER, AK_HOME, AK_REST };

struct AutoCand {
  int8_t act;   // Act for AK_ACT
  uint8_t kind; // AutoKind
  float base;   // baseWeight
};

const AutoCand kAutoCands[] = {
    {(int8_t)Act::Look, AK_ACT, 1.3f},
    {(int8_t)Act::Sniff, AK_ACT, 1.1f},
    {(int8_t)Act::Tilt, AK_ACT, 0.8f},
    {(int8_t)Act::Wag, AK_ACT, 0.9f},
    {(int8_t)Act::Sit, AK_ACT, 0.8f},
    {(int8_t)Act::Stretch, AK_ACT, 0.5f},
    {(int8_t)Act::Dig, AK_ACT, 0.4f},
    {(int8_t)Act::Bow, AK_ACT, 0.45f},
    {(int8_t)Act::Spin, AK_ACT, 0.35f},
    {(int8_t)Act::Dance, AK_ACT, 0.25f},
    {(int8_t)Act::TailChase, AK_ACT, 0.25f},
    {(int8_t)Act::Zoomies, AK_ACT, 0.2f},
    {(int8_t)Act::Chew, AK_ACT, 0.15f},
    {(int8_t)Act::Roll, AK_ACT, 0.18f},
    {(int8_t)Act::Beg, AK_ACT, 0.15f},
    {(int8_t)Act::Paw, AK_ACT, 0.2f},
    {(int8_t)Act::Jump, AK_ACT, 0.22f},
    {(int8_t)Act::Bark, AK_ACT, 0.15f},
    {(int8_t)Act::ShakeOff, AK_ACT, 0.12f},
    {(int8_t)Act::Lie, AK_ACT, 0.35f},
    {(int8_t)Act::Sleep, AK_ACT, 0.12f},
    {(int8_t)Act::None, AK_WANDER, 2.4f},
    {(int8_t)Act::None, AK_HOME, 0.25f},
    {(int8_t)Act::None, AK_REST, 0.3f},
};
constexpr int kAutoCandCount = (int)(sizeof(kAutoCands) / sizeof(kAutoCands[0]));
constexpr int kRepeatSlots = (int)Act::Count + 4;

// Mood preference for an autonomous candidate (weight = base * mood * ...).
float moodCandidateWeight(DogMood mood, const AutoCand &c) {
  if (c.kind == AK_WANDER) {
    switch (mood) {
      case DogMood::Happy: return 1.25f;
      case DogMood::Excited: return 1.6f;
      case DogMood::Curious: return 1.6f;
      case DogMood::Sleepy: return 0.3f;
      case DogMood::Startled: return 0.5f;
      case DogMood::Dizzy: return 0.4f;
      case DogMood::Proud: return 1.0f;
      default: return 1.1f;
    }
  }
  if (c.kind == AK_HOME) {
    switch (mood) {
      case DogMood::Sleepy: return 2.5f;
      case DogMood::Dizzy: return 1.3f;
      case DogMood::Startled: return 1.5f;
      case DogMood::Happy: return 0.5f;
      case DogMood::Excited: return 0.3f;
      case DogMood::Curious: return 0.6f;
      default: return 0.8f;
    }
  }
  if (c.kind == AK_REST) {
    switch (mood) {
      case DogMood::Sleepy: return 3.0f;
      case DogMood::Dizzy: return 2.0f;
      case DogMood::Happy: return 0.35f;
      case DogMood::Excited: return 0.2f;
      case DogMood::Curious: return 0.5f;
      case DogMood::Startled: return 0.4f;
      case DogMood::Proud: return 0.7f;
      default: return 1.0f;
    }
  }
  const Act a = (Act)c.act;
  switch (mood) {
    case DogMood::Happy:
      switch (a) {
        case Act::Wag: return 2.6f;
        case Act::Jump: return 2.0f;
        case Act::Bow: return 1.8f;
        case Act::Spin: return 1.6f;
        case Act::Dance: return 1.6f;
        case Act::Zoomies: return 1.4f;
        case Act::Roll: return 1.4f;
        case Act::Paw: return 1.3f;
        case Act::Lie: return 0.5f;
        case Act::Sleep: return 0.4f;
        default: return 1.0f;
      }
    case DogMood::Excited:
      switch (a) {
        case Act::TailChase: return 2.6f;
        case Act::Zoomies: return 2.8f;
        case Act::Spin: return 2.0f;
        case Act::Dance: return 2.0f;
        case Act::Jump: return 2.0f;
        case Act::Wag: return 1.8f;
        case Act::Lie: return 0.2f;
        case Act::Sleep: return 0.15f;
        default: return 1.0f;
      }
    case DogMood::Curious:
      switch (a) {
        case Act::Sniff: return 2.6f;
        case Act::Tilt: return 2.2f;
        case Act::Look: return 1.8f;
        case Act::Dig: return 1.8f;
        case Act::Lie: return 0.6f;
        case Act::Sleep: return 0.4f;
        default: return 1.0f;
      }
    case DogMood::Sleepy:
      switch (a) {
        case Act::Lie: return 3.0f;
        case Act::Sleep: return 3.0f;
        case Act::Chew: return 1.2f;
        case Act::Look: return 0.6f;
        case Act::Zoomies: return 0.05f;
        case Act::Spin: return 0.2f;
        case Act::Dance: return 0.15f;
        default: return 0.6f;
      }
    case DogMood::Startled:
      switch (a) {
        case Act::Look: return 2.0f;
        case Act::ShakeOff: return 1.6f;
        case Act::Bark: return 1.3f;
        case Act::Sit: return 0.8f;
        case Act::Zoomies: return 0.1f;
        case Act::Lie: return 0.4f;
        case Act::Sleep: return 0.3f;
        default: return 0.8f;
      }
    case DogMood::Dizzy:
      switch (a) {
        case Act::Lie: return 2.2f;
        case Act::Sit: return 1.6f;
        case Act::Roll: return 0.8f;
        case Act::Spin: return 0.1f;
        case Act::TailChase: return 0.1f;
        case Act::Zoomies: return 0.1f;
        default: return 0.7f;
      }
    case DogMood::Proud:
      switch (a) {
        case Act::Sit: return 2.0f;
        case Act::Beg: return 1.8f;
        case Act::Paw: return 1.8f;
        case Act::Wag: return 1.5f;
        case Act::Look: return 1.2f;
        default: return 1.0f;
      }
    default: // Calm
      switch (a) {
        case Act::Look: return 1.4f;
        case Act::Sniff: return 1.2f;
        case Act::Sit: return 1.2f;
        case Act::Tilt: return 1.0f;
        case Act::Zoomies: return 0.5f;
        case Act::Dance: return 0.5f;
        default: return 1.0f;
      }
  }
}

// --- The dog model ----------------------------------------------------------

class DogModelImpl : public Model {
 public:
  DogModelImpl() {
    // The material: the dog's own texture, opaque, cel-shaded.
    dogShader_ = g3::Shader{};
    // Same soft cartoon stage as the diorama; the sampler multiplies the
    // resulting colour by the RGB565 base-colour texture of the dog.
    dogShader_.vertex = &toonVertexShader;
    dogMat_ = dog_model::mat0;
    dogMat_.shader = &dogShader_;
    dogMat_.blendMode = g3::BlendMode::NONE;
    dogMat_.flags = g3::MaterialFlags::TEXTURE;
    dogMat_.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
    dogMat_.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
    // The dog texture is 512 KiB in flash and read every frame. Flash is in
    // DIO mode on this board and its cache is small, so a copy in PSRAM (the
    // library's advice for often-read textures) is measurably cheaper to
    // sample per texel; fall back to the flash copy when PSRAM is full.
    const size_t texBytes = sizeof(dog_model::tex0Data);
    dogTexMem_ = modelAlloc(texBytes);
    if (dogTexMem_) {
      std::memcpy(dogTexMem_, dog_model::tex0Data, texBytes);
      dogTex_ = dog_model::tex0;
      dogTex_.pixels = dogTexMem_;
      dogMat_.texture = &dogTex_;
    }

    // Pose memory goes to the large off-core heap (PSRAM on the board) so
    // internal SRAM stays free for Wi-Fi and the LCD strip buffers. The
    // bind-pose transforms used by procedural poses live right after it.
    const size_t need = rig::Instance::bytes(dog_model::scene);
    const size_t bindBytes = sizeof(g3::mat4f) * (size_t)kMaxNodes;
    rigMem_ = modelAlloc(need + bindBytes);
    if (rigMem_ && rig_.init(dog_model::scene, rigMem_, need)) {
      rigOk_ = true;
      bindWorld_ = reinterpret_cast<g3::mat4f *>(static_cast<uint8_t *>(rigMem_) + need);
      // Cache the bind-pose world transforms so procedural poses can rotate
      // bones around model-space axes (lateral X, up Y, forward Z).
      rig_.poseBind();
      rig_.update();
      bindCount_ = rig_.nodeCount();
      if (bindCount_ > kMaxNodes) bindCount_ = kMaxNodes;
      for (int i = 0; i < bindCount_; i++) bindWorld_[i] = rig_.world(i);
      for (int i = 0; i < kRepeatSlots; i++) repeatPen_[i] = 1.0f;
      minCands_ = static_cast<MinCand *>(modelAlloc(sizeof(MinCand) * kMaxMinCands));
      if (minCands_) buildMinCandidates();
      buildHouseMeshes();
      poseAnimating(0.0f);
    }
  }

  ~DogModelImpl() override {
    if (rigMem_) {
      rig_.deinit();
      modelFree(rigMem_);
      rigMem_ = nullptr;
    }
    if (minCands_) {
      modelFree(minCands_);
      minCands_ = nullptr;
    }
    if (dogTexMem_) {
      modelFree(dogTexMem_);
      dogTexMem_ = nullptr;
    }
  }

  const char *id() const override { return "dog"; }
  const char *title() const override { return "Dog"; }

  void build(g3::Graphics3D &r, const ModelMaterials &m, ModelStage stage,
             const ModelContext &ctx) const override {
    if (stage != ModelStage::Lit) return;
    camX_ = ctx.camEye.x;
    camY_ = ctx.camEye.y;
    camZ_ = ctx.camEye.z;
    // The doghouse is part of the dog model, so it appears and disappears
    // together with the dog when the model is swapped.
    drawHouse(r, m, ctx);
    if (!rigOk_ || !visible_) return;
    // The dog stands at its own origin in the glTF (feet on y = 0, facing +Z).
    // Its wander position and heading are applied as a scene placement around
    // the rig, and the whole dog is scaled down to fit the diorama. groundLift_
    // keeps the lowest skinned vertex on the floor for the current pose.
    if (!animating_) {
      // A frame without an updateParticles() yet still draws an animated pose.
      poseAnimating(0.0f);
    }
    if (r.pushState()) {
      r.translate(posX_, hopY_ + groundLift_, posZ_);
      r.rotate(yaw_ + extraYaw_ + spinAngle_, 0.0f, 1.0f, 0.0f);
      r.scale(DOG_SCALE, DOG_SCALE, DOG_SCALE);
      r.setMaterial(dogMat_);
      rig_.put(r);
      r.popState();
    }
  }

  // --- Named actions -------------------------------------------------------
  bool action(const char *name) const override {
    if (!name) return false;
    if (!std::strcmp(name, "stop") || !std::strcmp(name, "none")) {
      cancelAction();
      behavior_ = DogBehavior::Idle;
      idleT_ = 0.5f;
      return true;
    }
    if (!std::strcmp(name, "call")) {
      DogEvent e;
      e.type = DogEventType::Call;
      e.intensity = 0.9f;
      e.time = time_;
      e.priority = eventPriority(DogEventType::Call);
      e.valid = true;
      submitEvent(e);
      return true;
    }
    if (!std::strcmp(name, "enter")) {
      if (houseState_ == HouseState::Outside) {
        restAfterEnter_ = false;
        startEnter();
      } else if (houseState_ == HouseState::Peeking) {
        goInside();
      }
      return true;
    }
    if (!std::strcmp(name, "exit")) {
      exitThen_ = 0;
      startExit();
      return true;
    }
    if (!std::strcmp(name, "peek")) {
      if (houseState_ == HouseState::Inside) peekOut();
      return true;
    }
    if (!std::strcmp(name, "run") || !std::strcmp(name, "trot")) {
      runMode_ = !std::strcmp(name, "run");
      behavior_ = DogBehavior::Wander;
      homeTarget_ = false;
      hasTarget_ = false;
      idleT_ = 0.0f;
      if (houseState_ != HouseState::Outside) {
        exitThen_ = 0;
        startExit();
        behavior_ = DogBehavior::Wander;
        hasTarget_ = false;
      } else if (!pickTarget()) {
        behavior_ = DogBehavior::Idle;
        idleT_ = 0.4f;
      }
      return true;
    }
    if (!std::strcmp(name, "jump")) {
      ensureOutsideForAction();
      behavior_ = DogBehavior::Interaction;
      startAct(Act::Jump, 0.9f, (uint8_t)EventPriority::Owner, true);
      return true;
    }
    if (!std::strcmp(name, "wake")) {
      if (posture_ == DogPosture::Sleep || posture_ == DogPosture::Lie) {
        wakeForPending_ = false;
        hasPendingWake_ = false;
        behavior_ = DogBehavior::Idle;
        startAct(Act::Wake, 1.0f, (uint8_t)EventPriority::StrongImu, true);
      } else {
        cancelAction();
      }
      return true;
    }
    Act a = actFromName(name);
    if (a == Act::None) return false;
    ensureOutsideForAction();
    behavior_ = (a == Act::Lie || a == Act::Sleep || a == Act::Chew)
                    ? DogBehavior::Rest
                    : DogBehavior::Interaction;
    if (a == Act::Lie || a == Act::Sleep) restT_ = 0.0f;
    startAct(a, 0.9f, (uint8_t)EventPriority::Owner, true);
    if (a == Act::Lie || a == Act::Sleep) emotion_.set(DogMood::Sleepy, 0.55f, 0.1f);
    return true;
  }

  int actionCount() const override {
    return (int)(sizeof(kActionNames) / sizeof(kActionNames[0]));
  }
  const char *actionName(int index) const override {
    const int n = actionCount();
    if (index < 0 || index >= n) return "";
    return kActionNames[index];
  }

  // --- Interaction input (IMU gestures / TouchKey / voice) -----------------
  void onInput(const ModelInput &in) const override {
    if (!rigOk_) return;
    DogEvent e;
    e.time = time_;
    e.intensity = clampf(in.strength, 0.05f, 1.0f);
    e.value = in.value;
    e.hour = in.hour;
    e.valid = true;
    switch (in.gesture) {
      case ModelGesture::Gentle: e.type = DogEventType::Gentle; break;
      case ModelGesture::Shake: e.type = DogEventType::Shake; break;
      case ModelGesture::Flick: e.type = DogEventType::Flick; break;
      case ModelGesture::Bounce: e.type = DogEventType::Bounce; break;
      case ModelGesture::Tilt: e.type = DogEventType::Tilt; break;
      case ModelGesture::Spin: e.type = DogEventType::Spin; break;
      case ModelGesture::Flip: e.type = DogEventType::Flip; break;
      case ModelGesture::Still: e.type = DogEventType::Still; break;
      case ModelGesture::Key: e.type = DogEventType::Call; break;
      case ModelGesture::KeyDouble: e.type = DogEventType::Play; break;
      case ModelGesture::VoiceWake: e.type = DogEventType::VoiceWake; break;
      case ModelGesture::VoiceCommand: {
        e.type = DogEventType::VoiceCommand;
        e.command = commandFromText(in.command);
        break;
      }
      default: return;
    }
    e.priority = eventPriority(e.type);
    submitEvent(e);
  }

  const char *moodName() const override {
    switch (emotion_.mood) {
      case DogMood::Happy: return "happy";
      case DogMood::Excited: return "excited";
      case DogMood::Startled: return "startled";
      case DogMood::Dizzy: return "dizzy";
      case DogMood::Sleepy: return "sleepy";
      case DogMood::Curious: return "curious";
      case DogMood::Proud: return "proud";
      default: return "calm";
    }
  }

  const char *behaviorName() const override {
    switch (behavior_) {
      case DogBehavior::Idle: return "idle";
      case DogBehavior::Wander: return "wander";
      case DogBehavior::Rest: return "rest";
      case DogBehavior::Interaction: return "interaction";
      case DogBehavior::Reaction: return "reaction";
      default: return "idle";
    }
  }
  const char *postureName() const override {
    switch (posture_) {
      case DogPosture::Stand: return "stand";
      case DogPosture::Sit: return "sit";
      case DogPosture::Lie: return "lie";
      case DogPosture::Sleep: return "sleep";
      default: return "stand";
    }
  }
  const char *locationName() const override {
    switch (location_) {
      case DogLocation::Outside: return "outside";
      case DogLocation::Inside: return "inside";
      case DogLocation::Doorway: return "doorway";
      default: return "outside";
    }
  }
  const char *currentAction() const override {
    return act_ == Act::None ? "none" : specOf(act_).name;
  }

  bool bubble(ModelBubble &out) const override {
    if (!bubbleValid_ || bubbleAge_ >= bubbleLife_ || !visible_) return false;
    if (houseState_ == HouseState::Inside) return false;
    out.valid = true;
    const float h = (posture_ == DogPosture::Lie || posture_ == DogPosture::Sleep)
                        ? -0.14f
                        : 0.0f;
    out.anchor = {posX_ + std::sin(yaw_) * 0.06f,
                  0.50f + groundLift_ + hopY_ + h,
                  posZ_ + std::cos(yaw_) * 0.06f};
    out.icon = bubbleIcon_;
    std::snprintf(out.text, sizeof(out.text), "%s", bubbleText_);
    out.age = bubbleAge_;
    out.life = bubbleLife_;
    out.serial = bubbleSerial_;
    return true;
  }

  void updateParticles(float dt, const ModelContext &ctx, const g3::vec3f &wind,
                       const g3::vec3f &shakeAccel) override {
    (void)wind;
    (void)shakeAccel;
    if (!rigOk_) return;
    // Environment context for day/night and weather-weighted behaviour.
    hour_ = ctx.hour;
    snowCover_ = ctx.snowCover;
    snowfall_ = ctx.snowfall;
    const float step = dt > 0.0f ? (dt > 0.1f ? 0.1f : dt) : 0.0f;
    if (step > 0.0f) {
      if (bubbleValid_) {
        bubbleAge_ += step;
        if (bubbleAge_ >= bubbleLife_) bubbleValid_ = false;
      }
      for (int i = 0; i < partCount_;) {
        Part &q = parts_[i];
        q.age += step;
        if (q.age >= q.life) {
          parts_[i] = parts_[--partCount_];
          continue;
        }
        q.p = q.p + q.v * step;
        q.v.y -= 0.08f * step;
        i++;
      }
    }
    poseAnimating(step);
  }

  int getParticles(ModelParticle *out, int maxCount) const override {
    int n = 0;
    for (int i = 0; i < partCount_ && n < maxCount; i++) {
      const Part &q = parts_[i];
      const float t = clampf(q.age / q.life, 0.0f, 1.0f);
      const int baseA = (int)((q.color >> 24) & 0xFFu);
      const int a = (int)((float)baseA * (1.0f - t));
      if (a <= 3) continue;
      out[n].p = q.p;
      out[n].size = q.size * (0.75f + 0.35f * (1.0f - t));
      out[n].color = (q.color & 0x00FFFFFFu) | ((uint32_t)a << 24);
      n++;
    }
    return n;
  }

 private:
  struct Part {
    g3::vec3f p = {}, v = {};
    float age = 0.0f, life = 1.0f, size = 0.012f;
    uint32_t color = 0xFFFFFFFFu;
  };

  // --- Doghouse geometry ---------------------------------------------------
  // The doghouse is static apart from the optional snow cap, so its cubes are
  // built into indexed vertex buffers once (one primitive per material group)
  // instead of regenerating ~80 putCube primitives and pushing/popping a
  // matrix for the roof and snow slopes on every frame.
  struct HouseMesh {
    g3::Vertex *verts = nullptr;  // points into houseVerts_
    g3::VertexBuffer vb = {};
    const uint16_t *idx = nullptr;
    int indexCount = 0;
  };
  static constexpr int kHouseVertsMax = 13 * 24;  // 13 cubes, 24 verts each
  static constexpr int kHouseIdxMax = 13 * 36;
  static constexpr int kHouseGroups = 5;  // 0 stone, 1 wall, 2 trunk, 3 brick, 4 snow
  g3::Vertex houseVerts_[kHouseVertsMax] = {};
  uint16_t houseIdx_[kHouseIdxMax] = {};
  HouseMesh houseMeshes_[kHouseGroups] = {};
  int houseVertUsed_ = 0, houseIdxUsed_ = 0;

  // Same six faces, winding, UVs and normals as Graphics3D::putCube(), baked
  // through the local translate/rotate matrix `xf` (translation x rotation).
  static void appendHouseCube(g3::Vertex *verts, uint16_t *idx, int &nv,
                              int &ni, const g3::mat4f &xf,
                              const g3::vec3f &center, const g3::vec3f &size) {
    static const int8_t FACE_NORMALS[6][3] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
    };
    static const int8_t FACE_CORNERS[6][4][3] = {
        {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},      // +X
        {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}},  // -X
        {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},      // +Y
        {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}},  // -Y
        {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},      // +Z
        {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}},  // -Z
    };
    static const g3::vec2f FACE_UVS[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    static const uint16_t QUAD_INDICES[6] = {0, 1, 2, 0, 2, 3};
    const g3::vec3f half = size * 0.5f;
    const uint16_t base = (uint16_t)nv;
    for (int f = 0; f < 6; f++) {
      const g3::vec3f nLocal = {(float)FACE_NORMALS[f][0], (float)FACE_NORMALS[f][1],
                                (float)FACE_NORMALS[f][2]};
      const g3::vec3f normal = xf.transformDir(nLocal);
      for (int k = 0; k < 4; k++) {
        const g3::vec3f local = {
            center.x + half.x * FACE_CORNERS[f][k][0],
            center.y + half.y * FACE_CORNERS[f][k][1],
            center.z + half.z * FACE_CORNERS[f][k][2],
        };
        g3::Vertex &v = verts[nv++];
        v.position = xf.transformPoint(local);
        v.normal = normal;
        v.uv = FACE_UVS[k];
        v.color = g3::VERTEX_WHITE;
      }
      const uint16_t b = (uint16_t)(base + f * 4);
      for (int k = 0; k < 6; k++) idx[ni++] = (uint16_t)(b + QUAD_INDICES[k]);
    }
  }

  void addHouseCube(int group, const g3::mat4f &xf, const g3::vec3f &center,
                    const g3::vec3f &size) {
    HouseMesh &h = houseMeshes_[group];
    const int v0 = houseVertUsed_, i0 = houseIdxUsed_;
    if (v0 + 24 > kHouseVertsMax || i0 + 36 > kHouseIdxMax) return;
    appendHouseCube(houseVerts_, houseIdx_, houseVertUsed_, houseIdxUsed_, xf,
                    center, size);
    if (!h.verts) {
      h.verts = houseVerts_ + v0;
      h.vb = g3::VertexBuffer{0, h.verts};
      h.idx = houseIdx_ + i0;
    }
    // Indices of a primitive are relative to the start of its own vertex
    // buffer, while the cubes are baked into one shared pool: rebase the
    // indices just written onto this group's first vertex.
    const int gv0 = (int)(h.verts - houseVerts_);
    for (int k = i0; k < houseIdxUsed_; k++) {
      houseIdx_[k] = (uint16_t)(houseIdx_[k] - gv0);
    }
    h.vb.vertexCount = (uint16_t)((houseVerts_ + houseVertUsed_) - h.verts);
    h.indexCount = (int)((houseIdx_ + houseIdxUsed_) - h.idx);
  }

  void buildHouseMeshes() {
    houseVertUsed_ = houseIdxUsed_ = 0;
    for (HouseMesh &h : houseMeshes_) h = HouseMesh{};
    const float zc = HOUSE_Z;
    const g3::mat4f I = g3::mat4f::identity();
    // stone: plinth, doormat, nameplate
    addHouseCube(0, I, {HOUSE_X, 0.006f, zc}, {0.36f, 0.012f, 0.32f});
    addHouseCube(0, I, {HOUSE_X, 0.012f, zc + 0.185f}, {0.20f, 0.012f, 0.11f});
    addHouseCube(0, I, {HOUSE_X, 0.222f, zc + 0.148f}, {0.09f, 0.022f, 0.008f});
    // wall
    addHouseCube(1, I, {HOUSE_X, 0.13f, zc}, {0.30f, 0.22f, 0.26f});
    // trunk: doorway + posts + lintel
    addHouseCube(2, I, {HOUSE_X, 0.112f, zc + 0.131f}, {0.16f, 0.204f, 0.012f});
    addHouseCube(2, I, {HOUSE_X - 0.09f, 0.115f, zc + 0.136f}, {0.022f, 0.20f, 0.018f});
    addHouseCube(2, I, {HOUSE_X + 0.09f, 0.115f, zc + 0.136f}, {0.022f, 0.20f, 0.018f});
    addHouseCube(2, I, {HOUSE_X, 0.222f, zc + 0.136f}, {0.202f, 0.024f, 0.018f});
    // brick roof slopes and their snow caps (each tilted around Z)
    for (int s = -1; s <= 1; s += 2) {
      const float angle = (float)(-s) * 0.588f;
      const g3::mat4f roofXf =
          g3::mat4f::translation(HOUSE_X + (float)s * 0.09f, 0.30f, zc) *
          g3::mat4f::rotation(angle, {0.0f, 0.0f, 1.0f});
      addHouseCube(3, roofXf, {0.0f, 0.0f, 0.0f}, {0.23f, 0.028f, 0.32f});
      const g3::mat4f snowXf =
          g3::mat4f::translation(HOUSE_X + (float)s * 0.09f, 0.325f, zc) *
          g3::mat4f::rotation(angle, {0.0f, 0.0f, 1.0f});
      addHouseCube(4, snowXf, {0.0f, 0.0f, 0.0f}, {0.235f, 0.028f, 0.33f});
    }
    addHouseCube(4, I, {HOUSE_X, 0.045f, zc}, {0.37f, 0.014f, 0.33f});  // snow skirt
  }

  void submitHouseMesh(g3::Graphics3D &r, int group,
                       const g3::Material &mat) const {
    const HouseMesh &h = houseMeshes_[group];
    if (!h.verts || h.indexCount <= 0) return;
    r.setMaterial(mat);
    const g3::Primitive prim = {g3::PrimitiveType::TRIANGLES, 0,
                                (uint16_t)h.indexCount, &h.vb, h.idx, nullptr};
    r.putPrimitive(prim);
  }

  void drawHouse(g3::Graphics3D &r, const ModelMaterials &m,
                 const ModelContext &ctx) const {
    if (houseVertUsed_ <= 0) return;
    const bool snowy = ctx.snowCover > 0.35f;
    if (m.stone) submitHouseMesh(r, 0, *m.stone);
    if (m.wall) submitHouseMesh(r, 1, *m.wall);
    if (m.trunk) submitHouseMesh(r, 2, *m.trunk);
    if (m.brick) submitHouseMesh(r, 3, *m.brick);
    if (snowy && m.snow) submitHouseMesh(r, 4, *m.snow);
  }

  // --- Bubble / particles helpers -----------------------------------------
  // Per-icon cooldown: each bubble type only appears occasionally even if
  // the same event keeps firing.
  static float bubbleIconCooldown(uint8_t icon) {
    switch (icon) {
      case 1: return 18.0f;  // heart
      case 2: return 14.0f;  // note
      case 3: return 30.0f;  // "!" (rare startle only)
      case 4: return 16.0f;  // question
      case 5: return 16.0f;  // Zzz
      case 6: return 20.0f;  // drop
      case 7: return 14.0f;  // sparkle
      case 8: return 12.0f;  // snowflake
      default: return 15.0f;
    }
  }
  void showBubble(uint8_t icon, const char *text, float life) const {
    bubbleIcon_ = icon;
    std::snprintf(bubbleText_, sizeof(bubbleText_), "%s", text ? text : "");
    bubbleAge_ = 0.0f;
    bubbleLife_ = life > 0.1f ? life : 0.1f;
    bubbleValid_ = true;
    bubbleSerial_++;
  }
  // Throttled bubble request: a global gap plus per-icon cooldown keeps
  // bubbles occasional instead of popping on every event.
  void setBubble(uint8_t icon, const char *text, float life) const {
    if (bubbleGlobalCd_ > 0.0f) return;
    if (icon >= 1 && icon <= 8 && bubbleIconCd_[icon] > 0.0f) return;
    showBubble(icon, text, life);
    bubbleGlobalCd_ = 12.0f;
    if (icon >= 1 && icon <= 8) bubbleIconCd_[icon] = bubbleIconCooldown(icon);
  }
  // "!" is reserved for a rare genuine startle (e.g. shaken awake). It has a
  // long cooldown; otherwise a snowflake bubble is shown instead so the
  // exclamation mark does not keep popping up while the globe is shaken.
  void setExclaimBubble(float life) const {
    if (bubbleIconCd_[3] <= 0.0f && bubbleGlobalCd_ <= 0.0f) {
      setBubble(3, "", life);
    } else {
      setBubble(8, "", life);
    }
  }
  void spawnPart(const g3::vec3f &p, const g3::vec3f &v, float life, float size,
                 uint32_t argb) const {
    if (partCount_ >= (int)(sizeof(parts_) / sizeof(parts_[0]))) return;
    parts_[partCount_++] = Part{p, v, 0.0f, life, size, argb};
  }
  void spawnHearts(int n, float power) const {
    const float baseY = groundLift_ + hopY_ + 0.20f;
    for (int i = 0; i < n; i++) {
      const float ang = rnd01() * 6.28318530f;
      spawnPart({posX_ + (rnd01() - 0.5f) * 0.14f, baseY + rnd01() * 0.12f,
                 posZ_ + (rnd01() - 0.5f) * 0.14f},
                {std::cos(ang) * 0.05f * power, 0.15f + 0.10f * power,
                 std::sin(ang) * 0.05f * power},
                1.0f + rnd01() * 0.5f, 0.013f, 0xFFFF5A7Au);
    }
  }
  void spawnSnowBits(int n, float power) const {
    for (int i = 0; i < n; i++) {
      const float ang = rnd01() * 6.28318530f;
      const float sp = 0.10f + 0.16f * rnd01();
      spawnPart({posX_ + (rnd01() - 0.5f) * 0.16f, 0.03f + rnd01() * 0.04f,
                 posZ_ + (rnd01() - 0.5f) * 0.16f},
                {std::cos(ang) * sp, 0.14f + 0.12f * power, std::sin(ang) * sp},
                0.55f + rnd01() * 0.35f, 0.010f, 0xFFFFFFFFu);
    }
  }
  void spawnSparkles(int n, float power) const {
    const float baseY = groundLift_ + hopY_ + 0.24f;
    for (int i = 0; i < n; i++) {
      const float ang = rnd01() * 6.28318530f;
      spawnPart({posX_ + (rnd01() - 0.5f) * 0.18f, baseY + rnd01() * 0.10f,
                 posZ_ + (rnd01() - 0.5f) * 0.18f},
                {std::cos(ang) * 0.06f * power, 0.10f + 0.08f * power,
                 std::sin(ang) * 0.06f * power},
                0.8f + rnd01() * 0.4f, 0.011f, 0xFFFFD86Bu);
    }
  }

  // Small deterministic RNG (xorshift32).
  uint32_t nextRand() const {
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    return rng_;
  }
  float rnd01() const { return (float)(nextRand() >> 8) * (1.0f / 16777216.0f); }
  float rndRange(float a, float b) const { return a + (b - a) * rnd01(); }

  // --- Floor navigation ----------------------------------------------------
  static bool floorSpotOk(float x, float z) {
    if (x * x + z * z > FLOOR_R * FLOOR_R) return false;
    // Doghouse footprint (with a small margin), leaving the doorway open.
    if (x > -0.19f && x < 0.19f && z > -0.62f && z < -0.27f) return false;
    for (const auto &d : DRIFT_XZ) {
      const float dx = x - d[0], dz = z - d[1];
      if (dx * dx + dz * dz < DRIFT_KEEP * DRIFT_KEEP) return false;
    }
    for (const auto &t : TREE_XZ) {
      const float dx = x - t[0], dz = z - t[1];
      if (dx * dx + dz * dz < TREE_KEEP * TREE_KEEP) return false;
    }
    return true;
  }

  static bool pathClear(float x0, float z0, float x1, float z1) {
    const float dx = x1 - x0, dz = z1 - z0;
    const float dist = std::sqrt(dx * dx + dz * dz);
    int n = (int)(dist / 0.04f) + 1;
    if (n < 1) n = 1;
    for (int i = 0; i <= n; i++) {
      const float t = (float)i / (float)n;
      if (!floorSpotOk(x0 + dx * t, z0 + dz * t)) return false;
    }
    return true;
  }

  bool pickTarget() const {
    for (int k = 0; k < 32; k++) {
      const float ang = rnd01() * 6.28318530f;
      const float rr = FLOOR_R * std::sqrt(rnd01());
      const float tx = std::cos(ang) * rr, tz = std::sin(ang) * rr;
      if (!floorSpotOk(tx, tz)) continue;
      const float dx = tx - posX_, dz = tz - posZ_;
      if (dx * dx + dz * dz < 0.10f * 0.10f) continue;
      if (!pathClear(posX_, posZ_, tx, tz)) continue;
      targetX_ = tx;
      targetZ_ = tz;
      hasTarget_ = true;
      return true;
    }
    return false;
  }

  // Return-to-house goal: the spot in front of the doghouse doorway.
  bool pickHomeTarget() const {
    const float cand[][2] = {
        {HOUSE_X, DOOR_Z}, {HOUSE_X + 0.05f, DOOR_Z + 0.02f},
        {HOUSE_X - 0.05f, DOOR_Z + 0.02f}, {HOUSE_X, DOOR_Z + 0.06f},
    };
    for (const auto &c : cand) {
      if (!floorSpotOk(c[0], c[1])) continue;
      if (!pathClear(posX_, posZ_, c[0], c[1])) continue;
      targetX_ = c[0];
      targetZ_ = c[1];
      hasTarget_ = true;
      return true;
    }
    return false;
  }

  // A spot in front of the diorama (near the viewer) for "come here" calls.
  bool pickApproachSpot(float &tx, float &tz) const {
    const float cand[][2] = {
        {-0.08f, 0.24f}, {0.08f, 0.24f}, {-0.16f, 0.20f}, {0.16f, 0.20f},
        {0.0f, 0.16f},   {-0.22f, 0.10f}, {0.22f, 0.10f}, {0.0f, 0.06f},
    };
    float best = 1e9f;
    bool found = false;
    for (const auto &c : cand) {
      if (!floorSpotOk(c[0], c[1])) continue;
      if (!pathClear(posX_, posZ_, c[0], c[1])) continue;
      const float dx = c[0] - posX_, dz = c[1] - posZ_;
      const float d2 = dx * dx + dz * dz;
      if (d2 < best) {
        best = d2;
        tx = c[0];
        tz = c[1];
        found = true;
      }
    }
    return found;
  }

  // --- Rig helpers ---------------------------------------------------------
  // Rotate `node` around a model-space axis (X lateral, Y up, Z forward) by
  // `angle` radians in the bone's bind frame.
  void rotM(uint16_t node, float angle, const g3::vec3f &axis) const {
    if (angle == 0.0f || node >= bindCount_) return;
    const g3::mat4f &w = bindWorld_[node];
    const g3::vec3f local = {w.m[0] * axis.x + w.m[1] * axis.y + w.m[2] * axis.z,
                             w.m[4] * axis.x + w.m[5] * axis.y + w.m[6] * axis.z,
                             w.m[8] * axis.x + w.m[9] * axis.y + w.m[10] * axis.z};
    rig_.rotate((int)node, angle, local);
  }

  // Lowest skinned vertex height in model space (Y up, feet at ~0). Used to
  // snap procedural poses onto the ground plane so nothing floats or sinks.
  //
  // Only vertices low on the body can touch the floor, so the candidates
  // (about 1/8 of the mesh, with their normalized skin weights) are picked
  // once in the constructor and cached in PSRAM; the per-frame scan then
  // reads that compact table instead of all 860 vertices from flash and the
  // weight array for every frame. Falls back to the full scan if the cache
  // could not be allocated.
  struct MinCand {
    float x, y, z;
    float w[4];
    uint8_t joint[4];
    uint8_t count;
  };
  static constexpr int kMaxMinCands = 256;
  mutable MinCand *minCands_ = nullptr;
  mutable int minCandCount_ = 0;

  void buildMinCandidates() {
    const g3::VertexBuffer &vb = dog_model::mesh0Prim0Vb;
    const g3::PackedVertex *pv = vb.packed;
    const g3::SkinVertex *w = dog_model::mesh0Prim0Weights;
    if (!pv || !w) return;
    const int jointCount = dog_model::skin0.jointCount;
    float minY = 1e9f, maxY = -1e9f;
    for (int i = 0; i < vb.vertexCount; i++) {
      const float y = pv[i].position[1] * vb.scale.y + vb.bias.y;
      if (y < minY) minY = y;
      if (y > maxY) maxY = y;
    }
    const float limit = minY + 0.16f * (maxY - minY);
    int n = 0;
    for (int i = 0; i < vb.vertexCount && n < kMaxMinCands; i++) {
      const float py = pv[i].position[1] * vb.scale.y + vb.bias.y;
      if (py > limit) continue;
      const g3::SkinVertex &s = w[i];
      MinCand &c = minCands_[n];
      c.x = pv[i].position[0] * vb.scale.x + vb.bias.x;
      c.y = py;
      c.z = pv[i].position[2] * vb.scale.z + vb.bias.z;
      c.count = 0;
      if (!s.weights[1]) {
        if (s.weights[0] && s.joints[0] < jointCount) {
          c.count = 1;
          c.joint[0] = s.joints[0];
          c.w[0] = 1.0f;
        }
      } else {
        int total = 0;
        for (int k = 0; k < 4 && s.weights[k]; k++) {
          if (s.joints[k] < jointCount) total += s.weights[k];
        }
        if (total > 0) {
          const float unit = 1.0f / (float)total;
          int used = 0;
          for (int k = 0; k < 4 && s.weights[k]; k++) {
            if (s.joints[k] >= jointCount) continue;
            c.joint[used] = s.joints[k];
            c.w[used] = (float)s.weights[k] * unit;
            used++;
          }
          c.count = (uint8_t)used;
        }
      }
      if (c.count) n++;
    }
    minCandCount_ = n;
  }

  float computeMinY() const {
    const g3::mat4f *joints = rig_.joints(dog_model::skin0);
    if (!joints) return 0.0f;
    if (!minCands_ || minCandCount_ <= 0) return computeMinYFull(joints);
    float best = 1e9f;
    for (int i = 0; i < minCandCount_; i++) {
      const MinCand &c = minCands_[i];
      if (!c.count) {
        if (0.0f < best) best = 0.0f;
        continue;
      }
      float y = 0.0f;
      if (c.count == 1) {
        const g3::mat4f &m = joints[c.joint[0]];
        y = m.m[1] * c.x + m.m[5] * c.y + m.m[9] * c.z + m.m[13];
      } else {
        for (int k = 0; k < c.count; k++) {
          const g3::mat4f &m = joints[c.joint[k]];
          y += c.w[k] * (m.m[1] * c.x + m.m[5] * c.y + m.m[9] * c.z + m.m[13]);
        }
      }
      if (y < best) best = y;
    }
    return best < 1e8f ? best : 0.0f;
  }

  // Fallback: full scan over the skinned mesh (used only if minCands_ could
  // not be allocated or has no entry).
  float computeMinYFull(const g3::mat4f *joints) const {
    const g3::VertexBuffer &vb = dog_model::mesh0Prim0Vb;
    const g3::PackedVertex *pv = vb.packed;
    const g3::SkinVertex *w = dog_model::mesh0Prim0Weights;
    if (!pv || !w) return 0.0f;
    const int jointCount = dog_model::skin0.jointCount;
    float best = 1e9f;
    for (int i = 0; i < vb.vertexCount; i++) {
      const g3::vec3f p = {pv[i].position[0] * vb.scale.x + vb.bias.x,
                           pv[i].position[1] * vb.scale.y + vb.bias.y,
                           pv[i].position[2] * vb.scale.z + vb.bias.z};
      const g3::SkinVertex &s = w[i];
      float y = 0.0f;
      if (!s.weights[1]) {
        if (s.weights[0] && s.joints[0] < jointCount) {
          const g3::mat4f &m = joints[s.joints[0]];
          y = m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13];
        }
      } else {
        int total = 0;
        for (int k = 0; k < 4 && s.weights[k]; k++) {
          if (s.joints[k] < jointCount) total += s.weights[k];
        }
        if (total > 0) {
          const float unit = 1.0f / (float)total;
          for (int k = 0; k < 4 && s.weights[k]; k++) {
            if (s.joints[k] >= jointCount) continue;
            const g3::mat4f &m = joints[s.joints[k]];
            const float ww = (float)s.weights[k] * unit;
            y += ww * (m.m[1] * p.x + m.m[5] * p.y + m.m[9] * p.z + m.m[13]);
          }
        }
      }
      if (y < best) best = y;
    }
    return best < 1e8f ? best : 0.0f;
  }

  // --- Event submission / scheduling --------------------------------------
  static Act commandFromText(const char *text) {
    if (!text || !*text) return Act::None;
    if (!std::strcmp(text, "call")) return Act::Look;  // handled by caller as Look
    if (!std::strcmp(text, "wake")) return Act::Look;
    if (!std::strcmp(text, "jump")) return Act::Jump;
    return actFromName(text);
  }

  void submitEvent(const DogEvent &e) const {
    if (!e.valid) return;
    if (e.type != DogEventType::Still) stillT_ = 0.0f;
    if (queueCount_ < kEventQueueMax) {
      queue_[queueCount_++] = e;
      return;
    }
    // Queue full: replace the lowest-priority (largest number) oldest event
    // when the new one is at least as important.
    int worst = 0;
    for (int i = 1; i < queueCount_; i++) {
      if (queue_[i].priority > queue_[worst].priority ||
          (queue_[i].priority == queue_[worst].priority &&
           queue_[i].time < queue_[worst].time)) {
        worst = i;
      }
    }
    if (e.priority <= queue_[worst].priority) queue_[worst] = e;
  }

  bool canAcceptEvent(const DogEvent &e) const {
    const int ti = (int)e.type;
    if (ti < 0 || ti >= (int)DogEventType::Count) return false;
    if (cooldown_[ti] > 0.0f) return false;
    if (act_ != Act::None) {
      // Lower priority number = more important; strong events may preempt.
      if (e.priority > actPriority_) return false;
      if (act_ == Act::Wake && wakeForPending_) return false;
    }
    return true;
  }

  void processEvents() const {
    if (queueCount_ == 0) return;
    // Drop stale events instead of piling them up.
    for (int i = 0; i < queueCount_;) {
      if (time_ - queue_[i].time > kEventTTL) {
        queue_[i] = queue_[--queueCount_];
        continue;
      }
      i++;
    }
    if (queueCount_ == 0) return;
    // Highest priority first, then oldest.
    for (int i = 1; i < queueCount_; i++) {
      DogEvent key = queue_[i];
      int j = i - 1;
      while (j >= 0 && (queue_[j].priority > key.priority ||
                        (queue_[j].priority == key.priority &&
                         queue_[j].time > key.time))) {
        queue_[j + 1] = queue_[j];
        j--;
      }
      queue_[j + 1] = key;
    }
    DogEvent ev[kEventQueueMax];
    const int n = queueCount_;
    for (int i = 0; i < n; i++) ev[i] = queue_[i];
    queueCount_ = 0;
    for (int i = 0; i < n; i++) {
      if (canAcceptEvent(ev[i])) handleEvent(ev[i]);
    }
  }

  void handleEvent(const DogEvent &e) const {
    const int ti = (int)e.type;
    if (ti >= 0 && ti < (int)DogEventType::Count) {
      cooldown_[ti] = eventCooldown(e.type);
    }
    const uint8_t pri = e.priority;

    // Sleep interrupted: wake up first, then process the event after Wake.
    if (posture_ == DogPosture::Sleep && e.type != DogEventType::Still) {
      pendingWakeEvent_ = e;
      hasPendingWake_ = true;
      wakeForPending_ = true;
      behavior_ = (pri == (uint8_t)EventPriority::StrongImu) ? DogBehavior::Reaction
                                                             : DogBehavior::Interaction;
      if (pri == (uint8_t)EventPriority::StrongImu) {
        emotion_.set(DogMood::Startled, 0.85f, 0.5f);
        setExclaimBubble(1.5f);
        spawnSnowBits(4, 0.3f);
      } else {
        emotion_.set(DogMood::Happy, 0.5f, 0.35f);
      }
      startAct(Act::Wake, 1.0f, (uint8_t)EventPriority::StrongImu, true);
      return;
    }

    switch (e.type) {
      case DogEventType::Gentle: {
        // Gentle sway / petting: happy, squint, wag; roll over when lying.
        // A dog inside the house peeks out first so the reaction is visible.
        if (houseState_ == HouseState::Inside) peekOut();
        emotion_.set(DogMood::Happy, 0.55f + 0.35f * e.intensity, 0.30f);
        behavior_ = DogBehavior::Interaction;
        setBubble(1, "", 1.6f);
        spawnHearts(3, 0.5f + 0.5f * e.intensity);
        if (posture_ == DogPosture::Lie) {
          startAct(Act::Roll, e.intensity, pri, true);
        } else {
          startAct(Act::Wag, e.intensity, pri, true);
        }
        break;
      }
      case DogEventType::Shake: {
        // Vigorous shake: startled, step back, bark, shake off the snow.
        // A dog hidden inside the house peeks out first, otherwise the whole
        // reaction would be invisible.
        if (houseState_ == HouseState::Inside) peekOut();
        emotion_.set(DogMood::Startled, 0.65f + 0.35f * e.intensity, 0.45f);
        behavior_ = DogBehavior::Reaction;
        retreatT_ = 0.35f;
        retreatSpeed_ = 0.22f * (0.5f + 0.5f * e.intensity);
        setBubble(8, "", 1.5f);  // snowflake: shaking off snow, not "!"
        spawnSnowBits(5, 0.25f + 0.2f * e.intensity);
        if (e.intensity > 0.5f) {
          startAct(Act::Bark, e.intensity, pri, true);
          queuedAct_ = Act::ShakeOff;
          queuedPriority_ = pri;
          queuedIntensity_ = e.intensity;
        } else {
          startAct(Act::ShakeOff, e.intensity, pri, true);
        }
        break;
      }
      case DogEventType::Flick: {
        // Single flick: look back, then invite to play.
        emotion_.set(DogMood::Curious, 0.5f + 0.2f * e.intensity, 0.35f);
        behavior_ = DogBehavior::Reaction;
        setBubble(4, "", 1.5f);
        startAct(Act::Look, e.intensity, pri, true);
        queuedAct_ = Act::Bow;
        queuedPriority_ = pri;
        queuedIntensity_ = e.intensity;
        break;
      }
      case DogEventType::Bounce: {
        // Rhythmic bounce: jump or dance to the beat.
        emotion_.set(DogMood::Excited, 0.6f + 0.3f * e.intensity, 0.35f);
        behavior_ = DogBehavior::Reaction;
        setBubble(2, "", 1.6f);
        if (e.intensity > 0.90f && posture_ == DogPosture::Stand &&
            houseState_ == HouseState::Outside) {
          startAct(Act::Jump, e.intensity, pri, true);
        } else {
          startAct(Act::Dance, e.intensity, pri, true);
        }
        break;
      }
      case DogEventType::Tilt: {
        // Sustained tilt: curious head tilt.
        emotion_.set(DogMood::Curious, 0.55f + 0.25f * e.intensity, 0.35f);
        behavior_ = DogBehavior::Reaction;
        setBubble(4, "", 1.6f);
        startAct(Act::Tilt, e.intensity, pri, true);
        break;
      }
      case DogEventType::Spin: {
        // Sustained rotation: chase the tail; repeated spinning makes it dizzy.
        if (spinStreakT_ > 0.0f) spinStreak_++;
        else spinStreak_ = 1;
        spinStreakT_ = 4.0f;
        behavior_ = DogBehavior::Reaction;
        if (spinStreak_ >= 2) {
          emotion_.set(DogMood::Dizzy, 0.78f, 0.35f);
          setBubble(6, "", 1.6f);
        } else {
          emotion_.set(DogMood::Excited, 0.55f + 0.3f * e.intensity, 0.35f);
          setBubble(2, "", 1.5f);
        }
        startAct(Act::TailChase, e.intensity, pri, true);
        break;
      }
      case DogEventType::Flip: {
        // Inverted: roll over and show the belly.
        emotion_.set(DogMood::Happy, 0.65f + 0.25f * e.intensity, 0.30f);
        behavior_ = DogBehavior::Reaction;
        setBubble(7, "", 1.6f);
        spawnHearts(2, 0.6f);
        startAct(Act::Roll, e.intensity, pri, true);
        break;
      }
      case DogEventType::Still: {
        // Long stillness: lie down, then doze off.
        if (posture_ == DogPosture::Sleep) break;
        if (houseState_ == HouseState::Entering || houseState_ == HouseState::Exiting) break;
        if (posture_ == DogPosture::Stand || posture_ == DogPosture::Sit) {
          if (houseState_ == HouseState::Peeking) goInside();
          emotion_.set(DogMood::Sleepy, 0.65f, 0.15f);
          behavior_ = DogBehavior::Rest;
          restT_ = 0.0f;
          startAct(Act::Lie, 1.0f, pri, true);
          setBubble(5, "", 1.6f);
        } else if (posture_ == DogPosture::Lie) {
          emotion_.set(DogMood::Sleepy, 0.90f, 0.015f);
          behavior_ = DogBehavior::Rest;
          startAct(Act::Sleep, 1.0f, pri, true);
          sleepT_ = 0.0f;
          zzzT_ = 0.0f;
          sleepDur_ = rndRange(12.0f, 22.0f);
          setBubble(5, "", 1.8f);
        }
        break;
      }
      case DogEventType::Call: {
        emotion_.set(DogMood::Happy, 0.6f + 0.25f * e.intensity, 0.30f);
        setBubble(1, "", 1.8f);
        spawnHearts(3, 0.6f);
        handleCall(e, pri);
        break;
      }
      case DogEventType::Play: {
        emotion_.set(DogMood::Excited, 0.65f + 0.25f * e.intensity, 0.35f);
        setBubble(8, "", 1.7f);
        spawnSnowBits(4, 0.4f);
        handlePlay(e, pri);
        break;
      }
      case DogEventType::VoiceWake: {
        emotion_.set(DogMood::Curious, 0.5f, 0.30f);
        behavior_ = DogBehavior::Interaction;
        setBubble(4, "", 1.5f);
        if (houseState_ == HouseState::Inside) {
          peekOut();
          behavior_ = DogBehavior::Interaction;
        }
        startAct(Act::Look, e.intensity, pri, true);
        break;
      }
      case DogEventType::VoiceCommand: {
        behavior_ = DogBehavior::Interaction;
        if (houseState_ == HouseState::Inside) {
          peekOut();
          behavior_ = DogBehavior::Interaction;
        }
        executeVoiceCommand(e.command, e, pri);
        break;
      }
      default: break;
    }
  }

  void handleCall(const DogEvent &e, uint8_t pri) const {
    behavior_ = DogBehavior::Interaction;
    if (houseState_ == HouseState::Inside) {
      peekOut();
      behavior_ = DogBehavior::Interaction;
      startAct(Act::Look, e.intensity, pri, true);
      return;
    }
    if (houseState_ == HouseState::Peeking) {
      exitThen_ = 1;
      startExit();
      return;
    }
    if (houseState_ != HouseState::Outside) return;
    float tx = 0.0f, tz = 0.0f;
    if (pickApproachSpot(tx, tz)) {
      const float dx = tx - posX_, dz = tz - posZ_;
      if (dx * dx + dz * dz > 0.12f * 0.12f) {
        cancelAction();
        behavior_ = DogBehavior::Interaction;
        targetX_ = tx;
        targetZ_ = tz;
        hasTarget_ = true;
        homeTarget_ = false;
        approachThenAct_ = true;
        approachAct_ = Act::Look;
        return;
      }
    }
    startAct(Act::Look, e.intensity, pri, true);
  }

  void handleCallAfterExit() const {
    behavior_ = DogBehavior::Interaction;
    setBubble(1, "", 1.6f);
    float tx = 0.0f, tz = 0.0f;
    if (pickApproachSpot(tx, tz)) {
      const float dx = tx - posX_, dz = tz - posZ_;
      if (dx * dx + dz * dz > 0.12f * 0.12f) {
        targetX_ = tx;
        targetZ_ = tz;
        hasTarget_ = true;
        homeTarget_ = false;
        approachThenAct_ = true;
        approachAct_ = Act::Look;
        return;
      }
    }
    startAct(Act::Look, 0.9f, (uint8_t)EventPriority::Owner, true);
  }

  void handlePlay(const DogEvent &e, uint8_t pri) const {
    behavior_ = DogBehavior::Interaction;
    if (houseState_ == HouseState::Inside) {
      peekOut();
      behavior_ = DogBehavior::Interaction;
      startAct(Act::Bow, e.intensity, pri, true);
      queuedAct_ = Act::Zoomies;
      queuedPriority_ = pri;
      queuedIntensity_ = e.intensity;
      return;
    }
    if (houseState_ == HouseState::Peeking) {
      exitThen_ = 2;
      startExit();
      return;
    }
    if (houseState_ != HouseState::Outside) return;
    startAct(Act::Bow, e.intensity, pri, true);
    queuedAct_ = Act::Zoomies;
    queuedPriority_ = pri;
    queuedIntensity_ = e.intensity;
  }

  void executeVoiceCommand(Act a, const DogEvent &e, uint8_t pri) const {
    if (a == Act::None) {
      startAct(Act::Look, e.intensity, pri, true);
      setBubble(4, "", 1.5f);
      return;
    }
    emotion_.set(DogMood::Proud, 0.5f, 0.30f);
    setBubble(7, "", 1.5f);
    spawnSparkles(2, 0.5f);
    behavior_ = (a == Act::Lie || a == Act::Sleep || a == Act::Chew)
                    ? DogBehavior::Rest
                    : DogBehavior::Interaction;
    if (a == Act::Lie || a == Act::Sleep) restT_ = 0.0f;
    startAct(a, e.intensity, pri, true);
  }

  // --- Action scheduler ----------------------------------------------------
  // OneShot actions end at their duration; Loop actions hold (or repeat until
  // their duration); Sequence actions chain through queuedAct_ / spec.next
  // (e.g. Look->Bow, Bark->ShakeOff, Bow->Zoomies, Wake->pending event).
  void startAct(Act a, float intensity, uint8_t priority, bool force) const {
    (void)force;
    if (a == Act::None) return;
    const ActionSpec &sp = specOf(a);
    if (act_ != Act::None) {
      prevAct_ = act_;
      prevT_ = actT_;
      prevDur_ = actDur_;
      prevIntensity_ = actIntensity_;
      prevWeight_ = 1.0f;
    }
    act_ = a;
    actT_ = 0.0f;
    actDur_ = sp.duration;
    actIntensity_ = clampf(intensity, 0.0f, 1.0f);
    actPriority_ = priority;
    actHold_ = sp.hold;
    posture_ = sp.posture;
    queuedAct_ = Act::None;
    approachThenAct_ = false;
    if (a == Act::Sleep) zzzT_ = 0.0f;
    if (a == Act::Lie) restT_ = 0.0f;
    if (a == Act::Zoomies) {
      hasTarget_ = false;
      runMode_ = true;
      idleT_ = 0.0f;
    }
    if (sp.hold || a == Act::Sit || a == Act::Beg || a == Act::Paw) {
      hasTarget_ = false;
    }
  }

  void cancelAction() const {
    if (act_ != Act::None) {
      prevAct_ = act_;
      prevT_ = actT_;
      prevDur_ = actDur_;
      prevIntensity_ = actIntensity_;
      prevWeight_ = 0.8f;
    }
    act_ = Act::None;
    actT_ = actDur_ = 0.0f;
    actHold_ = false;
    actPriority_ = (uint8_t)EventPriority::Idle;
    queuedAct_ = Act::None;
    if (posture_ == DogPosture::Sit || posture_ == DogPosture::Lie ||
        posture_ == DogPosture::Sleep) {
      posture_ = DogPosture::Stand;
    }
  }

  void finishAction(Act done) const {
    act_ = Act::None;
    actT_ = actDur_ = 0.0f;
    actHold_ = false;
    actPriority_ = (uint8_t)EventPriority::Idle;
    if (posture_ != DogPosture::Sleep) posture_ = DogPosture::Stand;
    onActionComplete(done);
  }

  void onActionComplete(Act done) const {
    if (done == Act::Zoomies) {
      runMode_ = false;
      moveW_ = 0.0f;
      runW_ = 0.0f;
    }
    switch (behavior_) {
      case DogBehavior::Reaction:
        behavior_ = DogBehavior::Idle;
        idleT_ = rndRange(0.7f, 1.8f);
        break;
      case DogBehavior::Interaction:
        if (approachThenAct_ && hasTarget_) break;
        behavior_ = DogBehavior::Idle;
        idleT_ = rndRange(0.8f, 1.8f);
        break;
      case DogBehavior::Rest:
        if (done == Act::Wake) {
          behavior_ = DogBehavior::Idle;
          idleT_ = rndRange(0.8f, 1.8f);
          emotion_.set(DogMood::Calm, 0.0f, 0.3f);
        }
        break;
      default:
        behavior_ = DogBehavior::Idle;
        idleT_ = rndRange(0.7f, 2.0f);
        break;
    }
  }

  void updateAction(float dt) const {
    if (prevWeight_ > 0.0f) {
      prevWeight_ -= dt / 0.18f;
      if (prevWeight_ <= 0.0f) {
        prevWeight_ = 0.0f;
        prevAct_ = Act::None;
      }
    }
    if (act_ == Act::None) return;
    if (act_ == Act::Dig) {
      digEmitT_ += dt;
      while (digEmitT_ > 0.09f) {
        digEmitT_ -= 0.09f;
        spawnSnowBits(1, 0.2f);
      }
    }
    actT_ += dt;
    if (actT_ < actDur_) return;
    const Act done = act_;
    // Wake from sleep: process the interrupt that woke the dog after waking.
    if (done == Act::Wake && wakeForPending_ && hasPendingWake_) {
      wakeForPending_ = false;
      hasPendingWake_ = false;
      act_ = Act::None;
      actT_ = actDur_ = 0.0f;
      actHold_ = false;
      actPriority_ = (uint8_t)EventPriority::Idle;
      posture_ = DogPosture::Stand;
      const DogEvent pe = pendingWakeEvent_;
      handleEvent(pe);
      return;
    }
    if (queuedAct_ != Act::None) {
      const Act nx = queuedAct_;
      const uint8_t qp = queuedPriority_;
      const float qi = queuedIntensity_;
      queuedAct_ = Act::None;
      startAct(nx, qi, qp, true);
      return;
    }
    const ActionSpec &sp = specOf(done);
    if (sp.next != Act::None) {
      startAct(sp.next, actIntensity_, actPriority_, true);
      return;
    }
    finishAction(done);
  }

  // --- House / location ----------------------------------------------------
  void setHouseOutside() const {
    houseState_ = HouseState::Outside;
    location_ = DogLocation::Outside;
  }

  void ensureOutsideForAction() const {
    if (houseState_ == HouseState::Outside) return;
    // Manual actions / web buttons bring the dog out to the doorway so the
    // pose is visible and position/visibility stay consistent.
    posX_ = HOUSE_X;
    posZ_ = DOOR_Z;
    yaw_ = 0.0f;
    visible_ = true;
    hasTarget_ = false;
    moveW_ = runW_ = 0.0f;
    setHouseOutside();
  }

  void startEnter() const {
    if (houseState_ != HouseState::Outside) return;
    cancelAction();
    houseState_ = HouseState::Entering;
    location_ = DogLocation::Doorway;
    enterIn_ = false;
    hasTarget_ = false;
    homeTarget_ = false;
    behavior_ = DogBehavior::Idle;
    idleT_ = 0.0f;
    posture_ = DogPosture::Stand;
  }

  void startExit() const {
    if (houseState_ != HouseState::Inside && houseState_ != HouseState::Peeking) return;
    const bool wasInside = houseState_ == HouseState::Inside;
    cancelAction();
    houseState_ = HouseState::Exiting;
    location_ = DogLocation::Doorway;
    visible_ = true;
    posX_ = HOUSE_X;
    yaw_ = 0.0f;
    posZ_ = wasInside ? INSIDE_Z : PEEK_Z;
    hasTarget_ = false;
    moveW_ = runW_ = 0.0f;
    behavior_ = DogBehavior::Idle;
    posture_ = DogPosture::Stand;
  }

  void peekOut() const {
    if (houseState_ != HouseState::Inside) return;
    houseState_ = HouseState::Peeking;
    location_ = DogLocation::Doorway;
    visible_ = true;
    posX_ = HOUSE_X;
    posZ_ = PEEK_Z;
    yaw_ = 0.0f;
    hasTarget_ = false;
    moveW_ = runW_ = 0.0f;
    peekT_ = rndRange(4.0f, 8.0f);
    idleT_ = 0.8f;
    emotion_.set(DogMood::Curious, 0.55f, 0.35f);
    setBubble(4, "", 1.6f);
  }

  void goInside() const {
    houseState_ = HouseState::Inside;
    location_ = DogLocation::Inside;
    visible_ = false;
    posX_ = HOUSE_X;
    posZ_ = INSIDE_Z;
    yaw_ = 0.0f;
    hasTarget_ = false;
    moveW_ = runW_ = 0.0f;
    insideT_ = rndRange(4.0f, 9.0f);
    if (behavior_ == DogBehavior::Interaction || behavior_ == DogBehavior::Reaction) {
      behavior_ = DogBehavior::Idle;
    }
  }

  // Advance the house enter/exit walk (straight line through the doorway).
  void stepHouse(float dt) const {
    if (houseState_ == HouseState::Entering) {
      if (!enterIn_) {
        const float dx = HOUSE_X - posX_, dz = DOOR_Z - posZ_;
        const float dist = std::sqrt(dx * dx + dz * dz);
        if (dist < 0.025f) {
          posX_ = HOUSE_X;
          posZ_ = DOOR_Z;
          yaw_ = PI_F;
          enterIn_ = true;
          return;
        }
        const float wantYaw = std::atan2(dx, dz);
        const float dyaw = wrapPi(wantYaw - yaw_);
        const float stepYaw = TURN_RATE * dt;
        if (std::fabs(dyaw) <= stepYaw) yaw_ = wantYaw;
        else yaw_ += dyaw > 0.0f ? stepYaw : -stepYaw;
        const float facing =
            1.0f - clampf(std::fabs(wrapPi(wantYaw - yaw_)) / 1.2f, 0.0f, 1.0f);
        const float sd = WALK_SPEED * facing * dt;
        if (sd >= dist) {
          posX_ = HOUSE_X;
          posZ_ = DOOR_Z;
        } else if (sd > 0.0f) {
          posX_ += dx / dist * sd;
          posZ_ += dz / dist * sd;
        }
        moveW_ = approach(moveW_, facing, 6.0f, dt);
        runW_ = approach(runW_, 0.0f, 7.0f, dt);
        trotT_ += dt * facing;
        return;
      }
      // Aligned at the doorway facing -Z: walk straight inside.
      posX_ = HOUSE_X;
      yaw_ = PI_F;
      moveW_ = approach(moveW_, 1.0f, 6.0f, dt);
      runW_ = approach(runW_, 0.0f, 7.0f, dt);
      trotT_ += dt;
      posZ_ -= WALK_SPEED * dt;
      if (posZ_ <= INSIDE_Z) {
        posZ_ = INSIDE_Z;
        houseState_ = HouseState::Inside;
        location_ = DogLocation::Inside;
        visible_ = false;
        moveW_ = 0.0f;
        runW_ = 0.0f;
        hasTarget_ = false;
        insideT_ = rndRange(4.0f, 9.0f);
        if (restAfterEnter_) {
          restAfterEnter_ = false;
          behavior_ = DogBehavior::Rest;
          restT_ = 0.0f;
        } else {
          behavior_ = DogBehavior::Idle;
        }
        idleT_ = 0.8f;
      }
      return;
    }
    if (houseState_ == HouseState::Exiting) {
      visible_ = true;
      posX_ = HOUSE_X;
      yaw_ = 0.0f;
      moveW_ = approach(moveW_, 1.0f, 6.0f, dt);
      runW_ = approach(runW_, 0.0f, 7.0f, dt);
      trotT_ += dt;
      posZ_ += WALK_SPEED * dt;
      if (posZ_ >= DOOR_Z) {
        posZ_ = DOOR_Z;
        setHouseOutside();
        hasTarget_ = false;
        moveW_ = 0.0f;
        runW_ = 0.0f;
        idleT_ = rndRange(0.6f, 1.4f);
        behavior_ = DogBehavior::Idle;
        if (exitThen_ == 1) {
          exitThen_ = 0;
          handleCallAfterExit();
        } else if (exitThen_ == 2) {
          exitThen_ = 0;
          behavior_ = DogBehavior::Interaction;
          startAct(Act::Bow, 0.9f, (uint8_t)EventPriority::Owner, true);
          queuedAct_ = Act::Zoomies;
          queuedPriority_ = (uint8_t)EventPriority::Owner;
          queuedIntensity_ = 0.9f;
        } else if (behavior_ == DogBehavior::Wander && !hasTarget_) {
          if (!pickTarget()) {
            behavior_ = DogBehavior::Idle;
            idleT_ = 0.5f;
          }
        }
      }
    }
  }

  // --- Movement ------------------------------------------------------------
  // Turn toward the current target and walk/run to it. Returns true on arrival.
  bool moveAlongTarget(float dt, bool run) const {
    if (!hasTarget_) return false;
    const float dx = targetX_ - posX_, dz = targetZ_ - posZ_;
    const float dist = std::sqrt(dx * dx + dz * dz);
    if (dist < 0.015f) {
      hasTarget_ = false;
      moveW_ = approach(moveW_, 0.0f, 7.0f, dt);
      runW_ = approach(runW_, 0.0f, 7.0f, dt);
      return true;
    }
    const float wantYaw = std::atan2(dx, dz);
    const float dyaw = wrapPi(wantYaw - yaw_);
    const float stepYaw = TURN_RATE * dt;
    if (std::fabs(dyaw) <= stepYaw) {
      yaw_ = wantYaw;
    } else {
      yaw_ += dyaw > 0.0f ? stepYaw : -stepYaw;
    }
    const float speed = run ? RUN_SPEED : WALK_SPEED;
    const float facing =
        1.0f - clampf(std::fabs(wrapPi(wantYaw - yaw_)) / 1.2f, 0.0f, 1.0f);
    const float stepDist = speed * facing * dt;
    if (stepDist >= dist) {
      posX_ = targetX_;
      posZ_ = targetZ_;
      hasTarget_ = false;
      moveW_ = approach(moveW_, 0.0f, 7.0f, dt);
      runW_ = approach(runW_, 0.0f, 7.0f, dt);
      return true;
    }
    if (stepDist > 0.0f) {
      const float nx = posX_ + dx / dist * stepDist;
      const float nz = posZ_ + dz / dist * stepDist;
      if (!floorSpotOk(nx, nz)) {
        hasTarget_ = false;
        return false;
      }
      posX_ = nx;
      posZ_ = nz;
    }
    const float rr = posX_ * posX_ + posZ_ * posZ_;
    if (rr > FLOOR_R * FLOOR_R) {
      const float s = FLOOR_R / std::sqrt(rr);
      posX_ *= s;
      posZ_ *= s;
    }
    moveW_ = approach(moveW_, facing, 6.0f, dt);
    runW_ = approach(runW_, run ? facing : 0.0f, 6.0f, dt);
    trotT_ += dt * (facing * (run ? 0.0f : 1.0f));
    runT_ += dt * (facing * (run ? 1.0f : 0.0f));
    return false;
  }

  // Short backward step when startled.
  void stepRetreat(float dt) const {
    if (retreatT_ <= 0.0f) return;
    const float speed = retreatSpeed_ * dt;
    const float fx = std::sin(yaw_), fz = std::cos(yaw_);
    const float nx = posX_ - fx * speed, nz = posZ_ - fz * speed;
    if (floorSpotOk(nx, nz)) {
      posX_ = nx;
      posZ_ = nz;
    }
  }

  // --- Behaviour selector (weighted random) --------------------------------
  float contextWeight(const AutoCand &c) const {
    const bool night = (hour_ >= 21.0f || hour_ < 6.0f);
    const bool snowy = (snowCover_ > 0.3f || snowfall_ > 0.2f);
    const bool still = stillT_ > 6.0f;
    float w = 1.0f;
    if (c.kind == AK_ACT) {
      const Act a = (Act)c.act;
      const bool restAct = (a == Act::Lie || a == Act::Sleep);
      const bool activeAct = (a == Act::Zoomies || a == Act::Jump || a == Act::Spin ||
                              a == Act::Dance || a == Act::TailChase);
      if (night) w *= restAct ? 1.7f : (activeAct ? 0.35f : 0.9f);
      if (still) w *= restAct ? 1.9f : (activeAct ? 0.45f : 0.75f);
      if (a == Act::Chew && (night || still)) w *= 0.6f;
      if (snowy) {
        if (a == Act::ShakeOff) w *= 2.2f;
        else if (a == Act::Dig) w *= 1.7f;
        else if (a == Act::Sniff) w *= 1.25f;
        else if (a == Act::Roll || a == Act::Zoomies) w *= 1.25f;
      } else if (a == Act::Dig) {
        w *= 0.7f;
      }
    } else if (c.kind == AK_WANDER) {
      if (night) w *= 0.7f;
      if (still) w *= 0.8f;
      if (snowy) w *= 1.1f;
    } else if (c.kind == AK_HOME) {
      if (night) w *= 1.8f;
      if (still) w *= 1.4f;
    } else if (c.kind == AK_REST) {
      if (night) w *= 1.8f;
      if (still) w *= 1.6f;
      if (snowy) w *= 0.9f;
    }
    return w;
  }

  int repeatSlot(const AutoCand &c) const {
    if (c.kind == AK_ACT) return (int)c.act;
    return (int)Act::Count + (int)c.kind;
  }

  void selectAutonomous() const {
    // weight = baseWeight * moodWeight * contextWeight * repeatPenalty
    const float mi = clampf(emotion_.intensity, 0.0f, 1.0f);
    const float moodBlend = (emotion_.mood == DogMood::Calm) ? 1.0f : (0.4f + 0.6f * mi);
    float weights[kAutoCandCount];
    float total = 0.0f;
    for (int i = 0; i < kAutoCandCount; i++) {
      const AutoCand &c = kAutoCands[i];
      const float m = moodCandidateWeight(emotion_.mood, c);
      const float moodW = 1.0f + (m - 1.0f) * moodBlend;
      const float ctxW = contextWeight(c);
      const float repW = repeatPen_[repeatSlot(c)];
      float w = c.base * moodW * ctxW * repW;
      if (c.kind == AK_HOME && houseState_ != HouseState::Outside) w = 0.0f;
      if (c.kind == AK_REST && houseState_ != HouseState::Outside) w = 0.0f;
      if (w < 0.0f) w = 0.0f;
      weights[i] = w;
      total += w;
    }
    if (total <= 0.0f) {
      behavior_ = DogBehavior::Idle;
      idleT_ = 1.0f;
      return;
    }
    float r = rnd01() * total;
    int pick = kAutoCandCount - 1;
    for (int i = 0; i < kAutoCandCount; i++) {
      r -= weights[i];
      if (r <= 0.0f) {
        pick = i;
        break;
      }
    }
    const AutoCand &c = kAutoCands[pick];
    const int slot = repeatSlot(c);
    repeatPen_[slot] *= 0.15f;
    if (repeatPen_[slot] < 0.02f) repeatPen_[slot] = 0.02f;
    const uint8_t pri = (emotion_.mood != DogMood::Calm && emotion_.intensity > 0.5f)
                            ? (uint8_t)EventPriority::Emotion
                            : (uint8_t)EventPriority::Autonomous;
    if (c.kind == AK_WANDER) {
      behavior_ = DogBehavior::Wander;
      runMode_ = (emotion_.mood == DogMood::Excited) || rnd01() < 0.22f;
      homeTarget_ = false;
      if (!pickTarget()) {
        behavior_ = DogBehavior::Idle;
        idleT_ = 0.4f;
      }
      return;
    }
    if (c.kind == AK_HOME) {
      behavior_ = DogBehavior::Wander;
      runMode_ = false;
      homeTarget_ = true;
      if (!pickHomeTarget()) {
        homeTarget_ = false;
        behavior_ = DogBehavior::Idle;
        idleT_ = 0.4f;
      }
      return;
    }
    if (c.kind == AK_REST) {
      behavior_ = DogBehavior::Rest;
      restT_ = 0.0f;
      if (posture_ == DogPosture::Stand || posture_ == DogPosture::Sit) {
        startAct(Act::Lie, 0.8f, pri, true);
      }
      return;
    }
    const Act a = (Act)c.act;
    if (a == Act::Lie || a == Act::Sleep) {
      behavior_ = DogBehavior::Rest;
      restT_ = 0.0f;
      // Always lie down first; Rest turns Lie into Sleep after a while.
      if (posture_ == DogPosture::Lie && a == Act::Sleep) {
        startAct(Act::Sleep, 0.8f, pri, true);
      } else {
        startAct(Act::Lie, 0.8f, pri, true);
      }
    } else {
      behavior_ = DogBehavior::Idle;
      startAct(a, 0.8f, pri, true);
    }
  }

  // --- Behaviour FSM update ------------------------------------------------
  void updateBehavior(float dt) const {
    // Motion weights decay unless a behaviour drives movement this frame.
    const float prevMoveW = moveW_, prevRunW = runW_;

    if (houseState_ == HouseState::Entering || houseState_ == HouseState::Exiting) {
      stepHouse(dt);
      return;
    }

    if (houseState_ == HouseState::Inside && behavior_ != DogBehavior::Rest) {
      insideT_ -= dt;
      if (insideT_ <= 0.0f && act_ == Act::None) peekOut();
      return;
    }

    if (houseState_ == HouseState::Peeking &&
        behavior_ != DogBehavior::Interaction && behavior_ != DogBehavior::Reaction) {
      peekT_ -= dt;
      if (peekT_ <= 0.0f && act_ == Act::None) {
        goInside();
        return;
      }
    }

    // Zoomies: fast random dashing while the action runs.
    if (act_ == Act::Zoomies && houseState_ == HouseState::Outside) {
      if (!hasTarget_ && idleT_ <= 0.0f) {
        if (!pickTarget()) idleT_ = 0.15f;
      }
      if (hasTarget_) moveAlongTarget(dt, true);
      else idleT_ -= dt;
      return;
    }

    switch (behavior_) {
      case DogBehavior::Idle: {
        if (act_ != Act::None) break;
        idleT_ -= dt;
        if (idleT_ > 0.0f) break;
        if (houseState_ == HouseState::Peeking) {
          // While peeking out of the doghouse only short doorway actions.
          const Act a = (rnd01() < 0.55f) ? Act::Look : Act::Wag;
          startAct(a, 0.8f, (uint8_t)EventPriority::Autonomous, true);
          idleT_ = 2.0f;
          break;
        }
        if (houseState_ == HouseState::Outside) selectAutonomous();
        else idleT_ = 0.5f;
        break;
      }
      case DogBehavior::Wander: {
        if (houseState_ != HouseState::Outside) {
          behavior_ = DogBehavior::Idle;
          idleT_ = 0.4f;
          break;
        }
        if (act_ == Act::None) {
          if (!hasTarget_) {
            if (!pickTarget()) {
              behavior_ = DogBehavior::Idle;
              idleT_ = 0.4f;
              break;
            }
          }
          const bool arrived = moveAlongTarget(dt, runMode_);
          if (arrived) {
            if (homeTarget_) {
              homeTarget_ = false;
              restAfterEnter_ = true;
              startEnter();
            } else {
              behavior_ = DogBehavior::Idle;
              idleT_ = rndRange(0.6f, 2.0f);
            }
          }
        }
        break;
      }
      case DogBehavior::Rest: {
        if (posture_ == DogPosture::Stand || posture_ == DogPosture::Sit) {
          if (act_ == Act::None) {
            const uint8_t pri =
                (emotion_.mood == DogMood::Sleepy)
                    ? (uint8_t)EventPriority::Emotion
                    : (uint8_t)EventPriority::Autonomous;
            startAct(Act::Lie, 1.0f, pri, true);
          }
          break;
        }
        if (posture_ == DogPosture::Lie) {
          restT_ += dt;
          float need = 3.4f;
          if (emotion_.mood == DogMood::Sleepy) need = 2.2f;
          if (hour_ >= 21.0f || hour_ < 6.0f) need *= 0.6f;
          if (restT_ >= need) {
            startAct(Act::Sleep, 1.0f, (uint8_t)EventPriority::Emotion, true);
            sleepT_ = 0.0f;
            zzzT_ = 0.0f;
            sleepDur_ = (hour_ >= 21.0f || hour_ < 6.0f) ? rndRange(24.0f, 44.0f)
                                                         : rndRange(12.0f, 22.0f);
            if (houseState_ == HouseState::Inside) sleepDur_ *= 1.25f;
            emotion_.set(DogMood::Sleepy, 0.90f, 0.015f);
            setBubble(5, "", 1.8f);
          }
          break;
        }
        if (posture_ == DogPosture::Sleep) {
          sleepT_ += dt;
          zzzT_ += dt;
          if (zzzT_ >= 3.5f) {
            zzzT_ = 0.0f;
            setBubble(5, "", 1.6f);
          }
          if (sleepT_ >= sleepDur_) {
            wakeForPending_ = false;
            hasPendingWake_ = false;
            startAct(Act::Wake, 1.0f, (uint8_t)EventPriority::StrongImu, true);
          }
          break;
        }
        break;
      }
      case DogBehavior::Interaction: {
        if (approachThenAct_ && hasTarget_) {
          const bool arrived = moveAlongTarget(dt, false);
          if (arrived) {
            approachThenAct_ = false;
            startAct(approachAct_, 0.9f, (uint8_t)EventPriority::Owner, true);
          }
          break;
        }
        if (act_ == Act::None && retreatT_ <= 0.0f) {
          behavior_ = DogBehavior::Idle;
          idleT_ = rndRange(0.7f, 1.6f);
        }
        break;
      }
      case DogBehavior::Reaction: {
        if (act_ == Act::None && retreatT_ <= 0.0f) {
          behavior_ = DogBehavior::Idle;
          idleT_ = rndRange(0.7f, 1.6f);
        }
        break;
      }
      default: break;
    }

    // If no behaviour moved the dog this frame, let the gait fade out.
    if (moveW_ == prevMoveW && runW_ == prevRunW) {
      moveW_ = approach(moveW_, 0.0f, 7.0f, dt);
      runW_ = approach(runW_, 0.0f, 7.0f, dt);
    }
  }

  // --- Procedural pose library --------------------------------------------
  // Apply one action's pose with weight `w` (0..1) and intensity scaling.
  void applyActionPose(Act a, float t, float dur, float w, float intensity) const {
    if (a == Act::None || w <= 0.001f) return;
    const ActionSpec &sp = specOf(a);
    float env;
    if (sp.mode == ActMode::Loop) {
      if (sp.hold) {
        // Lie <-> Sleep <-> Chew: crossfade directly with the fading previous
        // rest pose instead of dipping back to the standing pose.
        const bool fromRest =
            (a == act_) && (prevAct_ == Act::Lie || prevAct_ == Act::Sleep ||
                            prevAct_ == Act::Chew);
        env = fromRest ? clampf(1.0f - prevWeight_, 0.0f, 1.0f) : smooth(t / 0.35f);
      } else {
        env = actionEnv(t, dur, 0.30f, 0.40f);
      }
    } else if (a == Act::Wake) {
      env = actionEnv(t, dur, 0.10f, 0.25f);
    } else {
      env = actionEnv(t, dur, 0.22f, 0.25f);
    }
    const float e = env * w;
    if (e <= 0.001f) return;
    const float amp = 0.6f + 0.4f * clampf(intensity, 0.0f, 1.0f);

    auto R = [&](uint16_t node, float angle, const g3::vec3f &axis) {
      if (angle != 0.0f) rotM(node, angle * amp, axis);
    };
    auto tailWag = [&](float a0, float speed) {
      R(dog_model::NODE_TAIL_BASE, a0 * 0.45f * std::sin(t * speed), AX_Y);
      R(dog_model::NODE_TAIL_MID, a0 * 0.65f * std::sin(t * speed - 0.5f), AX_Y);
      R(dog_model::NODE_TAIL_END, a0 * 0.75f * std::sin(t * speed - 1.0f), AX_Y);
      R(dog_model::NODE_TAIL_TIP, a0 * 0.75f * std::sin(t * speed - 1.5f), AX_Y);
    };

    // Shared seated pose (hindquarters on the floor, chest up, front legs
    // vertical). Ground snapping places the haunches/front paws on the floor.
    auto sitPose = [&](float k) {
      R(dog_model::NODE_SPINE_1, -0.65f * k, AX_X);
      R(dog_model::NODE_SPINE_2, -0.55f * k, AX_X);
      R(dog_model::NODE_SPINE_3, 0.35f * k, AX_X);
      R(dog_model::NODE_SPINE_4, 0.35f * k, AX_X);
      R(dog_model::NODE_HEAD, 0.45f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_UPPER_L, -1.65f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_LOWER_L, 2.45f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_FOOT_L, -0.75f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_UPPER_R, -1.65f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_LOWER_R, 2.45f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_FOOT_R, -0.75f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_UPPER_L, 1.20f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_UPPER_R, 1.20f * k, AX_X);
      R(dog_model::NODE_TAIL_BASE, -0.55f * k, AX_X);
    };

    // Shared lying pose: belly on the floor, front legs forward, back legs
    // tucked beside the belly. `sleep` lowers the head onto the paws.
    auto liePose = [&](float k, bool sleep) {
      R(dog_model::NODE_SPINE_1, -0.06f * k, AX_X);
      R(dog_model::NODE_SPINE_2, -0.10f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.88f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.08f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_FOOT_L, 0.20f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.88f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.08f * k, AX_X);
      R(dog_model::NODE_FRONT_LEG_FOOT_R, 0.20f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_UPPER_L, -1.35f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_LOWER_L, 2.35f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_FOOT_L, -0.55f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_UPPER_R, -1.35f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_LOWER_R, 2.35f * k, AX_X);
      R(dog_model::NODE_BACK_LEG_FOOT_R, -0.55f * k, AX_X);
      R(dog_model::NODE_TAIL_BASE, -0.25f * k, AX_X);
      if (sleep) {
        R(dog_model::NODE_SPINE_3, 1.00f * k, AX_X);
        R(dog_model::NODE_SPINE_4, 1.00f * k, AX_X);
        R(dog_model::NODE_HEAD, 0.90f * k, AX_X);
        R(dog_model::NODE_CHIN, 0.18f * k, AX_X);
        R(dog_model::NODE_EAR_L, 0.35f * k, AX_Z);
        R(dog_model::NODE_EAR_R, -0.35f * k, AX_Z);
        // Slow breathing.
        R(dog_model::NODE_SPINE_2, 0.022f * k * std::sin(t * 1.7f), AX_X);
        R(dog_model::NODE_HEAD, 0.015f * k * std::sin(t * 1.7f), AX_X);
      } else {
        R(dog_model::NODE_HEAD, -0.30f * k, AX_X);
      }
    };

    switch (a) {
      case Act::Sit:
        sitPose(e);
        tailWag(0.25f * e, 5.0f);
        break;
      case Act::Spin: {
        const float p = clampf(t / dur, 0.0f, 1.0f);
        spinAngle_ += 6.28318530f * smooth(p) * w;
        hopY_ += std::sin(PI_F * p) * 0.05f * w;
        tailWag(0.4f * e, 16.0f);
        break;
      }
      case Act::Wag:
        tailWag(0.55f * e, 17.0f);
        R(dog_model::NODE_HIPS, 0.06f * e * std::sin(t * 8.5f), AX_Z);
        R(dog_model::NODE_EAR_L, 0.18f * e * std::sin(t * 8.5f), AX_Z);
        R(dog_model::NODE_EAR_R, -0.18f * e * std::sin(t * 8.5f), AX_Z);
        break;
      case Act::Bark: {
        const float pulse = 0.5f + 0.5f * std::sin(t * 15.0f);
        hopY_ += 0.022f * w * pulse;
        R(dog_model::NODE_SPINE_2, 0.10f * e * pulse, AX_X);
        R(dog_model::NODE_HEAD, -0.26f * e * pulse, AX_X);
        R(dog_model::NODE_CHIN, 0.22f * e * pulse, AX_X);
        R(dog_model::NODE_EAR_L, 0.18f * e * pulse, AX_X);
        R(dog_model::NODE_EAR_R, 0.18f * e * pulse, AX_X);
        break;
      }
      case Act::Bow: {
        // Play bow: chest down, front legs stretched forward, rear up.
        R(dog_model::NODE_SPINE_1, 0.38f * e, AX_X);
        R(dog_model::NODE_SPINE_2, 0.22f * e, AX_X);
        R(dog_model::NODE_SPINE_3, -0.20f * e, AX_X);
        R(dog_model::NODE_SPINE_4, -0.20f * e, AX_X);
        R(dog_model::NODE_HEAD, -0.45f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.80f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.08f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.80f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.08f * e, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_L, 0.15f * e, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_R, 0.15f * e, AX_X);
        R(dog_model::NODE_TAIL_BASE, 0.45f * e, AX_X);
        tailWag(0.5f * e, 12.0f);
        break;
      }
      case Act::Shake:
      case Act::ShakeOff: {
        const float s = e * std::sin(t * 18.0f);
        R(dog_model::NODE_SPINE_1, 0.22f * s, AX_Z);
        R(dog_model::NODE_SPINE_2, 0.18f * s, AX_Z);
        R(dog_model::NODE_SPINE_3, 0.16f * s, AX_Z);
        R(dog_model::NODE_HEAD, -0.18f * s, AX_Z);
        R(dog_model::NODE_EAR_L, 0.42f * s, AX_Z);
        R(dog_model::NODE_EAR_R, 0.42f * s, AX_Z);
        if (a == Act::ShakeOff) {
          R(dog_model::NODE_SPINE_1, 0.05f * e * std::sin(t * 31.0f), AX_X);
        }
        tailWag(0.6f * e, 18.0f);
        break;
      }
      case Act::Dance: {
        const float beat = t * 7.5f;
        hopY_ += std::fabs(std::sin(beat)) * 0.06f * w;
        extraYaw_ += std::sin(beat * 0.5f) * 0.45f * w;
        R(dog_model::NODE_SPINE_1, 0.14f * e * std::sin(beat), AX_Z);
        R(dog_model::NODE_HEAD, -0.18f * e * std::sin(beat), AX_Z);
        R(dog_model::NODE_EAR_L, 0.28f * e * std::sin(beat), AX_Z);
        R(dog_model::NODE_EAR_R, -0.28f * e * std::sin(beat), AX_Z);
        tailWag(0.55f * e, 15.0f);
        break;
      }
      case Act::Stretch: {
        R(dog_model::NODE_SPINE_1, 0.32f * e, AX_X);
        R(dog_model::NODE_SPINE_2, 0.18f * e, AX_X);
        R(dog_model::NODE_SPINE_3, -0.12f * e, AX_X);
        R(dog_model::NODE_HEAD, -0.34f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.74f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.08f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.74f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.08f * e, AX_X);
        R(dog_model::NODE_TAIL_BASE, 0.45f * e, AX_X);
        R(dog_model::NODE_TAIL_MID, 0.25f * e, AX_X);
        break;
      }
      case Act::Lie:
        liePose(e, false);
        tailWag(0.20f * e, 4.5f);
        break;
      case Act::Sleep:
        liePose(e, true);
        break;
      case Act::Wake: {
        // Push up from the lying pose: front legs straighten first, then the
        // hind legs unfold and the dog stands.
        const float p = clampf(t / dur, 0.0f, 1.0f);
        const float frontW = 1.0f - smooth(clampf(p / 0.55f, 0.0f, 1.0f));
        const float rearW = 1.0f - smooth(clampf((p - 0.35f) / 0.65f, 0.0f, 1.0f));
        const float lieW = 1.0f - smooth(p);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.88f * e * frontW, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.08f * e * frontW, AX_X);
        R(dog_model::NODE_FRONT_LEG_FOOT_L, 0.20f * e * frontW, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.88f * e * frontW, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.08f * e * frontW, AX_X);
        R(dog_model::NODE_FRONT_LEG_FOOT_R, 0.20f * e * frontW, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_L, -1.35f * e * rearW, AX_X);
        R(dog_model::NODE_BACK_LEG_LOWER_L, 2.35f * e * rearW, AX_X);
        R(dog_model::NODE_BACK_LEG_FOOT_L, -0.55f * e * rearW, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_R, -1.35f * e * rearW, AX_X);
        R(dog_model::NODE_BACK_LEG_LOWER_R, 2.35f * e * rearW, AX_X);
        R(dog_model::NODE_BACK_LEG_FOOT_R, -0.55f * e * rearW, AX_X);
        R(dog_model::NODE_SPINE_1, -0.06f * e * lieW - 0.12f * e * std::sin(PI_F * p), AX_X);
        R(dog_model::NODE_SPINE_2, -0.10f * e * lieW + 0.08f * e * std::sin(PI_F * p), AX_X);
        R(dog_model::NODE_HEAD, -0.30f * e * lieW, AX_X);
        R(dog_model::NODE_HEAD, 0.12f * e * std::sin(PI_F * p * 2.0f) * std::sin(PI_F * p),
          AX_Y);
        R(dog_model::NODE_TAIL_BASE, -0.25f * e * lieW, AX_X);
        tailWag(0.4f * e, 10.0f);
        break;
      }
      case Act::Sniff: {
        R(dog_model::NODE_SPINE_1, 0.20f * e, AX_X);
        R(dog_model::NODE_SPINE_2, 0.16f * e, AX_X);
        R(dog_model::NODE_SPINE_3, 0.22f * e, AX_X);
        R(dog_model::NODE_SPINE_4, 0.18f * e, AX_X);
        R(dog_model::NODE_HEAD, 0.32f * e, AX_X);
        R(dog_model::NODE_HEAD, 0.35f * e * std::sin(t * 5.0f), AX_Y);
        R(dog_model::NODE_EAR_L, 0.18f * e, AX_X);
        R(dog_model::NODE_EAR_R, 0.18f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.42f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.42f * e, AX_X);
        R(dog_model::NODE_TAIL_BASE, 0.35f * e, AX_X);
        tailWag(0.35f * e, 8.0f);
        break;
      }
      case Act::Dig: {
        R(dog_model::NODE_SPINE_1, 0.22f * e, AX_X);
        R(dog_model::NODE_SPINE_2, 0.14f * e, AX_X);
        R(dog_model::NODE_HEAD, 0.30f * e, AX_X);
        const float sw = std::sin(t * 17.0f) * e;
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.45f * e - 0.35f * sw, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.45f * e + 0.35f * sw, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.25f * e + 0.25f * sw, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.25f * e - 0.25f * sw, AX_X);
        R(dog_model::NODE_TAIL_BASE, 0.35f * e, AX_X);
        tailWag(0.5f * e, 14.0f);
        break;
      }
      case Act::Look: {
        const float dx = camX_ - posX_, dz = camZ_ - posZ_;
        float want = wrapPi(std::atan2(dx, dz) - yaw_);
        want = clampf(want, -0.9f, 0.9f);
        R(dog_model::NODE_HEAD, want * e, AX_Y);
        R(dog_model::NODE_HEAD, -0.12f * e, AX_X);
        R(dog_model::NODE_EAR_L, -0.22f * e, AX_X);
        R(dog_model::NODE_EAR_R, -0.22f * e, AX_X);
        tailWag(0.4f * e, 13.0f);
        break;
      }
      case Act::Tilt:
        R(dog_model::NODE_HEAD, 0.38f * e * std::sin(t * 2.4f), AX_Z);
        R(dog_model::NODE_EAR_L, -0.25f * e, AX_X);
        tailWag(0.25f * e, 6.0f);
        break;
      case Act::Beg: {
        sitPose(e);
        const float wave = 0.12f * std::sin(t * 9.0f);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, (-1.00f + wave) * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, (-1.00f - wave) * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_L, 0.25f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.25f * e, AX_X);
        R(dog_model::NODE_HEAD, -0.15f * e, AX_X);
        tailWag(0.5f * e, 14.0f);
        break;
      }
      case Act::Paw: {
        sitPose(e);
        R(dog_model::NODE_FRONT_LEG_UPPER_R,
          (-1.00f + 0.12f * std::sin(t * 10.0f)) * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_LOWER_R, 0.22f * e, AX_X);
        R(dog_model::NODE_HEAD, -0.05f * e, AX_X);
        tailWag(0.45f * e, 13.0f);
        break;
      }
      case Act::Roll: {
        const float p = clampf(t / dur, 0.0f, 1.0f);
        // Roll onto the back and up again; ground snapping keeps the side on
        // the floor while rolling instead of pivoting around the feet.
        rotM(dog_model::NODE_ROOT, std::sin(p * PI_F) * 2.0f * w, AX_Z);
        R(dog_model::NODE_FRONT_LEG_UPPER_L, -0.5f * e, AX_X);
        R(dog_model::NODE_FRONT_LEG_UPPER_R, -0.5f * e, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_L, 0.4f * e, AX_X);
        R(dog_model::NODE_BACK_LEG_UPPER_R, 0.4f * e, AX_X);
        tailWag(0.6f * e, 16.0f);
        break;
      }
      case Act::Chew: {
        liePose(e, false);
        R(dog_model::NODE_HEAD, (0.55f + 0.08f * std::sin(t * 14.0f)) * e, AX_X);
        R(dog_model::NODE_CHIN, 0.12f * e * std::sin(t * 14.0f + 1.0f), AX_X);
        tailWag(0.2f * e, 5.0f);
        break;
      }
      case Act::TailChase: {
        const float p = clampf(t / dur, 0.0f, 1.0f);
        spinAngle_ += 6.28318530f * smooth(p) * w;
        hopY_ += 0.02f * std::sin(p * PI_F) * w;
        R(dog_model::NODE_HEAD, 0.6f * e, AX_Y);
        R(dog_model::NODE_SPINE_1, 0.15f * e, AX_Z);
        tailWag(0.6f * e, 18.0f);
        break;
      }
      case Act::Zoomies: {
        tailWag(0.6f * e, 18.0f);
        R(dog_model::NODE_HEAD, -0.10f * e, AX_X);
        R(dog_model::NODE_EAR_L, 0.25f * e, AX_X);
        R(dog_model::NODE_EAR_R, 0.25f * e, AX_X);
        break;
      }
      default:
        break;
    }
  }

  static float actionEnv(float t, float dur, float blendIn, float blendOut) {
    if (dur <= 0.0f) return 0.0f;
    const float in = smooth(t / blendIn);
    const float out = smooth((dur - t) / blendOut);
    const float e = in < out ? in : out;
    return e < 0.0f ? 0.0f : (e > 1.0f ? 1.0f : e);
  }

  // Emotion influences the pose through this modifier layer (the emotion
  // system itself never touches the skeleton).
  void applyEmotionModifier() const {
    const float mi = clampf(emotion_.intensity, 0.0f, 1.0f);
    if (mi <= 0.02f) return;
    const float t = moodTime_;
    auto tailWag = [&](float amp, float speed) {
      rotM(dog_model::NODE_TAIL_BASE, amp * 0.45f * std::sin(t * speed), AX_Y);
      rotM(dog_model::NODE_TAIL_MID, amp * 0.65f * std::sin(t * speed - 0.5f), AX_Y);
      rotM(dog_model::NODE_TAIL_END, amp * 0.75f * std::sin(t * speed - 1.0f), AX_Y);
      rotM(dog_model::NODE_TAIL_TIP, amp * 0.75f * std::sin(t * speed - 1.5f), AX_Y);
    };
    switch (emotion_.mood) {
      case DogMood::Happy:
        tailWag(0.22f * mi, 11.0f);
        rotM(dog_model::NODE_HEAD, 0.04f * mi, AX_Z);
        rotM(dog_model::NODE_EAR_L, -0.08f * mi, AX_X);
        break;
      case DogMood::Excited:
        tailWag(0.35f * mi, 15.0f);
        rotM(dog_model::NODE_HEAD, -0.06f * mi, AX_X);
        rotM(dog_model::NODE_EAR_L, -0.12f * mi, AX_X);
        rotM(dog_model::NODE_EAR_R, -0.12f * mi, AX_X);
        break;
      case DogMood::Curious:
        rotM(dog_model::NODE_HEAD, (0.10f + 0.05f * std::sin(t * 2.2f)) * mi, AX_Z);
        rotM(dog_model::NODE_EAR_L, -0.10f * mi, AX_X);
        break;
      case DogMood::Sleepy:
        rotM(dog_model::NODE_HEAD, 0.10f * mi, AX_X);
        rotM(dog_model::NODE_EAR_L, 0.12f * mi, AX_Z);
        rotM(dog_model::NODE_EAR_R, -0.12f * mi, AX_Z);
        break;
      case DogMood::Startled:
        rotM(dog_model::NODE_EAR_L, 0.18f * mi, AX_X);
        rotM(dog_model::NODE_EAR_R, 0.18f * mi, AX_X);
        rotM(dog_model::NODE_HEAD, 0.06f * mi, AX_X);
        rotM(dog_model::NODE_TAIL_BASE, -0.25f * mi, AX_X);
        break;
      case DogMood::Dizzy:
        rotM(dog_model::NODE_HEAD, 0.14f * mi * std::sin(t * 3.0f), AX_Z);
        rotM(dog_model::NODE_SPINE_1, 0.08f * mi * std::sin(t * 2.2f), AX_Z);
        break;
      case DogMood::Proud:
        rotM(dog_model::NODE_HEAD, -0.10f * mi, AX_X);
        rotM(dog_model::NODE_TAIL_BASE, 0.20f * mi, AX_X);
        break;
      default:
        break;
    }
  }

  // Advance the controller, pose the skeleton, snap to the floor.
  void poseAnimating(float dt) const {
    if (dt > 0.0f) {
      time_ += dt;
      moodTime_ += dt;
      stillT_ += dt;
      emotion_.update(dt);
      for (int i = 0; i < (int)DogEventType::Count; i++) {
        if (cooldown_[i] > 0.0f) cooldown_[i] -= dt;
      }
      for (int i = 0; i < kRepeatSlots; i++) {
        repeatPen_[i] = approach(repeatPen_[i], 1.0f, 0.10f, dt);
      }
      if (retreatT_ > 0.0f) {
        retreatT_ -= dt;
        stepRetreat(dt);
      }
      if (spinStreakT_ > 0.0f) {
        spinStreakT_ -= dt;
        if (spinStreakT_ <= 0.0f) spinStreak_ = 0;
      }
      if (bubbleGlobalCd_ > 0.0f) bubbleGlobalCd_ -= dt;
      for (int i = 1; i <= 8; i++) {
        if (bubbleIconCd_[i] > 0.0f) bubbleIconCd_[i] -= dt;
      }
      processEvents();
      updateAction(dt);
      updateBehavior(dt);
    }

    // Reset per-frame root displacement contributions.
    spinAngle_ = 0.0f;
    hopY_ = 0.0f;
    extraYaw_ = 0.0f;

    // 1) Baked gait clips (Trot / Run / Jump).
    float jumpW = 0.0f;
    float jumpT = 0.0f;
    if (act_ == Act::Jump) {
      jumpT = actT_;
      jumpW = actionEnv(actT_, JUMP_DUR, 0.25f, 0.25f);
    } else if (prevAct_ == Act::Jump && prevWeight_ > 0.0f) {
      jumpT = prevT_;
      jumpW = actionEnv(prevT_, JUMP_DUR, 0.25f, 0.25f) * prevWeight_;
    }
    const float gaitW = 1.0f - jumpW;
    const float walkW = moveW_ * (1.0f - runW_) * gaitW;
    const float runW = moveW_ * runW_ * gaitW;
    const float restW = (1.0f - moveW_) * gaitW;

    float sum = 0.0f;
    if (restW > 0.0f) {
      rig_.poseBind();
      sum = restW;
    }
    auto add = [&](const rig::Animation &anim, float seconds, float weight, bool loop) {
      if (weight > 0.0f) {
        sum += weight;
        if (sum == weight) {
          rig_.pose(anim, seconds, loop);
        } else {
          rig_.blend(anim, seconds, weight / sum, loop);
        }
      }
    };
    add(dog_model::anim_Trot, wrap01(trotT_ / TROT_DUR) * TROT_DUR, walkW, true);
    add(dog_model::anim_Run, wrap01(runT_ / RUN_DUR) * RUN_DUR, runW, true);
    add(dog_model::anim_Jump, jumpT, jumpW, false);
    if (sum <= 0.0f) rig_.poseBind();
    // The jump clip lifts the hips ~0.78 model units (almost the dog's whole
    // height); scale that vertical excursion down so the flip stays close to
    // the floor instead of floating up to the top of the globe.
    if (jumpW > 0.001f) {
      g3::NodeTRS *hips = rig_.local(dog_model::NODE_HIPS);
      if (hips) {
        const float baseZ = 0.545479f;  // bind-pose hips height (root-local Z)
        hips->translation.z = baseZ + (hips->translation.z - baseZ) * 0.55f;
      }
    }

    // 2) Procedural action poses (current action + fading previous action).
    if (act_ != Act::None) {
      applyActionPose(act_, actT_, actDur_, 1.0f, actIntensity_);
    }
    if (prevAct_ != Act::None && prevWeight_ > 0.0f) {
      applyActionPose(prevAct_, prevT_, prevDur_, prevWeight_, prevIntensity_);
    }

    // 3) Emotion pose modifiers.
    applyEmotionModifier();
    rig_.update();

    // 4) Ground alignment: snap the lowest skinned vertex onto the floor for
    //    grounded poses; baked clips use their calibrated vertical baseline so
    //    the jump / gallop suspension stays intact. The mesh scan is skipped
    //    when no grounded pose contributes (pure run / jump).
    float liftModel = walkW * TROT_BASE + runW * RUN_BASE + jumpW * JUMP_BASE;
    if (restW > 0.01f) {
      const float minY = computeMinY();
      liftModel += restW * (-minY);
    }
    groundLift_ = liftModel * DOG_SCALE;
    animating_ = true;
  }

  // --- State ---------------------------------------------------------------
  static constexpr int kMaxNodes = 64;
  mutable rig::Instance rig_{};
  mutable void *rigMem_ = nullptr;
  mutable bool rigOk_ = false;
  mutable bool animating_ = false;
  mutable int bindCount_ = 0;
  mutable g3::mat4f *bindWorld_ = nullptr;

  g3::Shader dogShader_ = {};
  g3::Material dogMat_ = {};
  Texture dogTex_ = {};
  void *dogTexMem_ = nullptr;

  // Wander / placement state (touched from the render task only; mutable for
  // build()).
  mutable uint32_t rng_ = 0x5eedd06u;
  mutable float posX_ = 0.0f, posZ_ = 0.0f;
  mutable float yaw_ = 0.0f;
  mutable float targetX_ = 0.0f, targetZ_ = 0.0f;
  mutable bool hasTarget_ = false;
  mutable bool homeTarget_ = false;
  mutable bool runMode_ = false;
  mutable float idleT_ = 1.0f;
  mutable float moveW_ = 0.0f, runW_ = 0.0f;
  mutable float trotT_ = 0.0f, runT_ = 0.0f;
  mutable bool visible_ = true;
  mutable float insideT_ = 0.0f, peekT_ = 0.0f;
  mutable uint8_t exitThen_ = 0;  // 0 none, 1 call, 2 play after exiting
  mutable bool restAfterEnter_ = false;

  // Camera eye (updated per frame) for look-at-camera poses.
  mutable float camX_ = 0.0f, camY_ = 1.8f, camZ_ = 3.6f;

  // Controller state.
  mutable float time_ = 0.0f;
  mutable float moodTime_ = 0.0f;
  mutable float hour_ = 12.0f;
  mutable float snowCover_ = 0.0f;
  mutable float snowfall_ = 0.0f;
  mutable DogBehavior behavior_ = DogBehavior::Idle;
  mutable DogPosture posture_ = DogPosture::Stand;
  mutable DogLocation location_ = DogLocation::Outside;
  mutable HouseState houseState_ = HouseState::Outside;
  mutable bool enterIn_ = false;
  mutable DogEmotion emotion_{};
  mutable float restT_ = 0.0f;
  mutable float sleepT_ = 0.0f;
  mutable float sleepDur_ = 20.0f;
  mutable float zzzT_ = 0.0f;
  mutable float stillT_ = 0.0f;
  mutable float spinStreakT_ = 0.0f;
  mutable int spinStreak_ = 0;
  mutable float retreatT_ = 0.0f;
  mutable float retreatSpeed_ = 0.0f;
  mutable bool approachThenAct_ = false;
  mutable Act approachAct_ = Act::None;
  mutable float repeatPen_[kRepeatSlots] = {};

  // Event queue + per-type cooldowns.
  static constexpr int kEventQueueMax = 6;
  static constexpr float kEventTTL = 0.35f;
  mutable DogEvent queue_[kEventQueueMax] = {};
  mutable int queueCount_ = 0;
  mutable float cooldown_[(int)DogEventType::Count] = {};
  mutable DogEvent pendingWakeEvent_ = {};
  mutable bool hasPendingWake_ = false;
  mutable bool wakeForPending_ = false;

  // Action scheduler / pose state.
  mutable Act act_ = Act::None;
  mutable float actT_ = 0.0f, actDur_ = 0.0f, actIntensity_ = 1.0f;
  mutable uint8_t actPriority_ = (uint8_t)EventPriority::Idle;
  mutable bool actHold_ = false;
  mutable Act prevAct_ = Act::None;
  mutable float prevT_ = 0.0f, prevDur_ = 0.0f, prevIntensity_ = 1.0f,
                prevWeight_ = 0.0f;
  mutable Act queuedAct_ = Act::None;
  mutable uint8_t queuedPriority_ = 0;
  mutable float queuedIntensity_ = 1.0f;
  mutable float spinAngle_ = 0.0f, hopY_ = 0.0f, extraYaw_ = 0.0f;
  mutable float groundLift_ = 0.0f;
  mutable float digEmitT_ = 0.0f;

  // Emotion bubble.
  mutable uint8_t bubbleIcon_ = 0;
  mutable char bubbleText_[24] = {};
  mutable float bubbleAge_ = 0.0f, bubbleLife_ = 0.0f;
  mutable bool bubbleValid_ = false;
  mutable uint32_t bubbleSerial_ = 0;
  mutable float bubbleGlobalCd_ = 0.0f;   // global gap between any bubbles
  mutable float bubbleIconCd_[9] = {};    // per-icon bubble cooldowns

  // 3D particles (hearts, snow bits, sparkles).
  mutable Part parts_[16] = {};
  mutable int partCount_ = 0;
};

}  // namespace

const Model *createDogModel() {
  static const DogModelImpl model;
  return &model;
}

const ModelDescriptor &dogModelDescriptor() {
  static const ModelDescriptor desc = {"dog", "Dog", &createDogModel};
  return desc;
}

}  // namespace app
