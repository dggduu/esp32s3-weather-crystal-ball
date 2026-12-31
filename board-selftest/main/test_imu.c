// IMU test: LSM6DS3TR-C over I2C.
//
// Board wiring (from EasyEDA schematic):
//   SDA=GPIO17, SCL=GPIO18 (4.7k pull-ups R13/R14), INT1=GPIO16,
//   SA0/SDO tied to GND -> 7-bit address 0x6A, CS tied to 3V3 -> I2C mode.

#include "sdkconfig.h"

#if CONFIG_TEST_IMU

#include "test_board.h"

#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <math.h>

static const char *TAG = "TEST_IMU";

#define LSM6DS3_REG_WHO_AM_I 0x0F
#define LSM6DS3_REG_CTRL1_XL 0x10
#define LSM6DS3_REG_CTRL2_G  0x11
#define LSM6DS3_REG_CTRL3_C  0x12
#define LSM6DS3_REG_OUTX_L_G 0x22 /* gyro XYZ (6 bytes) then accel XYZ (6 bytes) */

#define LSM6DS3_WHO_AM_I_VALUE 0x6A /* LSM6DS3TR-C; LSM6DS3 (non-C) = 0x69 */

static i2c_master_dev_handle_t s_dev;

static esp_err_t reg_read(uint8_t reg, uint8_t *val)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, val, 1, 100);
}

static esp_err_t reg_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = {reg, val};
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 100);
}

static void imu_task(void *arg)
{
    (void)arg;
    uint8_t raw[12];
    for (;;) {
        esp_err_t err = i2c_master_transmit_receive(s_dev, (uint8_t[]){LSM6DS3_REG_OUTX_L_G}, 1,
                                                    raw, sizeof(raw), 100);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "read samples failed: %s", esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        int16_t gx = (int16_t)(raw[0] | (raw[1] << 8));
        int16_t gy = (int16_t)(raw[2] | (raw[3] << 8));
        int16_t gz = (int16_t)(raw[4] | (raw[5] << 8));
        int16_t ax = (int16_t)(raw[6] | (raw[7] << 8));
        int16_t ay = (int16_t)(raw[8] | (raw[9] << 8));
        int16_t az = (int16_t)(raw[10] | (raw[11] << 8));
        /* +-2 g -> 0.061 mg/LSB, +-245 dps -> 8.75 mdps/LSB */
        ESP_LOGI(TAG, "accel[mg] x=%7.1f y=%7.1f z=%7.1f | gyro[dps] x=%7.2f y=%7.2f z=%7.2f",
                 ax * 0.061f, ay * 0.061f, az * 0.061f,
                 gx * 0.00875f, gy * 0.00875f, gz * 0.00875f);
        vTaskDelay(pdMS_TO_TICKS(CONFIG_TEST_IMU_INTERVAL_MS));
    }
}

esp_err_t test_imu_start(void)
{
    ESP_LOGI(TAG, "=== IMU test: LSM6DS3TR-C I2C addr=0x%02X SDA=%d SCL=%d ===",
             CONFIG_TEST_IMU_I2C_ADDR, CONFIG_TEST_IMU_SDA_GPIO, CONFIG_TEST_IMU_SCL_GPIO);

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = CONFIG_TEST_IMU_I2C_PORT,
        .sda_io_num = CONFIG_TEST_IMU_SDA_GPIO,
        .scl_io_num = CONFIG_TEST_IMU_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .flags = {
            .enable_internal_pullup = 1,
        },
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: i2c bus init: %s", esp_err_to_name(err));
        return err;
    }

    err = i2c_master_probe(bus, CONFIG_TEST_IMU_I2C_ADDR, 200);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: no ACK from 0x%02X (%s) - check SDA/SCL wiring or 3V3",
                 CONFIG_TEST_IMU_I2C_ADDR, esp_err_to_name(err));
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CONFIG_TEST_IMU_I2C_ADDR,
        .scl_speed_hz = CONFIG_TEST_IMU_I2C_HZ,
    };
    err = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: add i2c device: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t who = 0;
    err = reg_read(LSM6DS3_REG_WHO_AM_I, &who);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: WHO_AM_I read: %s", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "WHO_AM_I = 0x%02X (expected 0x%02X)", who, LSM6DS3_WHO_AM_I_VALUE);
    if (who != LSM6DS3_WHO_AM_I_VALUE) {
        if (who == 0x69) {
            ESP_LOGW(TAG, "0x69 is LSM6DS3/LSM6DS3TR (non-C); continuing");
        } else {
            ESP_LOGE(TAG, "FAIL: unexpected WHO_AM_I 0x%02X", who);
            return ESP_ERR_INVALID_RESPONSE;
        }
    }

    /* CTRL3_C: BDU=1, IF_INC=1. CTRL1_XL: 104 Hz, +-2 g. CTRL2_G: 104 Hz, +-245 dps. */
    if ((err = reg_write(LSM6DS3_REG_CTRL3_C, 0x44)) != ESP_OK ||
        (err = reg_write(LSM6DS3_REG_CTRL1_XL, 0x40)) != ESP_OK ||
        (err = reg_write(LSM6DS3_REG_CTRL2_G, 0x40)) != ESP_OK) {
        ESP_LOGE(TAG, "FAIL: config write: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t ctrl1 = 0, ctrl2 = 0;
    reg_read(LSM6DS3_REG_CTRL1_XL, &ctrl1);
    reg_read(LSM6DS3_REG_CTRL2_G, &ctrl2);
    ESP_LOGI(TAG, "CTRL1_XL=0x%02X CTRL2_G=0x%02X", ctrl1, ctrl2);

    if (xTaskCreate(imu_task, "test_imu", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL: task create");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "PASS: LSM6DS3TR-C detected, accel/gyro streaming");
    return ESP_OK;
}

#endif /* CONFIG_TEST_IMU */
