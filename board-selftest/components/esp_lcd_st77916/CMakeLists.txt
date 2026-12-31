idf_component_register(SRCS "esp_lcd_st77916.c" "esp_lcd_st77916_spi.c" "esp_lcd_st77916_mipi.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "priv_include"
                       REQUIRES "esp_lcd" "esp_driver_gpio")

# Version strings used by the driver's log line (normally injected by the
# component manager from idf_component.yml).
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_ST77916_VER_MAJOR=2
    ESP_LCD_ST77916_VER_MINOR=0
    ESP_LCD_ST77916_VER_PATCH=2)
