#include "particles.hpp"

#include <cmath>

namespace app {

namespace {
constexpr float PI = 3.14159265358979f;
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float ease(float t) { return t * t * (3.0f - 2.0f * t); }
}  // namespace

uint32_t SnowField::nextU32() {
  uint32_t x = rng_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_ = x;
  return x;
}

float SnowField::rnd() { return (float)(nextU32() >> 8) * (1.0f / 16777216.0f); }

void SnowField::init(uint32_t seed) {
  rng_ = seed ? seed : 1u;
  for (Flake &f : flakes_) f = Flake{};
  alive_ = 0;
  target_ = 0;
  energy_ = 0;
  boost_ = 0;
  swirlDir_ = 1;
  time_ = 0;
  windX_ = windY_ = 0;
  first_ = true;
}

void SnowField::place(Flake &f) {
  const float ang = rnd() * 2.0f * PI;
  const float rr = AREA_RADIUS * 0.96f * std::sqrt(rnd());
  f.x = CX + std::cos(ang) * rr;
  f.y = CY + std::sin(ang) * rr;
  f.z = rnd();
  f.size = rndRange(0.78f, 1.32f);
  f.phase = rnd() * 2.0f * PI;
  f.freq = rndRange(0.55f, 2.1f);
  f.age = 0;
  f.life = rndRange(5.5f, 13.0f);
  f.alpha = rndRange(0.45f, 1.0f);
  f.vx = rndRange(-6.0f, 6.0f);
  f.vy = rndRange(4.0f, 14.0f);
  f.state = 1;
}

void SnowField::shake(float strength) {
  const float s = clampf(strength, 0.0f, 1.5f);
  if (s <= 0.0f) return;
  energy_ = clampf(energy_ + 0.55f + 0.45f * s, 0.0f, 1.5f);
  boost_ = 2.8f;
  swirlDir_ = -swirlDir_;
  for (Flake &f : flakes_) {
    if (f.state != 1) continue;
    const float dx = f.x - CX, dy = f.y - CY;
    const float d = std::sqrt(dx * dx + dy * dy) + 0.001f;
    const float ux = dx / d, uy = dy / d;
    const float imp = s * (52.0f + 96.0f * f.z) * rndRange(0.75f, 1.25f);
    f.vx += (ux * 0.85f - uy * (float)swirlDir_ * 0.9f) * imp;
    f.vy += (uy * 0.85f + ux * (float)swirlDir_ * 0.9f) * imp;
    f.phase += rndRange(0.0f, 0.8f);
    if (f.life - f.age < 2.5f) f.life = f.age + rndRange(2.5f, 5.5f);
  }
}

void SnowField::update(float dt, const WeatherFx &fx, const Perturb &p) {
  const float step = clampf(dt, 0.0f, 0.05f);
  time_ += step;
  energy_ = std::max(0.0f, energy_ - energy_ * step / 1.15f - step * 0.04f);
  if (boost_ > 0.0f) boost_ = std::max(0.0f, boost_ - dt);
  const float kw = (first_ || dt <= 0.0f) ? 1.0f : 1.0f - std::exp(-dt * 0.8f);
  windX_ += (fx.windX - windX_) * kw;
  windY_ += (fx.windY - windY_) * kw;

  const int weatherTarget = (int)(clampf(fx.snowfall, 0.0f, 1.0f) * (float)MAX_FLAKES + 0.5f);
  target_ = std::max(weatherTarget, boost_ > 0.0f ? 96 : 0);
  target_ = std::min(target_, MAX_FLAKES);

  // Grow or shrink the live set toward the target.
  int live = 0;
  for (const Flake &f : flakes_) live += (f.state == 1) ? 1 : 0;
  int budget = first_ ? MAX_FLAKES : (int)(dt * 70.0f + 4.0f);
  for (int i = 0; i < MAX_FLAKES && live < target_ && budget > 0; i++) {
    if (flakes_[i].state != 0) continue;
    place(flakes_[i]);
    live++;
    budget--;
  }
  for (int i = MAX_FLAKES - 1; i >= 0 && live > target_; i--) {
    Flake &f = flakes_[i];
    if (f.state != 1) continue;
    f.state = 2;
    f.life = std::min(f.life, f.age + 0.45f);
    live--;
  }

  const float gustAmp = (5.0f + 24.0f * fx.gust) * (1.0f + 1.6f * energy_);
  const float kvel = (step > 0.0f) ? 1.0f - std::exp(-step * 1.7f) : 0.0f;
  const float gx = p.gx, gy = p.gy, grav = p.gravity;

  for (Flake &f : flakes_) {
    if (f.state == 0) continue;
    if (f.state == 2 && f.age >= f.life) {
      f.state = 0;
      f.life = 0;
      continue;
    }
    if (step > 0.0f) {
      const float z = f.z;
      const float drift = 0.55f + 0.62f * z;
      const float fall = (8.0f + 26.0f * z) * grav;
      float tx = windX_ * drift + gx * fall;
      float ty = windY_ * drift + gy * fall;
      const float amp = gustAmp * (0.35f + 0.65f * z);
      tx += std::sin(time_ * f.freq + f.phase) * amp;
      ty += std::cos(time_ * f.freq * 0.73f + f.phase * 1.9f) * amp * 0.8f;
      f.vx += (tx - f.vx) * kvel;
      f.vy += (ty - f.vy) * kvel;

      const float dx = f.x - CX, dy = f.y - CY;
      const float d = std::sqrt(dx * dx + dy * dy) + 0.001f;
      const float ux = dx / d, uy = dy / d;
      if (energy_ > 0.001f) {
        const float a = energy_ * (150.0f + 190.0f * z) * (0.55f + 0.55f * d / AREA_RADIUS);
        f.vx += (ux * 0.55f - uy * (float)swirlDir_ * 0.95f) * a * step;
        f.vy += (uy * 0.55f + ux * (float)swirlDir_ * 0.95f) * a * step;
      }
      if (p.spin != 0.0f) {
        const float ta = p.spin * d * 1.6f;
        f.vx += -uy * ta * step;
        f.vy += ux * ta * step;
      }
      f.x += f.vx * step;
      f.y += f.vy * step;

      const float bx = f.x - CX, by = f.y - CY;
      const float b2 = bx * bx + by * by;
      if (b2 > AREA_RADIUS * AREA_RADIUS) {
        const float bd = std::sqrt(b2);
        const float nx = bx / bd, ny = by / bd;
        f.x = CX + nx * AREA_RADIUS;
        f.y = CY + ny * AREA_RADIUS;
        const float vr = f.vx * nx + f.vy * ny;
        if (vr > 0.0f) {
          f.vx -= 1.55f * vr * nx;
          f.vy -= 1.55f * vr * ny;
        }
      }
      f.age += step;
      if (f.age >= f.life) {
        if (f.state == 1) {
          place(f);
        } else {
          f.state = 0;
        }
      }
    }
  }
  live = 0;
  for (const Flake &f : flakes_) live += (f.state == 1 || f.state == 2) ? 1 : 0;
  alive_ = live;
  first_ = false;
}

}  // namespace app
