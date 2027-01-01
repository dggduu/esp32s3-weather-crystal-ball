#ifndef EARTH_EARTH_MATH_HPP
#define EARTH_EARTH_MATH_HPP

// Small, dependency-free spherical math shared by the earth model, the
// renderer, the marker overlay and the tests.
//
// Coordinate convention (same as ShapoGFX: right-handed, +Y up), chosen so
// the globe is not mirrored when viewed from +Z with north up:
//   unit sphere point(lat, lon) =
//     ( cos(lat) * sin(lon),  sin(lat),  cos(lat) * cos(lon) )
//   lon =   0 deg -> +Z (front, prime meridian)
//   lon =  90 deg -> +X (east is to the right)
//   lon = 180 deg -> -Z
//   lon = -90 deg -> -X (west is to the left)
// The NASA equirectangular textures map u = (lon + 180) / 360 (left to right)
// and v = (90 - lat) / 180 (north at the top), which matches this convention
// when the sphere mesh uses those UVs.

#include <cmath>

#include "shapoco/gfx3d/math3d.hpp"

namespace earth {

namespace g2 = shapoco::gfx2d;
namespace g3 = shapoco::gfx3d;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kDeg2Rad = kPi / 180.0f;
constexpr float kRad2Deg = 180.0f / kPi;

inline float clampf(float v, float lo, float hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

inline float smoothstepf(float e0, float e1, float x) {
  if (e0 == e1) return x < e0 ? 0.0f : 1.0f;
  const float t = clampf((x - e0) / (e1 - e0), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}

inline float wrapPi(float a) {
  a = std::fmod(a + kPi, kTwoPi);
  if (a < 0.0f) a += kTwoPi;
  return a - kPi;
}

inline float wrapDeg180(float d) {
  d = std::fmod(d + 180.0f, 360.0f);
  if (d < 0.0f) d += 360.0f;
  return d - 180.0f;
}

// Unit direction on the globe for a geographic latitude / longitude (degrees).
inline g3::vec3f latLonToUnit(float latDeg, float lonDeg) {
  const float lat = latDeg * kDeg2Rad;
  const float lon = lonDeg * kDeg2Rad;
  const float cl = std::cos(lat);
  return {cl * std::sin(lon), std::sin(lat), cl * std::cos(lon)};
}

inline void unitToLatLon(const g3::vec3f &p, float &latDeg, float &lonDeg) {
  const g3::vec3f n = g3::normalize(p);
  latDeg = std::asin(clampf(n.y, -1.0f, 1.0f)) * kRad2Deg;
  lonDeg = std::atan2(n.x, n.z) * kRad2Deg;
}

// Model rotation: Ry(yaw) * Rx(pitch). Positive yaw turns the front of the
// globe to the right (eastward spin); positive pitch tips the front down.
inline g3::mat4f earthModelMatrix(float yawRad, float pitchRad) {
  return g3::mat4f::rotation(yawRad, {0, 1, 0}) * g3::mat4f::rotation(pitchRad, {1, 0, 0});
}

// Yaw / pitch that bring the given geographic point to the centre of the view
// (camera on +Z). Pitch is clamped to +-maxPitch so the poles stay reachable
// without gimbal weirdness; points above that latitude end up near the top or
// bottom of the globe instead of exactly at the centre.
inline void viewAnglesForLatLon(float latDeg, float lonDeg, float &yawRad, float &pitchRad,
                                float maxPitchRad = 1.35f) {
  const g3::vec3f p = latLonToUnit(latDeg, lonDeg);
  // Rx(pitch) must remove the y component (y*cos - z*sin = 0). atan2(y, z)
  // is one solution; when it lies beyond +-90 deg, the equivalent solution
  // shifted by pi puts the point in front after the yaw rotation instead of
  // behind the camera.
  float pitch = std::atan2(p.y, p.z);
  if (pitch > kPi * 0.5f) pitch -= kPi;
  else if (pitch < -kPi * 0.5f) pitch += kPi;
  pitch = clampf(pitch, -maxPitchRad, maxPitchRad);
  // Apply Rx(pitch) and pick the yaw that rotates the remaining XZ vector
  // onto +Z: Ry(yaw) * (x, 0, z') = (0, 0, 1) with yaw = atan2(-x, z').
  const float c = std::cos(pitch), s = std::sin(pitch);
  const float qz = s * p.y + c * p.z;
  yawRad = std::atan2(-p.x, qz);
  pitchRad = pitch;
}

struct SubsolarPoint {
  float declinationDeg = 0.0f;  // latitude where the sun is overhead
  float subsolarLonDeg = 0.0f;  // longitude where the sun is overhead
  float equationOfTimeMin = 0.0f;
};

// Simple solar model, accurate to a couple of degrees - enough for a pleasant
// day/night terminator, not an ephemeris.
//   declination: Cooper's equation
//   longitude  : 15 deg per hour from UTC noon plus the equation of time
inline SubsolarPoint computeSubsolarPoint(int dayOfYear, double utcHours) {
  const float n = static_cast<float>(dayOfYear);
  const float b = kTwoPi * (n - 81.0f) / 364.0f;
  const float eot = 9.87f * std::sin(2.0f * b) - 7.53f * std::cos(b) - 1.5f * std::sin(b);
  SubsolarPoint s;
  s.declinationDeg = 23.44f * std::sin(kTwoPi * (284.0f + n) / 365.0f);
  s.equationOfTimeMin = eot;
  s.subsolarLonDeg = wrapDeg180(-15.0f * (static_cast<float>(utcHours) + eot / 60.0f - 12.0f));
  return s;
}

// Direction from the Earth's centre towards the sun, in the same world frame
// as latLonToUnit(). sunOffsetDeg shifts the sun east/west (the UI slider).
inline g3::vec3f sunDirectionToSun(const SubsolarPoint &s, float sunOffsetDeg) {
  return latLonToUnit(s.declinationDeg, wrapDeg180(s.subsolarLonDeg + sunOffsetDeg));
}

}  // namespace earth

#endif  // EARTH_EARTH_MATH_HPP
