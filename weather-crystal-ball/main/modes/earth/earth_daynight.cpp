#include "earth_daynight.hpp"

namespace earth {

namespace {
constexpr float kDayStart = -0.22f;
constexpr float kDayEnd = 0.25f;
constexpr float kNightStart = -0.28f;
constexpr float kNightEnd = 0.16f;
constexpr g3::vec3f kDayAmbient = {0.050f, 0.065f, 0.100f};
constexpr g3::vec3f kDaySun = {1.000f, 0.965f, 0.900f};
constexpr g3::vec3f kNightTint = {1.000f, 0.975f, 0.940f};

inline float ndlAt(const g3::VertexShaderContext &ctx, const g3::VertexIn &in) {
  const g3::vec3f n = ctx.viewNormal(in.normal);
  const g3::vec3f l = ctx.parallelLightDir();
  return -(n.x * l.x + n.y * l.y + n.z * l.z);
}

void dayVertexShader(const g3::VertexShaderContext &ctx, const g3::VertexIn &in, uint16_t,
                     g3::VertexOut &out) {
  const detail::DayNightUniforms &u = *static_cast<const detail::DayNightUniforms *>(ctx.user);
  if (u.enabled < 0.5f) {
    out.color = {1.0f, 1.0f, 1.0f};
    return;
  }
  const float ndl = ndlAt(ctx, in);
  const float day = smoothstepf(kDayStart, kDayEnd, ndl);
  const g3::vec3f c = kDayAmbient + (kDaySun - kDayAmbient) * day;
  out.color = {c.x, c.y, c.z};
}

void nightVertexShader(const g3::VertexShaderContext &ctx, const g3::VertexIn &in, uint16_t,
                       g3::VertexOut &out) {
  const detail::DayNightUniforms &u = *static_cast<const detail::DayNightUniforms *>(ctx.user);
  if (u.enabled < 0.5f) {
    out.color = {0.0f, 0.0f, 0.0f};
    return;
  }
  const float ndl = ndlAt(ctx, in);
  const float night = 1.0f - smoothstepf(kNightStart, kNightEnd, ndl);
  out.color = {kNightTint.x * night, kNightTint.y * night, kNightTint.z * night};
}

void cloudVertexShader(const g3::VertexShaderContext &ctx, const g3::VertexIn &in, uint16_t,
                       g3::VertexOut &out) {
  const detail::DayNightUniforms &u = *static_cast<const detail::DayNightUniforms *>(ctx.user);
  if (u.enabled < 0.5f) {
    out.color = {0.80f, 0.82f, 0.86f};
    return;
  }
  const float ndl = ndlAt(ctx, in);
  const float day = smoothstepf(kDayStart, kDayEnd, ndl);
  const float term = 1.0f - smoothstepf(0.05f, 0.55f, day);
  // Clouds are lit by the sun only: they fade out across the terminator and
  // vanish on the night side (an ADD-blended layer cannot darken, so any
  // constant floor would glow over the city lights).
  const float k = 0.85f * day;
  const g3::vec3f tint = {1.0f, 0.985f - 0.035f * term, 0.955f - 0.095f * term};
  out.color = {k * tint.x, k * tint.y, k * tint.z};
}
}  // namespace

DayNightEffect::DayNightEffect() {
  dayShader_.vertex = &dayVertexShader;
  dayShader_.user = &uniforms_;
  nightShader_.vertex = &nightVertexShader;
  nightShader_.user = &uniforms_;
  cloudShader_.vertex = &cloudVertexShader;
  cloudShader_.user = &uniforms_;

  dayMaterial_ = {};
  dayMaterial_.diffuse = {1.0f, 1.0f, 1.0f, 1.0f};
  dayMaterial_.ambient = {1.0f, 1.0f, 1.0f, 1.0f};
  dayMaterial_.blendMode = g3::BlendMode::NONE;
  dayMaterial_.flags = g3::MaterialFlags::TEXTURE | g3::MaterialFlags::VERTEX_COLOR;
  dayMaterial_.shader = &dayShader_;

  nightMaterial_ = dayMaterial_;
  nightMaterial_.blendMode = g3::BlendMode::ADD;
  nightMaterial_.shader = &nightShader_;

  cloudMaterial_ = dayMaterial_;
  cloudMaterial_.blendMode = g3::BlendMode::ADD;
  cloudMaterial_.shader = &cloudShader_;
}

void DayNightEffect::configure(const g2::Texture *dayTexture, const g2::Texture *nightTexture,
                               const g2::Texture *cloudTexture) {
  dayMaterial_.texture = dayTexture;
  nightMaterial_.texture = nightTexture;
  cloudMaterial_.texture = cloudTexture;
  configured_ = dayTexture != nullptr && nightTexture != nullptr;
  cloudConfigured_ = cloudTexture != nullptr;
}

}  // namespace earth
