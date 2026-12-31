idf_component_register(SRCS "touch_button_example_main.c" "touch_wifi.c"
                    INCLUDE_DIRS "."
                    PRIV_REQUIRES console espressif__touch_button espressif__button
                                  espressif__touch_button_sensor espressif__touch_sensor_lowlevel
                                  esp_driver_touch_sens
                                  esp_wifi esp_netif esp_event nvs_flash lwip)
