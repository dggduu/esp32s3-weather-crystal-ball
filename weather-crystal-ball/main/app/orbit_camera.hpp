#ifndef ORBIT_CAMERA_HPP
#define ORBIT_CAMERA_HPP

// Gyro-driven Orbit Camera controller with stationary angle-hold (Q16.16).
//
// Design principles:
//   1. Angle-hold, NEVER auto-reset when static:
//      Rotating the device moves the orbit camera via bias-corrected gyroscope
//      integration. When the device stops moving (stationary), the camera
//      freezes and holds its exact (yaw, pitch) angle indefinitely -- no
//      spring-back, no center deadband snap-to-zero, and no accelerometer
//      gravity pull back to (0, 0). Only an explicit resetView() / recalibrate()
//      returns the camera to the default front view.
//   2. Rate deadband instead of position deadband:
//      Hand micro-tremors and residual sensor noise are suppressed in the
//      angular *rate* domain, never by snapping small angles back to 0 deg.
//   3. Stationary drift lock:
//      When stationary is detected (low gyro norm + stable accel), integration
//      is paused completely so the view cannot creep while resting on a desk,
//      and the zero-rate gyro bias slowly adapts (tau = 2.0 s).
//   4. Immediate responsiveness:
//      No multi-second boot freeze. Initial bias calibration runs quietly
//      while stationary and never discards user rotations if the device moves.
//
// Logical body frame B (right-handed): +X = device right, +Y = device up,
// +Z = out of the screen toward the viewer. Mounting decoupling is a single
// 3x3 matrix (setMountMatrix / mMountQ in Q16.16).

#include <cstdint>

namespace app {

namespace orbit_detail {
constexpr int64_t q16Sq(double v) { return (int64_t)(v * 65536.0 * v * 65536.0); }
}  // namespace orbit_detail

struct OrbitParams {
  float sensYaw = 1.0f;           // horizontal sensitivity
  float sensPitch = 1.0f;         // vertical sensitivity
  float yawLimitDeg = 60.0f;      // horizontal orbit limit (+/- deg)
  float pitchLimitDeg = 30.0f;    // vertical orbit limit (+/- deg)
  float rateDeadbandDps = 1.5f;   // angular rate deadband (deg/s)
  float smoothTauS = 0.060f;      // output smoothing time constant (s)
};

class OrbitController {
 public:
  static constexpr int32_t kOne = 65536;  // 1.0 in Q16.16
  OrbitParams params;

  OrbitController() {
    for (int r = 0; r < 3; r++)
      for (int c = 0; c < 3; c++) mMountQ[r][c] = (r == c) ? -kOne : 0;
  }

  void setMountMatrix(const float m[3][3]) {
    for (int r = 0; r < 3; r++)
      for (int c = 0; c < 3; c++) mMountQ[r][c] = toQ(m[r][c]);
  }

  void update(float dt, const float gyroBoard[3], const float accelBoard[3],
              bool valid) {
    syncParams();
    if (!valid) return;
    const int64_t dtUs = (int64_t)(dt * 1000000.0f + 0.5f);
    if (dtUs <= 0) return;
    const int64_t stepUs = dtUs > 50000 ? 50000 : dtUs;  // 50 ms max step
    const int32_t stepQ = (int32_t)((stepUs * kOne) / 1000000);
    if (stepQ <= 0) return;

    // 1. Convert sensor inputs to Q16.16 and rotate into logical frame B.
    int32_t gb[3] = {toQ(gyroBoard[0]), toQ(gyroBoard[1]), toQ(gyroBoard[2])};
    int32_t ab[3] = {toQ(accelBoard[0]), toQ(accelBoard[1]), toQ(accelBoard[2])};
    int32_t wRaw[3], aRaw[3];
    for (int r = 0; r < 3; r++) {
      const int64_t w = (int64_t)mMountQ[r][0] * gb[0] +
                        (int64_t)mMountQ[r][1] * gb[1] +
                        (int64_t)mMountQ[r][2] * gb[2];
      const int64_t a = (int64_t)mMountQ[r][0] * ab[0] +
                        (int64_t)mMountQ[r][1] * ab[1] +
                        (int64_t)mMountQ[r][2] * ab[2];
      wRaw[r] = (int32_t)((w + 32768) >> 16);
      aRaw[r] = (int32_t)((a + 32768) >> 16);
    }

    // 2. Stationary detection (low gyro norm + stable accel delta).
    if (!accelSlowInit_) {
      for (int i = 0; i < 3; i++) accelSlowQ_[i] = aRaw[i];
      accelSlowInit_ = true;
    }
    const int32_t aAlphaQ = lowPassAlpha(stepQ, kTauAccelSlowQ);
    for (int i = 0; i < 3; i++)
      accelSlowQ_[i] += mulQ(aRaw[i] - accelSlowQ_[i], aAlphaQ);

    const int32_t rx = wRaw[0] - biasQ_[0];
    const int32_t ry = wRaw[1] - biasQ_[1];
    const int32_t rz = wRaw[2] - biasQ_[2];
    const int64_t w2 = sqQ(rx) + sqQ(ry) + sqQ(rz);
    const int64_t dax = aRaw[0] - accelSlowQ_[0];
    const int64_t day = aRaw[1] - accelSlowQ_[1];
    const int64_t daz = aRaw[2] - accelSlowQ_[2];
    const int64_t aDev2 = sqQ(dax) + sqQ(day) + sqQ(daz);

    const bool stillNow = (w2 < kStillW2) && (aDev2 < kStillA2);
    stillTimeUs_ = stillNow ? (stillTimeUs_ + stepUs) : 0;
    if (stillTimeUs_ > 1000000LL) stillTimeUs_ = 1000000LL;
    stationary_ = (stillTimeUs_ >= 220000LL);

    // 3. Quiet initial bias capture (never resets or blocks user angles).
    if (!calibrated_) {
      if (stillNow) {
        calTimeUs_ += stepUs;
        calCount_++;
        for (int i = 0; i < 3; i++) calSumQ_[i] += wRaw[i];
        if (calTimeUs_ >= 600000LL && calCount_ >= 6) {
          for (int i = 0; i < 3; i++) biasQ_[i] = (int32_t)(calSumQ_[i] / calCount_);
          calibrated_ = true;
        }
      }
    } else if (stationary_) {
      // While resting still, slowly refine zero-rate bias without moving the camera.
      const int32_t bk = lowPassAlpha(stepQ, kTauBiasQ);
      for (int i = 0; i < 3; i++) biasQ_[i] += mulQ(wRaw[i] - biasQ_[i], bk);
    }

    // 4. Explicit recalibration (3 s long press): re-estimate bias while view glides home.
    if (recalibrating_) {
      recalTimeUs_ += stepUs;
      recalCount_++;
      for (int i = 0; i < 3; i++) recalSumQ_[i] += wRaw[i];
      if (recalTimeUs_ >= 600000LL && recalCount_ >= 6) {
        for (int i = 0; i < 3; i++) biasQ_[i] = (int32_t)(recalSumQ_[i] / recalCount_);
        recalibrating_ = false;
        calibrated_ = true;
        angleYawQ_ = anglePitchQ_ = 0;
      }
    }

    // 5. Explicit manual view reset glide (only when resetView() is called).
    if (resetting_) {
      resetTimeUs_ += dtUs;
      int32_t uQ = (int32_t)((resetTimeUs_ * kOne) / 380000LL);
      if (uQ >= kOne) uQ = kOne;
      const int32_t u2 = mulQ(uQ, uQ);
      const int32_t e = mulQ(u2, (3 * kOne) - 2 * uQ);
      outYawQ_ = resetFromYawQ_ - mulQ(resetFromYawQ_, e);
      outPitchQ_ = resetFromPitchQ_ - mulQ(resetFromPitchQ_, e);
      if (uQ >= kOne) resetting_ = false;
      return;
    }

    // 6. Angle-hold integration:
    //    Only integrate when NOT stationary and NOT recalibrating.
    //    Use a rate deadband (not a position deadband around 0 deg!) so small
    //    resting angles stay locked exactly where the user left them.
    if (!stationary_ && !recalibrating_) {
      const int32_t wx = rateDeadbandQ(rx, rateDbQ_);
      const int32_t wy = rateDeadbandQ(ry, rateDbQ_);
      anglePitchQ_ += mulQ(mulQ(wx, sensPitchQ_), stepQ);
      angleYawQ_ += mulQ(mulQ(wy, sensYawQ_), stepQ);
      anglePitchQ_ = clampSymmetricQ(anglePitchQ_, pitchLimQ_);
      angleYawQ_ = clampSymmetricQ(angleYawQ_, yawLimQ_);
    }

    // 7. Smooth low-pass toward the held target angle (never decays toward 0).
    const int32_t alpha = lowPassAlpha(stepQ, tauQ_);
    outYawQ_ += mulQ(angleYawQ_ - outYawQ_, alpha);
    outPitchQ_ += mulQ(anglePitchQ_ - outPitchQ_, alpha);
  }

  // Explicit user-triggered view reset (glides back to front view over 0.38 s).
  void resetView() {
    resetFromYawQ_ = outYawQ_;
    resetFromPitchQ_ = outPitchQ_;
    resetTimeUs_ = 0;
    resetting_ = true;
    angleYawQ_ = anglePitchQ_ = 0;
  }

  void recalibrate() {
    resetView();
    recalibrating_ = true;
    recalTimeUs_ = 0;
    recalCount_ = 0;
    recalSumQ_[0] = recalSumQ_[1] = recalSumQ_[2] = 0;
  }

  bool recalibrating() const { return recalibrating_; }
  float yawRad() const { return (float)outYawQ_ * (1.0f / 65536.0f); }
  float pitchRad() const { return (float)outPitchQ_ * (1.0f / 65536.0f); }
  float yawDeg() const { return (float)outYawQ_ * (57.2957795f / 65536.0f); }
  float pitchDeg() const { return (float)outPitchQ_ * (57.2957795f / 65536.0f); }
  bool calibrated() const { return calibrated_; }
  bool stationary() const { return stationary_; }
  float biasYawDps() const { return (float)biasQ_[1] * (57.2957795f / 65536.0f); }

 private:
  static constexpr int32_t kTauAccelSlowQ = 32768;  // 0.5 s
  static constexpr int32_t kTauBiasQ = 131072;      // 2.0 s

  static constexpr int64_t kStillW2 = orbit_detail::q16Sq(0.055);  // (rad/s)^2
  static constexpr int64_t kStillA2 = orbit_detail::q16Sq(0.075);  // g^2

  static int32_t toQ(float v) {
    return (int32_t)(v * 65536.0f + (v >= 0 ? 0.5f : -0.5f));
  }
  static int32_t mulQ(int32_t a, int32_t b) {
    return (int32_t)(((int64_t)a * b + 32768) >> 16);
  }
  static int64_t sqQ(int32_t a) { return (int64_t)a * a; }

  static int32_t expNegQ(int32_t xQ) {
    if (xQ <= 0) return kOne;
    if (xQ > 16 * kOne) return 0;
    int shifts = 0;
    while (xQ > (kOne >> 1)) {
      xQ >>= 1;
      shifts++;
    }
    const int32_t x2 = mulQ(xQ, xQ);
    const int32_t num = 12 * kOne - 6 * xQ + x2;
    const int32_t den = 12 * kOne + 6 * xQ + x2;
    int32_t y = (int32_t)(((int64_t)num << 16) / den);
    while (shifts-- > 0) y = mulQ(y, y);
    return y;
  }

  static int32_t lowPassAlpha(int32_t dtQ, int32_t tauQ) {
    if (tauQ < 327) tauQ = 327;  // >= 5 ms
    const int32_t xQ = (int32_t)(((int64_t)dtQ << 16) / tauQ);
    return kOne - expNegQ(xQ);
  }

  static int32_t rateDeadbandQ(int32_t r, int32_t db) {
    if (r >= -db && r <= db) return 0;
    return r >= 0 ? r - db : r + db;
  }

  static int32_t clampSymmetricQ(int32_t v, int32_t limitQ) {
    if (limitQ <= 0) return 0;
    if (v > limitQ) return limitQ;
    if (v < -limitQ) return -limitQ;
    return v;
  }

  void syncParams() {
    if (params.sensYaw == pSensYaw_ && params.sensPitch == pSensPitch_ &&
        params.yawLimitDeg == pYawLimDeg_ && params.pitchLimitDeg == pPitchLimDeg_ &&
        params.rateDeadbandDps == pRateDbDps_ && params.smoothTauS == pTauS_) {
      return;
    }
    pSensYaw_ = params.sensYaw;
    pSensPitch_ = params.sensPitch;
    pYawLimDeg_ = params.yawLimitDeg;
    pPitchLimDeg_ = params.pitchLimitDeg;
    pRateDbDps_ = params.rateDeadbandDps;
    pTauS_ = params.smoothTauS;
    sensYawQ_ = toQ(params.sensYaw);
    sensPitchQ_ = toQ(params.sensPitch);
    yawLimQ_ = toQ(params.yawLimitDeg * (3.14159265f / 180.0f));
    pitchLimQ_ = toQ(params.pitchLimitDeg * (3.14159265f / 180.0f));
    rateDbQ_ = toQ(params.rateDeadbandDps * (3.14159265f / 180.0f));
    tauQ_ = toQ(params.smoothTauS > 0.005f ? params.smoothTauS : 0.005f);
  }

  float pSensYaw_ = -1, pSensPitch_ = -1, pYawLimDeg_ = -1, pPitchLimDeg_ = -1,
        pRateDbDps_ = -1, pTauS_ = -1;
  int32_t sensYawQ_ = kOne, sensPitchQ_ = kOne, yawLimQ_ = 68629, pitchLimQ_ = 34269,
          rateDbQ_ = 1716, tauQ_ = 3932;

  int32_t mMountQ[3][3] = {};

  bool calibrated_ = false;
  int64_t calTimeUs_ = 0;
  int calCount_ = 0;
  int64_t calSumQ_[3] = {};
  int32_t biasQ_[3] = {};

  int32_t angleYawQ_ = 0, anglePitchQ_ = 0;
  int32_t outYawQ_ = 0, outPitchQ_ = 0;

  bool stationary_ = false;
  int64_t stillTimeUs_ = 0;
  int32_t accelSlowQ_[3] = {};
  bool accelSlowInit_ = false;

  bool resetting_ = false;
  int64_t resetTimeUs_ = 0;
  int32_t resetFromYawQ_ = 0, resetFromPitchQ_ = 0;

  bool recalibrating_ = false;
  int64_t recalTimeUs_ = 0;
  int recalCount_ = 0;
  int64_t recalSumQ_[3] = {};
};

}  // namespace app

#endif
