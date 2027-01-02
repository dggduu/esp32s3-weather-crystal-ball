#ifndef APP_PARTICLES_HPP
#define APP_PARTICLES_HPP

// Snow inside the globe: a fixed pool of flakes drifting in the 360-space
// disk seen from above. They are carried by the weather's wind, pulled by
// gravity (screen-down, or wherever the IMU says "down" is), stirred by
// gusts, and thrown into a spiral when the globe is shaken. Nothing is
// allocated per frame; the pool lives in the object.

#include <cstdint>

#include "weather.hpp"

namespace app {

// What the renderer and sensors add to the weather.
struct Perturb {
  float gx = 0.0f, gy = 1.0f;  // gravity direction in the screen plane (unit)
  float gravity = 1.0f;        // gravity strength multiplier (0 while weightless)
  float spin = 0.0f;           // angular rate from the gyro, rad/s
  // shake_force: inertial disturbance acceleration computed from the IMU
  // (transient linear acceleration relative to slow gravity reference), in
  // SnowGlobe 3D world axes (x right, y up, z front), world units / s^2.
  float shakeForceX = 0.0f, shakeForceY = 0.0f, shakeForceZ = 0.0f;
  // Air resistance factor k in dv/dt = gravity + shake_force - drag * v (1/s);
  // particle types scale it for their terminal fall speed.
  float drag = 1.7f;
};

struct Flake {
  float x = 0, y = 0;     // 360-space position
  float vx = 0, vy = 0;   // 360-space velocity, px/s
  float z = 0;            // depth: 0 far (small, slow) .. 1 near
  float size = 1;         // radius factor
  float phase = 0;        // turbulence phase
  float freq = 1;         // turbulence frequency
  float age = 0, life = 0;
  float alpha = 1;        // peak opacity
  uint8_t state = 0;      // 0 free, 1 alive, 2 fading out
};

class SnowField {
 public:
  static constexpr int MAX_FLAKES = 256;
  static constexpr float CX = 180.0f, CY = 180.0f;
  // Flakes bounce inside this radius and fade out before the glass edge.
  static constexpr float AREA_RADIUS = 152.0f;

  void init(uint32_t seed = 0x5eed1234u);

  // Advance by dt seconds. fx is the weather, p the sensor / shake state.
  void update(float dt, const WeatherFx &fx, const Perturb &p);

  // A shake: energy 0..1 (how hard). Flakes are tossed outward in a spiral
  // and a burst of snow is raised even in calm weather.
  void shake(float strength);

  const Flake *flakes() const { return flakes_; }
  int activeCount() const { return alive_; }
  float energy() const { return energy_; }

 private:
  void place(Flake &f);
  uint32_t nextU32();
  float rnd();
  float rndRange(float a, float b) { return a + (b - a) * rnd(); }

  Flake flakes_[MAX_FLAKES];
  uint32_t rng_ = 1;
  int alive_ = 0;
  int target_ = 0;
  float energy_ = 0;
  float boost_ = 0;
  int swirlDir_ = 1;
  float time_ = 0;
  float windX_ = 0, windY_ = 0;
  float first_ = true;
};

}  // namespace app

#endif
