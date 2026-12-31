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

bool install_bus(i2c_port_num_t port, gpio_num_t sda, gpio_num_t scl,
                 i2c_master_bus_handle_t *out) {
  i2c_master_bus_config_t conf = {};
  conf.i2c_port = port;
  conf.sda_io_num = sda;
  conf.scl_io_num = scl;
  conf.clk_source = I2C_CLK_SRC_DEFAULT;
  // Filter glitches shorter than 7 I2C module clock cycles (noise on long /
  // dupont leads can otherwise wedge the hardware FSM).
  conf.glitch_ignore_cnt = 7;
  // Board has external 4.7k pull-ups (R13/R14); internal pull-ups are a
  // harmless backup if the external ones are not fitted.
  conf.flags.enable_internal_pullup = true;
  const esp_err_t err = i2c_new_master_bus(&conf, out);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(err));
    *out = nullptr;
    return false;
  }
  return true;
}

bool add_device(i2c_master_bus_handle_t bus, uint8_t addr, uint32_t clk_hz,
                i2c_master_dev_handle_t *out) {
  i2c_device_config_t dev_cfg = {};
  dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dev_cfg.device_address = addr;
  dev_cfg.scl_speed_hz = clk_hz;
  if (i2c_master_bus_add_device(bus, &dev_cfg, out) != ESP_OK) {
    *out = nullptr;
    return false;
  }
  return true;
}

void scan_bus(i2c_master_bus_handle_t bus, gpio_num_t sda, gpio_num_t scl) {
  int found = 0;
  for (uint8_t addr = 0x08; addr <= 0x77; addr++) {
    if (i2c_master_probe(bus, addr, 20) == ESP_OK) {
      ESP_LOGI(TAG, "I2C device ACK at 0x%02X", addr);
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

bool ImuDevice::init(i2c_port_num_t port, gpio_num_t sda, gpio_num_t scl,
                     uint32_t clk_hz, const Config &config) {
  if (driver_) return true;
  if (driver_count_ == 0) {
    ESP_LOGE(TAG, "no IMU driver registered");
    return false;
  }

  port_ = port;
  config_ = config;

  if (!install_bus(port_, sda, scl, &bus_)) return false;
  bus_installed_ = true;

  auto probe_drivers = [&](uint32_t hz) -> bool {
    for (int i = 0; i < driver_count_ && !driver_; i++) {
      for (int a = 0; a < 2 && !driver_; a++) {
        const uint8_t addr = drivers_[i].addresses[a];
        if (!addr) continue;
        i2c_master_dev_handle_t dev = nullptr;
        if (!add_device(bus_, addr, hz, &dev)) continue;
        ImuDriver *d = drivers_[i].create(dev, addr, config_);
        if (d) {
          dev_ = dev;
          driver_ = d;
          ESP_LOGI(TAG, "driver '%s' registered at I2C 0x%02X (%s, %s)",
                   d->name(), addr, to_string(config_.accel_range),
                   to_string(config_.gyro_range));
          return true;
        }
        i2c_master_bus_rm_device(dev);
      }
    }
    return false;
  };

  if (probe_drivers(clk_hz)) return true;

  // Some MPU6050 breakout boards / wiring only tolerate a slower bus; retry
  // once at 100 kHz before giving up.
  if (clk_hz > 100000) {
    ESP_LOGW(TAG, "no IMU at %" PRIu32 " Hz, retrying I2C at 100 kHz",
             clk_hz);
    i2c_del_master_bus(bus_);
    bus_ = nullptr;
    bus_installed_ = false;
    if (!install_bus(port_, sda, scl, &bus_)) return false;
    bus_installed_ = true;
    if (probe_drivers(100000)) return true;
  }

  ESP_LOGW(TAG, "no registered IMU driver found on I2C port %d", (int)port_);
  scan_bus(bus_, sda, scl);
  return false;
}

void ImuDevice::deinit() {
  if (driver_) {
    delete driver_;
    driver_ = nullptr;
  }
  if (dev_) {
    i2c_master_bus_rm_device(dev_);
    dev_ = nullptr;
  }
  if (bus_installed_ && bus_) {
    i2c_del_master_bus(bus_);
    bus_ = nullptr;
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
