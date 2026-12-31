set(MAIN_SRCS "test_bat.c" "app_main.c")

if(CONFIG_TEST_WIFI)
    list(APPEND MAIN_SRCS "test_wifi.c")
endif()
if(CONFIG_TEST_IMU)
    list(APPEND MAIN_SRCS "test_imu.c")
endif()
if(CONFIG_TEST_LCD)
    list(APPEND MAIN_SRCS "test_lcd.c")
endif()
if(CONFIG_TEST_I2S)
    list(APPEND MAIN_SRCS "test_i2s.c")
endif()
if(CONFIG_TEST_TOUCH)
    list(APPEND MAIN_SRCS "test_touch.c")
endif()
if(CONFIG_TEST_BAT)
    list(APPEND MAIN_SRCS "test_bat.c")
endif()
if(CONFIG_TEST_HTTP)
    list(APPEND MAIN_SRCS "test_http.c")
endif()
if(CONFIG_TEST_USB_CDC)
    list(APPEND MAIN_SRCS "test_usb_cdc.c")
endif()

message(STATUS "Board tests: WIFI=${CONFIG_TEST_WIFI} IMU=${CONFIG_TEST_IMU} LCD=${CONFIG_TEST_LCD} I2S=${CONFIG_TEST_I2S} TOUCH=${CONFIG_TEST_TOUCH} BAT=${CONFIG_TEST_BAT} HTTP=${CONFIG_TEST_HTTP}")

# Requirements are listed unconditionally: component dependency resolution runs
# before Kconfig symbols are available to component CMakeLists, so conditional
# REQUIRES would be dropped. Unused sources are still excluded above, and
# MINIMAL_BUILD keeps only main + these dependencies.
idf_component_register(SRCS ${MAIN_SRCS}
                       INCLUDE_DIRS ""
                       REQUIRES
                           freertos
                           esp_timer
                           esp_driver_gpio
                           esp_driver_spi
                           esp_driver_i2c
                           esp_driver_i2s
                           esp_driver_touch_sens
                           esp_adc
                           esp_lcd
                           esp_lcd_st77916
                           esp_wifi
                           esp_netif
                           esp_event
                           nvs_flash
                           lwip
                           esp_http_client
                           mbedtls
                           esp_driver_usb_serial_jtag
                       PRIV_REQUIRES
                           spi_flash)
