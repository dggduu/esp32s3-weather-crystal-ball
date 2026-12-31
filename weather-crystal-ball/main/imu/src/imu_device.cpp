#include "imu_device.hpp"

#include <cinttypes>

#include "esp_log.h"

static const char *TAG = "IMU_DEVICE";

namespace imu {

ImuDevice::~ImuDevice() { deinit(); }

bool ImuDevice::add_driver(const DriverDescriptor &desc) {
  if (!desc.name || !desc.create) return false;
  if (driver_count_ >= MAX_DRIVERS) return false;
  drivers_[driver_count_++] = desc;
  return true;
}

namespace {

bool install_bus(i2c_port_t port, gpio_num_t sda, gpio_num_t scl,
                 uint32_t clk_hz) {
  i2c_config_t conf = {};
  conf.mode = I2C_MODE_MASTER;
  conf.sda_io_num = sda;
  conf.scl_io_num = scl;
  // Board has external 4.7k pull-ups (R13/R14); internal pull-ups are a
  // harmless backup if the external ones are not fitted.
  conf.sda_pullup_en = GPIO_PULLUP_ENABLE;
  conf.scl_pullup_en = GPIO_PULLUP_ENABLE;
  conf.master.clk_speed = clk_hz;
  conf.clk_flags = 0;

  esp_err_t err = i2c_param_config(port, &conf);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2c_param_config failed: %s", esp_err_to_name(err));
    return false;
  }
  err = i2c_driver_install(port, conf.mode, 0, 0, 0);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2c_driver_install failed: %s", esp_err_to_name(err));
    return false;
  }
  return true;
}

void scan_bus(i2c_port_t port, gpio_num_t sda, gpio_num_t scl) {
  int found = 0;
  for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
    uint8_t reg = 0x75;  // WHO_AM_I on MPU6050 / LSM6DS3TR-C
    uint8_t val = 0;
    if (i2c_master_write_read_device(port, addr, &reg, 1, &val, 1,
                                     pdMS_TO_TICKS(20)) == ESP_OK) {
      ESP_LOGI(TAG, "I2C device ACK at 0x%02X (reg 0x75 = 0x%02X)", addr, val);
      found++;
    }
  }
  if (found == 0) {
    ESP_LOGW(TAG,
             "I2C scan found no device (SDA=%d SCL=%d): check 3.3V/GND, "
             "SDA/SCL wiring, and bus pull-ups",
             (int)sda, (int)scl);
  } else {
    ESP_LOGW(TAG, "I2C scan found %d device(s), but none matched a registered "
                  "IMU driver", found);
  }
}

}  // namespace

bool ImuDevice::init(i2c_port_t port, gpio_num_t sda, gpio_num_t scl,
                     uint32_t clk_hz, const Config &config) {
  if (driver_) return true;
  if (driver_count_ == 0) {
    ESP_LOGE(TAG, "no IMU driver registered");
    return false;
  }

  port_ = port;
  config_ = config;

  if (!install_bus(port_, sda, scl, clk_hz)) return false;
  bus_installed_ = true;

  auto probe_drivers = [&]() -> bool {
    for (int i = 0; i < driver_count_ && !driver_; i++) {
      for (int a = 0; a < 2 && !driver_; a++) {
        const uint8_t addr = drivers_[i].addresses[a];
        if (!addr) continue;
        ImuDriver *d = drivers_[i].create(port_, addr, config_);
        if (d) {
          driver_ = d;
          ESP_LOGI(TAG, "driver '%s' registered at I2C 0x%02X (%s, %s)",
                   d->name(), addr, to_string(config_.accel_range),
                   to_string(config_.gyro_range));
          return true;
        }
      }
    }
    return false;
  };

  if (probe_drivers()) return true;

  // Some MPU6050 breakout boards / wiring only tolerate a slower bus; retry
  // once at 100 kHz before giving up.
  if (clk_hz > 100000) {
    ESP_LOGW(TAG, "no IMU at %" PRIu32 " Hz, retrying I2C at 100 kHz",
             clk_hz);
    i2c_driver_delete(port_);
    bus_installed_ = false;
    if (!install_bus(port_, sda, scl, 100000)) return false;
    bus_installed_ = true;
    if (probe_drivers()) return true;
  }

  ESP_LOGW(TAG, "no registered IMU driver found on I2C port %d", port_);
  scan_bus(port_, sda, scl);
  return false;
}

void ImuDevice::deinit() {
  if (driver_) {
    delete driver_;
    driver_ = nullptr;
  }
  if (bus_installed_) {
    i2c_driver_delete(port_);
    bus_installed_ = false;
  }
}

void ImuDevice::apply_axis_mapping(Sample &s) const {
  const AxisMapping &m = config_.axis;
  const float a[3] = {s.ax, s.ay, s.az};
  const float g[3] = {s.gx, s.gy, s.gz};
  if (m.x > 2 || m.y > 2 || m.z > 2) return;  // invalid mapping, leave as-is
  s.ax = (m.invert_x ? -1.0f : 1.0f) * a[m.x];
  s.ay = (m.invert_y ? -1.0f : 1.0f) * a[m.y];
  s.az = (m.invert_z ? -1.0f : 1.0f) * a[m.z];
  s.gx = (m.invert_x ? -1.0f : 1.0f) * g[m.x];
  s.gy = (m.invert_y ? -1.0f : 1.0f) * g[m.y];
  s.gz = (m.invert_z ? -1.0f : 1.0f) * g[m.z];
}

bool ImuDevice::read(Sample &out) {
  out = Sample{};
  if (!driver_) return false;
  if (!driver_->read(out)) return false;
  apply_axis_mapping(out);
  out.valid = true;
  return true;
}

}  // namespace imu
