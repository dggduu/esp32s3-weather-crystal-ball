# Snowglobe application component.
#
# Application-level modules (board, network/web portal, weather, city store,
# models, IMU backend, text/timed-text features) live under main/; components/
# only keeps reusable / third-party libraries (shapo-gfx, esp_lcd_st77916,
# touchkey). The board layer absorbed the former bsp component.

set(MAIN_SRCS
    "shapogfx_main.cpp"
    "board/src/board.cpp"
    "key/src/key.cpp"
    "keys/touchkey/key_touchkey.cpp"
    "network/src/network.cpp"
    "web/web.cpp"
    "web/web_weather.cpp"
    "web/web_text.cpp"
    "web/web_timed_text.cpp"
    "web/web_files.cpp"
    "storage/src/storage.cpp"
    "city_store/src/city_store.cpp"
    "weather/src/weather.cpp"
    "weather/src/weather_service.cpp"
    "weathers/openmeteo/src/openmeteo_provider.cpp"
    "model/src/model_registry.cpp"
    "imu/src/imu_device.cpp"
)

set(MAIN_INCLUDES
    "."
    "app"
    "modes/snowglobe"
    "modes/text"
    "modes/timed_text"
    "board/include"
    "key/include"
    "keys/touchkey"
    "network/include"
    "web"
    "city_store/include"
    "storage/include"
    "weather/include"
    "weathers/openmeteo/include"
    "model/include"
    "json_lite/include"
    "imu/include"
)

# Target board: only the Kconfig-selected board folder is compiled. The
# production board is the default; the old minimal-dev-board setup stays
# selectable via CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD.
if(CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD)
    list(APPEND MAIN_SRCS
        "boards/snowglobe_board/board_snowglobe_board.cpp"
        "boards/snowglobe_board/panel_out.cpp"
        "boards/snowglobe_board/board_screen.c"
        "boards/snowglobe_board/imu_mpu6050/src/mpu6050_driver.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "boards/snowglobe_board"
        "boards/snowglobe_board/imu_mpu6050/include"
    )
else()
    list(APPEND MAIN_SRCS
        "boards/snowglobe_prod_board/board_snowglobe_prod_board.cpp"
        "boards/snowglobe_prod_board/panel_out.cpp"
        "boards/snowglobe_prod_board/board_screen.c"
        "boards/snowglobe_prod_board/imu_lsm6ds3trc/src/lsm6ds3trc_driver.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "boards/snowglobe_prod_board"
        "boards/snowglobe_prod_board/imu_lsm6ds3trc/include"
    )
endif()
message(STATUS "SnowGlobe Kconfig board: dev=${CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD} prod=${CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_PROD_BOARD}")

# ESP-IDF runs this file in script mode during component scan, where
# CONFIGURE_DEPENDS is rejected; after adding a new app/*.cpp run
# `idf.py reconfigure` once so the glob picks it up.
file(GLOB APP_SRCS "${CMAKE_CURRENT_LIST_DIR}/app/*.cpp")
file(GLOB MODE_SRCS "${CMAKE_CURRENT_LIST_DIR}/modes/*/*.cpp")
if(NOT CONFIG_SNOWGLOBE_MODEL_DOG)
    # Dog mode's emotion bubble is only compiled when dog is the selected model.
    list(FILTER MODE_SRCS EXCLUDE REGEX "dog_bubble\\.cpp$")
endif()
list(APPEND MAIN_SRCS ${APP_SRCS} ${MODE_SRCS})

# Diorama model: only the Kconfig-selected implementation (choice
# SNOWGLOBE_MODEL_* under "Diorama model compiled into the firmware") is
# compiled into the firmware. Within the compiled model, whether it is
# selectable at runtime still comes from the littlefs manifest
# /model/<id>.json (data/model/<id>.json).
if(CONFIG_SNOWGLOBE_MODEL_DOG)
    list(APPEND MAIN_SRCS "models/model_dog/src/model_dog.cpp")
    list(APPEND MAIN_INCLUDES "models/model_dog/include")
elseif(CONFIG_SNOWGLOBE_MODEL_TREE)
    list(APPEND MAIN_SRCS "models/model_tree/src/model_tree.cpp")
    list(APPEND MAIN_INCLUDES "models/model_tree/include")
elseif(CONFIG_SNOWGLOBE_MODEL_STANDEE)
    list(APPEND MAIN_SRCS "models/model_standee/src/model_standee.cpp")
    list(APPEND MAIN_INCLUDES "models/model_standee/include")
else()
    list(APPEND MAIN_SRCS "models/model_house/src/model_house.cpp")
    list(APPEND MAIN_INCLUDES "models/model_house/include")
endif()

message(STATUS "SnowGlobe Kconfig model: house=${CONFIG_SNOWGLOBE_MODEL_HOUSE} dog=${CONFIG_SNOWGLOBE_MODEL_DOG} tree=${CONFIG_SNOWGLOBE_MODEL_TREE} standee=${CONFIG_SNOWGLOBE_MODEL_STANDEE}")

# Dog-mode web page and emotion bubble are exclusive to the dog model.
set(WEB_EMBED_FILES
    "web/provision.html"
    "web/station_shell.html"
    "web/weather.html"
    "web/text.html"
    "web/timed_text.html"
    "web/files.html"
)
if(CONFIG_SNOWGLOBE_MODEL_DOG)
    list(APPEND MAIN_SRCS "web/web_dog.cpp")
    list(APPEND WEB_EMBED_FILES "web/dog.html")
endif()

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS ${MAIN_INCLUDES}
    EMBED_TXTFILES ${WEB_EMBED_FILES}
    REQUIRES
        joltwallet__littlefs
        shapo-gfx
        touchkey
        esp_lcd_st77916
        esp_lcd
        esp_driver_gpio
        esp_driver_spi
        esp_driver_i2c
        esp_driver_ledc
        esp_adc
        esp_hw_support
        esp_timer
        freertos
        nvs_flash
        esp_wifi
        esp_netif
        esp_event
        esp_http_server
        esp_http_client
        esp-tls
        mbedtls
        mdns
        lwip
        mpu6050
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-error=format-truncation)

# Put hot rasterizer functions in IRAM (see original example-esp32s3-echomouth).
idf_component_get_property(SHAPOGFX_LIB shapo-gfx COMPONENT_LIB)
target_compile_definitions(${SHAPOGFX_LIB} PRIVATE
    "SHAPOGFX3D_HOT_ATTR=__attribute__((section(\".iram1.gfx3d\")))"
    SHAPOGFX3D_HOT_INSTANTIATE=1)

# LittleFS resource partition image: built from ./data at build time (text /
# timed_text JSON resources and standee .sst models) and flashed together
# with the app (FLASH_IN_PROJECT).
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/../data")
    littlefs_create_partition_image(littlefs "${CMAKE_CURRENT_LIST_DIR}/../data" FLASH_IN_PROJECT)
else()
    message(WARNING "data/ directory not found; littlefs image will be empty")
endif()
