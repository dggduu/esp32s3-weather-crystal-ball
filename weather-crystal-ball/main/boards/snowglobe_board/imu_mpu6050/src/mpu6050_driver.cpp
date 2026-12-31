// MPU6050 / pin-compatible MPU6500-family backend for imu::ImuDevice.
//
// Uses the espressif/mpu6050 component for probe / range config / wake-up,
// and reads the sensor data registers in a single 14-byte I2C burst:
//   0x3B..0x40 accel XYZ, 0x41..0x42 temp, 0x43..0x48 gyro XYZ.
// Only the feature subset shared with the production LSM6DS3TR-C is exposed:
// WHO_AM_I probe, accelerometer/gyroscope full-scale range, 3-axis sample and
// temperature. No DMP, FIFO, auxiliary I2C, motion detection or interrupt-pin
// configuration is used.

#include "imu_mpu6050.hpp"

#include <cmath>
#include <new>

#include "driver/i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mpu6050.h"

namespace imu {
namespace {

constexpr float kDpsToRad = 3.14159265358979323846f / 180.0f;
constexpr uint8_t kRegAccelTempGyro = 0x3B;
constexpr size_t kBurstBytes = 14;

mpu6050_acce_fs_t to_acce_fs(AccelRange r) {
  switch (r) {
    case AccelRange::G2: return ACCE_FS_2G;
    case AccelRange::G4: return ACCE_FS_4G;
    case AccelRange::G8: return ACCE_FS_8G;
    case AccelRange::G16: return ACCE_FS_16G;
  }
  return ACCE_FS_2G;
}

mpu6050_gyro_fs_t to_gyro_fs(GyroRange r) {
  switch (r) {
    case GyroRange::DPS250: return GYRO_FS_250DPS;
    case GyroRange::DPS500: return GYRO_FS_500DPS;
    case GyroRange::DPS1000: return GYRO_FS_1000DPS;
    case GyroRange::DPS2000: return GYRO_FS_2000DPS;
  }
  return GYRO_FS_250DPS;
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
  Mpu6050Driver(mpu6050_handle_t handle, i2c_port_t port, uint8_t address,
                const Config &config, bool mpu6500_temp)
      : handle_(handle),
        port_(port),
        address_(address),
        accel_scale_(1.0f / accel_lsb_per_g(config.accel_range)),
        gyro_scale_(kDpsToRad / gyro_lsb_per_dps(config.gyro_range)),
        mpu6500_temp_(mpu6500_temp) {}

  ~Mpu6050Driver() override {
    if (handle_) {
      mpu6050_delete(handle_);
      handle_ = nullptr;
    }
  }

  const char *name() const override { return "mpu6050"; }

  bool read(Sample &out) override {
    if (!handle_) return false;

    uint8_t buf[kBurstBytes] = {};
    const esp_err_t err = i2c_master_write_read_device(
        port_, address_, &kRegAccelTempGyro, 1, buf, sizeof(buf),
        pdMS_TO_TICKS(20));
    if (err != ESP_OK) {
      if (!logged_error_) {
        logged_error_ = true;
        ESP_LOGE("IMU_MPU6050", "burst read failed at 0x%02X: %s", address_,
                 esp_err_to_name(err));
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
  mpu6050_handle_t handle_;
  i2c_port_t port_;
  uint8_t address_;
  float accel_scale_;
  float gyro_scale_;
  bool mpu6500_temp_;
  bool logged_error_ = false;
};

ImuDriver *create_mpu6050(i2c_port_t port, uint8_t address,
                          const Config &config) {
  mpu6050_handle_t handle = mpu6050_create(port, address);
  if (!handle) return nullptr;

  uint8_t id = 0;
  const esp_err_t id_err = mpu6050_get_deviceid(handle, &id);
  if (id_err != ESP_OK) {
    ESP_LOGW("IMU_MPU6050", "0x%02X: WHO_AM_I read failed: %s", address,
             esp_err_to_name(id_err));
    mpu6050_delete(handle);
    return nullptr;
  }
  // 0x68: MPU6050/MPU6000. 0x70/0x71/0x73: common pin-compatible
  // MPU6500/MPU9250-family modules (same basic accel/gyro register layout).
  if (id != MPU6050_WHO_AM_I_VAL && id != 0x70 && id != 0x71 && id != 0x73) {
    ESP_LOGW("IMU_MPU6050",
             "0x%02X: unexpected WHO_AM_I=0x%02X (expected 0x68/0x70/0x71/0x73)",
             address, id);
    mpu6050_delete(handle);
    return nullptr;
  }
  ESP_LOGI("IMU_MPU6050", "0x%02X: WHO_AM_I=0x%02X (%s)", address, id,
           id == MPU6050_WHO_AM_I_VAL ? "MPU6050" : "MPU6500/9250-compatible");

  if (mpu6050_config(handle, to_acce_fs(config.accel_range),
                     to_gyro_fs(config.gyro_range)) != ESP_OK) {
    mpu6050_delete(handle);
    return nullptr;
  }
  if (mpu6050_wake_up(handle) != ESP_OK) {
    mpu6050_delete(handle);
    return nullptr;
  }
  // Gyro startup after wake-up; datasheet-safe settle margin.
  vTaskDelay(pdMS_TO_TICKS(50));

  auto *drv = new (std::nothrow)
      Mpu6050Driver(handle, port, address, config, id != 0x68);
  if (!drv) {
    mpu6050_delete(handle);
    return nullptr;
  }
  return drv;
}

}  // namespace

const DriverDescriptor &mpu6050_driver() {
  // AD0 low -> 0x68, AD0 high -> 0x69 (most breakout modules strap AD0 low).
  static const DriverDescriptor desc = {
      "mpu6050",
      {MPU6050_I2C_ADDRESS, MPU6050_I2C_ADDRESS_1},
      &create_mpu6050,
  };
  return desc;
}

}  // namespace imu
