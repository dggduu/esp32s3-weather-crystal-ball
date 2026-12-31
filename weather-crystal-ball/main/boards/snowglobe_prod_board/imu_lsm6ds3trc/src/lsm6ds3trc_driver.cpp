// LSM6DS3TR-C backend for imu::ImuDevice (production board IMU).
//
// I2C wiring: SDA=GPIO17, SCL=GPIO18 (4.7k pull-ups), SA0=GND -> 0x6A,
// CS=3V3 (I2C mode). Registers used:
//   0x0F WHO_AM_I (0x6A; LSM6DS3/LSM6DS3TR non-C = 0x69)
//   0x10 CTRL1_XL (ODR_XL + FS_XL), 0x11 CTRL2_G (ODR_G + FS_G),
//   0x12 CTRL3_C  (BDU + IF_INC)
//   0x20..0x2D    OUT_TEMP_L/H, OUTX_L_G..OUTZ_H_G, OUTX_L_A..OUTZ_H_A
// Only the common feature subset (accel/gyro/temperature over I2C polling)
// is exposed, matching imu::ImuDriver.

#include "imu_lsm6ds3trc.hpp"

#include <cmath>
#include <new>

#include "driver/i2c.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

namespace imu {
namespace {

constexpr float kDpsToRad = 3.14159265358979323846f / 180.0f;

constexpr uint8_t kRegWhoAmI = 0x0F;
constexpr uint8_t kRegCtrl1Xl = 0x10;
constexpr uint8_t kRegCtrl2G = 0x11;
constexpr uint8_t kRegCtrl3C = 0x12;
constexpr uint8_t kRegOutTempL = 0x20;
constexpr size_t kBurstBytes = 14;  // temp(2) + gyro(6) + accel(6)

constexpr uint8_t kWhoAmIValue = 0x6A;  // LSM6DS3TR-C

// ODR = 0100b -> 104 Hz for both accel and gyro.
constexpr uint8_t kCtrlOdr104Hz = 0x40;

uint8_t to_fs_xl(AccelRange r) {
  switch (r) {
    case AccelRange::G2: return 0;
    case AccelRange::G4: return 1;
    case AccelRange::G8: return 2;
    case AccelRange::G16: return 3;
  }
  return 0;
}

uint8_t to_fs_g(GyroRange r) {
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
    case AccelRange::G2: return 16384.0f;  // 0.061 mg/LSB
    case AccelRange::G4: return 8192.0f;   // 0.122 mg/LSB
    case AccelRange::G8: return 4096.0f;   // 0.244 mg/LSB
    case AccelRange::G16: return 2048.0f;  // 0.488 mg/LSB
  }
  return 16384.0f;
}

// Gyro sensitivity: 8.75 / 17.50 / 35 / 70 mdps per LSB.
float gyro_mdps_per_lsb(GyroRange r) {
  switch (r) {
    case GyroRange::DPS250: return 8.75f;
    case GyroRange::DPS500: return 17.50f;
    case GyroRange::DPS1000: return 35.0f;
    case GyroRange::DPS2000: return 70.0f;
  }
  return 8.75f;
}

class Lsm6ds3trcDriver : public ImuDriver {
 public:
  Lsm6ds3trcDriver(i2c_port_t port, uint8_t address, const Config &config)
      : port_(port),
        address_(address),
        accel_scale_(1.0f / accel_lsb_per_g(config.accel_range)),
        gyro_scale_(gyro_mdps_per_lsb(config.gyro_range) * 1e-3f * kDpsToRad) {}

  const char *name() const override { return "lsm6ds3tr-c"; }

  bool read(Sample &out) override {
    uint8_t buf[kBurstBytes] = {};
    const esp_err_t err = i2c_master_write_read_device(
        port_, address_, &kRegOutTempL, 1, buf, sizeof(buf),
        pdMS_TO_TICKS(20));
    if (err != ESP_OK) {
      if (!logged_error_) {
        logged_error_ = true;
        ESP_LOGE("IMU_LSM6DS3", "burst read failed at 0x%02X: %s", address_,
                 esp_err_to_name(err));
      }
      return false;
    }

    auto s16 = [&buf](int i) {
      return (int16_t)((uint16_t)buf[i] | ((uint16_t)buf[i + 1] << 8));
    };
    const int16_t temp = s16(0);
    const int16_t gx = s16(2), gy = s16(4), gz = s16(6);
    const int16_t ax = s16(8), ay = s16(10), az = s16(12);

    out = Sample{};
    out.ax = (float)ax * accel_scale_;
    out.ay = (float)ay * accel_scale_;
    out.az = (float)az * accel_scale_;
    // LSM6DS3TR-C: T[C] = raw/256 + 25.
    out.temperature_c = (float)temp / 256.0f + 25.0f;
    out.gx = (float)gx * gyro_scale_;
    out.gy = (float)gy * gyro_scale_;
    out.gz = (float)gz * gyro_scale_;
    out.valid = true;
    return true;
  }

 private:
  i2c_port_t port_;
  uint8_t address_;
  float accel_scale_;
  float gyro_scale_;
  bool logged_error_ = false;
};

bool write_reg(i2c_port_t port, uint8_t address, uint8_t reg, uint8_t val) {
  uint8_t buf[2] = {reg, val};
  return i2c_master_write_to_device(port, address, buf, sizeof(buf),
                                    pdMS_TO_TICKS(20)) == ESP_OK;
}

ImuDriver *create_lsm6ds3trc(i2c_port_t port, uint8_t address,
                             const Config &config) {
  uint8_t id = 0;
  const esp_err_t id_err = i2c_master_write_read_device(
      port, address, &kRegWhoAmI, 1, &id, 1, pdMS_TO_TICKS(20));
  if (id_err != ESP_OK) {
    ESP_LOGW("IMU_LSM6DS3", "0x%02X: WHO_AM_I read failed: %s", address,
             esp_err_to_name(id_err));
    return nullptr;
  }
  if (id != kWhoAmIValue) {
    if (id == 0x69) {
      ESP_LOGW("IMU_LSM6DS3", "0x%02X: WHO_AM_I=0x69 (LSM6DS3/TR non-C); continuing",
               address);
    } else {
      ESP_LOGW("IMU_LSM6DS3", "0x%02X: unexpected WHO_AM_I=0x%02X (expected 0x%02X)",
               address, id, kWhoAmIValue);
      return nullptr;
    }
  }
  ESP_LOGI("IMU_LSM6DS3", "0x%02X: WHO_AM_I=0x%02X (LSM6DS3TR-C)", address, id);

  // BDU=1, IF_INC=1; 104 Hz; ranges from Config.
  if (!write_reg(port, address, kRegCtrl3C, 0x44) ||
      !write_reg(port, address, kRegCtrl1Xl,
                 (uint8_t)(kCtrlOdr104Hz | (to_fs_xl(config.accel_range) << 2))) ||
      !write_reg(port, address, kRegCtrl2G,
                 (uint8_t)(kCtrlOdr104Hz | (to_fs_g(config.gyro_range) << 2)))) {
    ESP_LOGW("IMU_LSM6DS3", "0x%02X: register config write failed", address);
    return nullptr;
  }
  return new (std::nothrow) Lsm6ds3trcDriver(port, address, config);
}

}  // namespace

const DriverDescriptor &lsm6ds3trc_driver() {
  // SA0 low -> 0x6A (board), SA0 high -> 0x6B.
  static const DriverDescriptor desc = {
      "lsm6ds3tr-c",
      {0x6A, 0x6B},
      &create_lsm6ds3trc,
  };
  return desc;
}

}  // namespace imu
