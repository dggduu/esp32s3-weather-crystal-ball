# Driver layer: concrete implementations of middleware platform interfaces and
# chip/hardware drivers. Organized by function then chip/backend:
#   display/st77916        ST77916 QSPI panel (platform::DisplayDriver)
#   imu/lsm6ds3trc          production board IMU driver
#   imu/mpu6050             dev board IMU driver
#   key/esp32_touch         ESP32-S3 touch sensor key driver (platform::KeyDriver)
#   fs/littlefs             littlefs filesystem backend (platform::Filesystem)
#   net/esp32               ESP32-S3 network stack + web portal server
#   net/openmeteo           Open-Meteo weather provider (HTTPS client)
set(DRIVER_SRCS
    "display/st77916/esp_lcd_st77916.c"
    "display/st77916/esp_lcd_st77916_mipi.c"
    "display/st77916/esp_lcd_st77916_spi.c"
    "display/st77916/st77916_display.cpp"
    "fs/littlefs/littlefs_store.cpp"
    "imu/lsm6ds3trc/src/lsm6ds3trc_driver.cpp"
    "imu/mpu6050/src/mpu6050_driver.cpp"
    "key/esp32_touch/touchkey.c"
    "key/esp32_touch/esp32_touch_key.cpp"
    "net/esp32/network.cpp"
    "net/esp32/web.cpp"
)
set(DRIVER_INCLUDES
    "display/st77916"
    "display/st77916/include"
    "display/st77916/priv_include"
    "fs/littlefs"
    "imu/lsm6ds3trc/include"
    "imu/mpu6050/include"
    "key/esp32_touch"
    "net/esp32"
)
if(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
    list(APPEND DRIVER_SRCS "net/openmeteo/openmeteo_provider.cpp")
    list(APPEND DRIVER_INCLUDES "net/openmeteo")
endif()

set(NET_PAGES "net/esp32/pages/station_shell.html")
if(CONFIG_SNOWGLOBE_FEATURE_PROVISION)
    list(APPEND NET_PAGES "net/esp32/pages/provision.html")
endif()

idf_component_register(
    SRCS ${DRIVER_SRCS}
    INCLUDE_DIRS ${DRIVER_INCLUDES}
    EMBED_TXTFILES ${NET_PAGES}
    REQUIRES
        middleware
    PRIV_REQUIRES
        esp_lcd
        esp_driver_spi
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_ledc
        esp_driver_touch_sens
        esp_adc
        button
        touch_button
        touch_button_sensor
        touch_sensor_lowlevel
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        esp_http_client
        esp-tls
        mbedtls
        mdns
        nvs_flash
        lwip
        esp_timer
        esp_hw_support
        freertos
        joltwallet__littlefs
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-error=format-truncation)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_ST77916_VER_MAJOR=2
    ESP_LCD_ST77916_VER_MINOR=0
    ESP_LCD_ST77916_VER_PATCH=2)
