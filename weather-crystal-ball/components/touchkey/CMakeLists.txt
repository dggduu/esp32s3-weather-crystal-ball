# Touch-key (copper foil on GPIO6 / ESP32-S3 touch channel 6) wrapper.
idf_component_register(
    SRCS "touchkey.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_driver_touch_sens
        esp_timer
        button
        touch_button
        touch_button_sensor
        touch_sensor_lowlevel
)
