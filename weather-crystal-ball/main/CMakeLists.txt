# Snowglobe application component.
#
# Application-level modules (board, network/web portal, weather, city store,
# models, IMU backend, text/timed-text features) live under main/; components/
# only keeps reusable / third-party libraries (shapo-gfx, esp_lcd_st77916,
# touchkey). The board layer absorbed the former bsp component.
#
# Every display mode / feature mode is self-contained under main/modes/<mode>/
# (sources, web module, HTML page and its littlefs resource data). A mode is
# only compiled, its HTML embedded, and its resources bound into the littlefs
# image when its Kconfig switch selects it.

set(MAIN_SRCS
    "shapogfx_main.cpp"
    "app/app.cpp"
    "board/src/board.cpp"
    "key/src/key.cpp"
    "keys/touchkey/key_touchkey.cpp"
    "network/src/network.cpp"
    "web/web.cpp"
    "storage/src/storage.cpp"
    "city_store/src/city_store.cpp"
    "weather/src/weather.cpp"
    "weather/src/weather_service.cpp"
    "model/src/model_registry.cpp"
    "imu/src/imu_device.cpp"
)

set(MAIN_INCLUDES
    "."
    "app"
    "board/include"
    "key/include"
    "keys/touchkey"
    "network/include"
    "web"
    "city_store/include"
    "storage/include"
    "weather/include"
    "model/include"
    "json_lite/include"
    "imu/include"
)

# Core web portal pages: the station shell is always embedded; the
# provisioning page only with the provisioning feature.
set(WEB_EMBED_FILES
    "web/station_shell.html"
)
if(CONFIG_SNOWGLOBE_FEATURE_PROVISION)
    list(APPEND MAIN_SRCS "app/provision_scene.cpp")
    list(APPEND WEB_EMBED_FILES "web/provision.html")
endif()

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

# --- Core 3D snowglobe mode (always compiled) -------------------------------
list(APPEND MAIN_SRCS
    "modes/snowglobe/snowglobe.cpp"
    "modes/snowglobe/hud.cpp"
    "modes/snowglobe/particles.cpp"
    "modes/snowglobe/seasons.cpp"
)
list(APPEND MAIN_INCLUDES "modes/snowglobe")

# --- Mode: weather (selected provider + city/weather web page) --------------
if(CONFIG_SNOWGLOBE_FEATURE_WEATHER AND NOT CONFIG_SNOWGLOBE_SNOW_ONLY)
    list(APPEND MAIN_SRCS "modes/weather/web.cpp")
    list(APPEND MAIN_INCLUDES "modes/weather")
    list(APPEND WEB_EMBED_FILES "modes/weather/weather.html")

    # Weather provider: only the Kconfig-selected implementation under
    # main/weathers/<name>/ is compiled. The choice is only visible in
    # menuconfig while the weather feature is enabled.
    if(CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO)
        list(APPEND MAIN_SRCS "weathers/openmeteo/src/openmeteo_provider.cpp")
        list(APPEND MAIN_INCLUDES "weathers/openmeteo/include")
    endif()
    set(MODE_WEATHER_ENABLED 1)
endif()

# --- Mode: Earth 3D globe ----------------------------------------------------
if(CONFIG_SNOWGLOBE_MODEL_EARTH)
    list(APPEND MAIN_SRCS
        "modes/earth/earth_model.cpp"
        "modes/earth/earth_texture.cpp"
        "modes/earth/earth_daynight.cpp"
        "modes/earth/earth_atmosphere.cpp"
        "modes/earth/earth_renderer.cpp"
        "modes/earth/earth_overlay.cpp"
        "modes/earth/earth_geo.cpp"
        "modes/earth/earth_scene.cpp"
    )
    list(APPEND MAIN_INCLUDES "modes/earth")
    set(MODE_EARTH_ENABLED 1)
endif()

# --- Mode: text overlay -----------------------------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_TEXT)
    list(APPEND MAIN_SRCS
        "modes/text/text_scene.cpp"
        "modes/text/text_store.cpp"
        "modes/text/web.cpp"
    )
    list(APPEND MAIN_INCLUDES "modes/text")
    list(APPEND WEB_EMBED_FILES "modes/text/text.html")
    set(MODE_TEXT_ENABLED 1)
endif()

# --- Mode: timed text -------------------------------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT)
    list(APPEND MAIN_SRCS
        "modes/timed_text/timed_text.cpp"
        "modes/timed_text/web.cpp"
    )
    list(APPEND MAIN_INCLUDES "modes/timed_text")
    list(APPEND WEB_EMBED_FILES "modes/timed_text/timed_text.html")
    set(MODE_TIMED_TEXT_ENABLED 1)
endif()

# --- Mode: files / model & resource manager ---------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_FILES)
    list(APPEND MAIN_SRCS "modes/files/web.cpp")
    list(APPEND MAIN_INCLUDES "modes/files")
    list(APPEND WEB_EMBED_FILES "modes/files/files.html")
    set(MODE_FILES_ENABLED 1)
endif()

# Diorama model: only the Kconfig-selected implementation (choice
# SNOWGLOBE_MODEL_* under "Diorama model compiled into the firmware") is
# compiled into the firmware. The dog model also owns the dog mode folder
# (web page/API and emotion bubble). Within the compiled model, whether it is
# selectable at runtime still comes from the littlefs manifest
# /model/<id>.json (data/model/<id>.json).
if(CONFIG_SNOWGLOBE_MODEL_EARTH)
    set(SNOWGLOBE_MODEL_ID "earth")
    # Earth is a separate display mode: no diorama model is compiled.
elseif(CONFIG_SNOWGLOBE_MODEL_DOG)
    set(SNOWGLOBE_MODEL_ID "dog")
    list(APPEND MAIN_SRCS
        "models/model_dog/src/model_dog.cpp"
        "modes/dog/dog_bubble.cpp"
        "modes/dog/web.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "models/model_dog/include"
        "modes/dog"
    )
    list(APPEND WEB_EMBED_FILES "modes/dog/dog.html")
elseif(CONFIG_SNOWGLOBE_MODEL_TREE)
    set(SNOWGLOBE_MODEL_ID "tree")
    list(APPEND MAIN_SRCS "models/model_tree/src/model_tree.cpp")
    list(APPEND MAIN_INCLUDES "models/model_tree/include")
elseif(CONFIG_SNOWGLOBE_MODEL_STANDEE)
    set(SNOWGLOBE_MODEL_ID "standee")
    list(APPEND MAIN_SRCS "models/model_standee/src/model_standee.cpp")
    list(APPEND MAIN_INCLUDES "models/model_standee/include")
else()
    set(SNOWGLOBE_MODEL_ID "house")
    list(APPEND MAIN_SRCS "models/model_house/src/model_house.cpp")
    list(APPEND MAIN_INCLUDES "models/model_house/include")
endif()

message(STATUS "SnowGlobe Kconfig mode/model: ${SNOWGLOBE_MODEL_ID} (house=${CONFIG_SNOWGLOBE_MODEL_HOUSE} dog=${CONFIG_SNOWGLOBE_MODEL_DOG} tree=${CONFIG_SNOWGLOBE_MODEL_TREE} standee=${CONFIG_SNOWGLOBE_MODEL_STANDEE} earth=${CONFIG_SNOWGLOBE_MODEL_EARTH})")
message(STATUS "SnowGlobe Kconfig modes: weather=${MODE_WEATHER_ENABLED} (provider openmeteo=${CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO}) earth=${MODE_EARTH_ENABLED} text=${MODE_TEXT_ENABLED} timed_text=${MODE_TIMED_TEXT_ENABLED} files=${MODE_FILES_ENABLED} dog=${CONFIG_SNOWGLOBE_MODEL_DOG}")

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
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-error=format-truncation)

# Put hot rasterizer functions in IRAM (see original example-esp32s3-echomouth).
idf_component_get_property(SHAPOGFX_LIB shapo-gfx COMPONENT_LIB)
target_compile_definitions(${SHAPOGFX_LIB} PRIVATE
    "SHAPOGFX3D_HOT_ATTR=__attribute__((section(\".iram1.gfx3d\")))"
    SHAPOGFX3D_HOT_INSTANTIATE=1)

# LittleFS resource partition image. Every display mode owns its own source
# directory under data/modes/<mode>/ and only the selected mode is staged:
#   data/modes/<house|dog|tree|standee>/model/<id>.json -> /model/<id>.json
#   data/modes/snowglobe/common/{text,timed_text}/      -> /text, /timed_text
#   data/modes/standee/standee/                         -> /standee
#   data/modes/earth/earth/                             -> /earth
#   data/config and unscoped root files are always carried over.
# The staging tree is rebuilt at CMake configure time; edits under data/ are
# tracked via CMAKE_CONFIGURE_DEPENDS so the image is regenerated.
set(LITTLEFS_DATA_DIR "${CMAKE_CURRENT_LIST_DIR}/../data")
set(LITTLEFS_STAGE_DIR "${CMAKE_BINARY_DIR}/littlefs_data")

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(EXISTS "${LITTLEFS_DATA_DIR}")
        file(GLOB_RECURSE LITTLEFS_TRACKED_FILES "${LITTLEFS_DATA_DIR}/*")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
            "${LITTLEFS_DATA_DIR}" ${LITTLEFS_TRACKED_FILES})
    endif()

    if(EXISTS "${LITTLEFS_STAGE_DIR}")
        file(REMOVE_RECURSE "${LITTLEFS_STAGE_DIR}")
    endif()
    file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}")

    if(EXISTS "${LITTLEFS_DATA_DIR}")
        # Unscoped files directly under data/ always belong to the image.
        file(GLOB LITTLEFS_ROOT_ENTRIES "${LITTLEFS_DATA_DIR}/*")
        foreach(entry IN LISTS LITTLEFS_ROOT_ENTRIES)
            if(NOT IS_DIRECTORY "${entry}")
                file(COPY "${entry}" DESTINATION "${LITTLEFS_STAGE_DIR}")
            endif()
        endforeach()
        if(EXISTS "${LITTLEFS_DATA_DIR}/config")
            file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/config")
            file(COPY "${LITTLEFS_DATA_DIR}/config/" DESTINATION "${LITTLEFS_STAGE_DIR}/config")
        endif()

        if(CONFIG_SNOWGLOBE_MODEL_EARTH)
            # Earth mode owns only its own littlefs directory.
            set(EARTH_DATA_DIR "${LITTLEFS_DATA_DIR}/modes/earth/earth")
            if(EXISTS "${EARTH_DATA_DIR}")
                file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/earth")
                file(COPY "${EARTH_DATA_DIR}/" DESTINATION "${LITTLEFS_STAGE_DIR}/earth")
            else()
                message(WARNING "${EARTH_DATA_DIR} not found; the littlefs image will omit the Earth textures")
            endif()
        else()
            # Snowglobe mode: selected diorama manifest + its common overlays.
            set(MODE_DATA_DIR "${LITTLEFS_DATA_DIR}/modes/${SNOWGLOBE_MODEL_ID}")
            if(EXISTS "${MODE_DATA_DIR}/model/${SNOWGLOBE_MODEL_ID}.json")
                file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/model")
                file(COPY "${MODE_DATA_DIR}/model/${SNOWGLOBE_MODEL_ID}.json"
                     DESTINATION "${LITTLEFS_STAGE_DIR}/model")
            else()
                message(WARNING "${MODE_DATA_DIR}/model/${SNOWGLOBE_MODEL_ID}.json not found; the littlefs image will omit the model manifest")
            endif()
            set(SNOWGLOBE_COMMON_DIR "${LITTLEFS_DATA_DIR}/modes/snowglobe/common")
            if(CONFIG_SNOWGLOBE_FEATURE_TEXT AND EXISTS "${SNOWGLOBE_COMMON_DIR}/text")
                file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/text")
                file(COPY "${SNOWGLOBE_COMMON_DIR}/text/" DESTINATION "${LITTLEFS_STAGE_DIR}/text")
            endif()
            if(CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT AND EXISTS "${SNOWGLOBE_COMMON_DIR}/timed_text")
                file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/timed_text")
                file(COPY "${SNOWGLOBE_COMMON_DIR}/timed_text/" DESTINATION "${LITTLEFS_STAGE_DIR}/timed_text")
            endif()
            if(CONFIG_SNOWGLOBE_MODEL_STANDEE AND EXISTS "${LITTLEFS_DATA_DIR}/modes/standee/standee")
                file(MAKE_DIRECTORY "${LITTLEFS_STAGE_DIR}/standee")
                file(COPY "${LITTLEFS_DATA_DIR}/modes/standee/standee/" DESTINATION "${LITTLEFS_STAGE_DIR}/standee")
            endif()
        endif()
    endif()
    message(STATUS "SnowGlobe littlefs data staged for mode '${SNOWGLOBE_MODEL_ID}' at ${LITTLEFS_STAGE_DIR}")
endif()

littlefs_create_partition_image(littlefs "${LITTLEFS_STAGE_DIR}" FLASH_IN_PROJECT)
