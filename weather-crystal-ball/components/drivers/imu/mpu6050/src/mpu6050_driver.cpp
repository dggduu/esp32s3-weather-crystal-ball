// MPU6050 / pin-compatible MPU6500-family backend for imu::ImuDevice.
//
// Talks to the sensor registers directly over the I2C master driver
// (driver/i2c_master.h), so there is no dependency on the espressif/mpu6050
// component (which still includes driver/i2c.h through esp_driver_i2c and
// therefore no longer builds on ESP-IDF 6.x). Registers used:
//   0x75 WHO_AM_I (0x68 MPU6050, 0x70/0x71/0x73 MPU6500/9250 family)
//   0x6B PWR_MGMT_1 (wake up), 0x1B GYRO_CONFIG, 0x1C ACCEL_CONFIG
//   0x3B..0x48 accel XYZ, temperature, gyro XYZ (single 14-byte burst)
// Only the feature subset shared with the production LSM6DS3TR-C is exposed:
// WHO_AM_I probe, accelerometer/gyroscope full-scale range, 3-axis sample and
// temperature. No DMP, FIFO, auxiliary I2C, motion detection or interrupt-pin
// configuration is used.

#include "imu_mpu6050.hpp"

#include <cmath>
#include <new>

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace imu {
namespace {

constexpr float kDpsToRad = 3.14159265358979323846f / 180.0f;
constexpr uint8_t kRegGyroConfig = 0x1B;
constexpr uint8_t kRegAccelConfig = 0x1C;
constexpr uint8_t kRegAccelTempGyro = 0x3B;
constexpr uint8_t kRegPwrMgmt1 = 0x6B;
constexpr uint8_t kRegWhoAmI = 0x75;
constexpr size_t kBurstBytes = 14;
constexpr int kXferTimeoutMs = 20;
constexpr uint8_t kWhoAmIMpu6050 = 0x68;
// AD0 low -> 0x68, AD0 high -> 0x69 (most breakout modules strap AD0 low).
constexpr uint8_t kAddrAd0Low = 0x68;
constexpr uint8_t kAddrAd0High = 0x69;

bool writeReg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value) {
  uint8_t buf[2] = {reg, value};
  return i2c_master_transmit(dev, buf, sizeof(buf), kXferTimeoutMs) == ESP_OK;
}

bool readRegs(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *out,
              size_t len) {
  return i2c_master_transmit_receive(dev, &reg, 1, out, len,
                                     kXferTimeoutMs) == ESP_OK;
}

uint8_t accel_fs_bits(AccelRange r) {
  switch (r) {
    case AccelRange::G2: return 0;
    case AccelRange::G4: return 1;
    case AccelRange::G8: return 2;
    case AccelRange::G16: return 3;
  }
  return 0;
}

uint8_t gyro_fs_bits(GyroRange r) {
  switch (r) {
    case GyroRange::DPS250: return 0;
    case GyroRange::DPS500: return 1;
    case GyroRange::DPS1000: return 2;
    case GyroRange::DPS2000: return 3;
  }
  return 0;
}

float accel_lsb_per_g(AccelRange r) {
  switch (r) {
    case AccelRange::G2: return 16384.0f;
    case AccelRange::G4: return 8192.0f;
    case AccelRange::G8: return 4096.0f;
    case AccelRange::G16: return 2048.0f;
  }
  return 16384.0f;
}

float gyro_lsb_per_dps(GyroRange r) {
  switch (r) {
    case GyroRange::DPS250: return 131.0f;
    case GyroRange::DPS500: return 65.5f;
    case GyroRange::DPS1000: return 32.8f;
    case GyroRange::DPS2000: return 16.4f;
  }
  return 131.0f;
}

class Mpu6050Driver : public ImuDriver {
 public:
  Mpu6050Driver(i2c_master_dev_handle_t dev, uint8_t address,
                const Config &config, bool mpu6500_temp)
      : dev_(dev),
        address_(address),
        accel_scale_(1.0f / accel_lsb_per_g(config.accel_range)),
        gyro_scale_(kDpsToRad / gyro_lsb_per_dps(config.gyro_range)),
        mpu6500_temp_(mpu6500_temp) {}

  const char *name() const override { return "mpu6050"; }

  bool read(Sample &out) override {
    uint8_t buf[kBurstBytes] = {};
    if (!readRegs(dev_, kRegAccelTempGyro, buf, sizeof(buf))) {
      if (!logged_error_) {
        logged_error_ = true;
        ESP_LOGE("IMU_MPU6050", "burst read failed at 0x%02X", address_);
      }
      return false;
    }

    int16_t raw[7];
    for (int i = 0; i < 7; i++) {
      raw[i] = (int16_t)((uint16_t)buf[i * 2] << 8 | buf[i * 2 + 1]);
    }

    out = Sample{};
    out.ax = (float)raw[0] * accel_scale_;
    out.ay = (float)raw[1] * accel_scale_;
    out.az = (float)raw[2] * accel_scale_;
    // MPU6050: T[C] = raw/340 + 36.53; MPU6500/9250: raw/333.87 + 21.0.
    out.temperature_c =
        mpu6500_temp_ ? (float)raw[3] / 333.87f + 21.0f
                      : (float)raw[3] / 340.0f + 36.53f;
    out.gx = (float)raw[4] * gyro_scale_;
    out.gy = (float)raw[5] * gyro_scale_;
    out.gz = (float)raw[6] * gyro_scale_;
    out.valid = true;
    return true;
  }

 private:
  i2c_master_dev_handle_t dev_;
  uint8_t address_;
  float accel_scale_;
  float gyro_scale_;
  bool mpu6500_temp_;
  bool logged_error_ = false;
};

ImuDriver *create_mpu6050(i2c_master_dev_handle_t dev, uint8_t address,
                          const Config &config) {
  uint8_t id = 0;
  if (!readRegs(dev, kRegWhoAmI, &id, 1)) {
    ESP_LOGW("IMU_MPU6050", "0x%02X: WHO_AM_I read failed", address);
    return nullptr;
  }
  // 0x68: MPU6050/MPU6000. 0x70/0x71/0x73: common pin-compatible
  // MPU6500/MPU9250-family modules (same basic accel/gyro register layout).
  if (id != kWhoAmIMpu6050 && id != 0x70 && id != 0x71 && id != 0x73) {
    ESP_LOGW("IMU_MPU6050",
             "0x%02X: unexpected WHO_AM_I=0x%02X (expected 0x68/0x70/0x71/0x73)",
             address, id);
    return nullptr;
  }
  ESP_LOGI("IMU_MPU6050", "0x%02X: WHO_AM_I=0x%02X (%s)", address, id,
           id == kWhoAmIMpu6050 ? "MPU6050" : "MPU6500/9250-compatible");

  const uint8_t afs = (uint8_t)(accel_fs_bits(config.accel_range) << 3);
  const uint8_t gfs = (uint8_t)(gyro_fs_bits(config.gyro_range) << 3);
  if (!writeReg(dev, kRegAccelConfig, afs) ||
      !writeReg(dev, kRegGyroConfig, gfs) ||
      !writeReg(dev, kRegPwrMgmt1, 0x00)) {
    ESP_LOGW("IMU_MPU6050", "0x%02X: configuration write failed", address);
    return nullptr;
  }
  // Gyro startup after wake-up; datasheet-safe settle margin.
  vTaskDelay(pdMS_TO_TICKS(50));

  return new (std::nothrow)
      Mpu6050Driver(dev, address, config, id != kWhoAmIMpu6050);
}

}  // namespace

const DriverDescriptor &mpu6050_driver() {
  static const DriverDescriptor desc = {
      "mpu6050",
      {kAddrAd0Low, kAddrAd0High},
      &create_mpu6050,
  };
  return desc;
}

}  // namespace imu
