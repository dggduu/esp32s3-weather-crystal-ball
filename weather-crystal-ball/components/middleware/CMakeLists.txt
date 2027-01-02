# Middleware layer: portable interfaces (platform/*.hpp), shared data models
# (weather, city store), JSON helper and build feature switches.
# No ESP-IDF hardware driver code lives here; concrete drivers live in
# components/drivers/.
idf_component_register(
    SRCS
        "src/platform_registry.cpp"
        "city_store/src/city_store.cpp"
        "weather/weather.cpp"
        "weather/weather_service.cpp"
    INCLUDE_DIRS
        "include"
        "city_store/include"
        "weather"
    REQUIRES
        esp_http_server
    PRIV_REQUIRES
        nvs_flash
        esp_timer
        esp_hw_support
        freertos
)
