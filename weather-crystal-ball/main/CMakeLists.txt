# Application component (main/): the top layer.
#
# Layering (bottom -> top):
#   components/bsp/         BaseBoard API + concrete boards (IMU/key/display)
#   components/drivers/     chip drivers implementing middleware base classes
#   components/middleware/  portable interfaces + weather/city/json data models
#   main/                   application layer (this component)
#
# Inside main/:
#   main.cpp          thin entry -> boot::start()
#   boot/             composition root: bind platform drivers, register board,
#                     weather provider and compiled modes/features
#   app/              app core, shared diorama scene (scene/), UI helpers (ui/)
#   services/storage/ application-facing resource storage API
#   features/         optional features (weather/files/text/timed_text) + registry
#   modes/            display modes only: house / dog / tree / standee / earth
#
# Each feature/mode is compiled and packed into littlefs only when Kconfig
# selects it. Their registration functions are listed in the CMake blocks
# below and turned into generated .inc files for features/registry.cpp.

set(MAIN_SRCS
    "main.cpp"
    "boot/boot.cpp"
    "boot/platform.cpp"
    "boot/app_bridge.cpp"
    "app/app.cpp"
    "app/model/model_registry.cpp"
    "app/scene/snowglobe.cpp"
    "app/scene/hud.cpp"
    "app/scene/particles.cpp"
    "app/scene/seasons.cpp"
    "services/storage/storage.cpp"
    "features/registry.cpp"
)

set(MAIN_INCLUDES
    "."
    "app"
    "app/model"
    "app/scene"
    "app/ui"
    "boot"
    "features"
    "services/storage"
    "${CMAKE_CURRENT_BINARY_DIR}"
)

# registration functions of compiled units (see features/registry.cpp)
set(WEB_MODULE_REGISTERS "")
set(MODE_REGISTERS "")

set(WEB_EMBED_FILES)
if(CONFIG_SNOWGLOBE_FEATURE_PROVISION)
    list(APPEND MAIN_SRCS "app/ui/provision_scene.cpp")
endif()

# --- Feature: weather web page (provider lives in drivers/net/openmeteo) ----
if(CONFIG_SNOWGLOBE_FEATURE_WEATHER AND NOT CONFIG_SNOWGLOBE_SNOW_ONLY)
    list(APPEND MAIN_SRCS "features/weather/web.cpp")
    list(APPEND MAIN_INCLUDES "features/weather")
    list(APPEND WEB_EMBED_FILES "features/weather/weather.html")
    list(APPEND WEB_MODULE_REGISTERS "registerWeatherWebModule")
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

# --- Feature: text overlay ---------------------------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_TEXT)
    list(APPEND MAIN_SRCS
        "features/text/text_scene.cpp"
        "features/text/text_store.cpp"
        "features/text/web.cpp"
    )
    list(APPEND MAIN_INCLUDES "features/text")
    list(APPEND WEB_EMBED_FILES "features/text/text.html")
    list(APPEND WEB_MODULE_REGISTERS "registerTextWebModule")
    set(MODE_TEXT_ENABLED 1)
endif()

# --- Feature: timed text -----------------------------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_TIMED_TEXT)
    list(APPEND MAIN_SRCS
        "features/timed_text/timed_text.cpp"
        "features/timed_text/web.cpp"
    )
    list(APPEND MAIN_INCLUDES "features/timed_text")
    list(APPEND WEB_EMBED_FILES "features/timed_text/timed_text.html")
    list(APPEND WEB_MODULE_REGISTERS "registerTimedTextWebModule")
    set(MODE_TIMED_TEXT_ENABLED 1)
endif()

# --- Feature: files / model & resource manager -------------------------------
if(CONFIG_SNOWGLOBE_FEATURE_FILES)
    list(APPEND MAIN_SRCS "features/files/web.cpp")
    list(APPEND MAIN_INCLUDES "features/files")
    list(APPEND WEB_EMBED_FILES "features/files/files.html")
    list(APPEND WEB_MODULE_REGISTERS "registerFilesWebModule")
    set(MODE_FILES_ENABLED 1)
endif()

# --- Diorama modes: model + setup live inside each mode folder ---------------
if(CONFIG_SNOWGLOBE_MODEL_EARTH)
    set(SNOWGLOBE_MODEL_ID "earth")
elseif(CONFIG_SNOWGLOBE_MODEL_DOG)
    set(SNOWGLOBE_MODEL_ID "dog")
    list(APPEND MAIN_SRCS
        "modes/dog/model/src/model_dog.cpp"
        "modes/dog/dog_bubble.cpp"
        "modes/dog/setup.cpp"
        "modes/dog/web.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "modes/dog"
        "modes/dog/model/include"
    )
    list(APPEND WEB_EMBED_FILES "modes/dog/dog.html")
    list(APPEND WEB_MODULE_REGISTERS "registerDogWebModule")
    list(APPEND MODE_REGISTERS "registerDogMode")
elseif(CONFIG_SNOWGLOBE_MODEL_TREE)
    set(SNOWGLOBE_MODEL_ID "tree")
    list(APPEND MAIN_SRCS
        "modes/tree/model/src/model_tree.cpp"
        "modes/tree/setup.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "modes/tree"
        "modes/tree/model/include"
    )
    list(APPEND MODE_REGISTERS "registerTreeMode")
elseif(CONFIG_SNOWGLOBE_MODEL_STANDEE)
    set(SNOWGLOBE_MODEL_ID "standee")
    list(APPEND MAIN_SRCS
        "modes/standee/model/src/model_standee.cpp"
        "modes/standee/setup.cpp"
        "modes/standee/web.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "modes/standee"
        "modes/standee/model/include"
    )
    list(APPEND WEB_MODULE_REGISTERS "registerStandeeWebModule")
    list(APPEND MODE_REGISTERS "registerStandeeMode")
else()
    set(SNOWGLOBE_MODEL_ID "house")
    list(APPEND MAIN_SRCS
        "modes/house/model/src/model_house.cpp"
        "modes/house/setup.cpp"
    )
    list(APPEND MAIN_INCLUDES
        "modes/house"
        "modes/house/model/include"
    )
    list(APPEND MODE_REGISTERS "registerHouseMode")
endif()

set(MODE_WEB_REGISTRY_INC "// Auto-generated by main/CMakeLists.txt -- do not edit.\n")
foreach(fn IN LISTS WEB_MODULE_REGISTERS)
    string(APPEND MODE_WEB_REGISTRY_INC "WEB_MODULE_REGISTER(${fn})\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/web_registry.inc"
     CONTENT "${MODE_WEB_REGISTRY_INC}")

set(MODE_REGISTRY_INC "// Auto-generated by main/CMakeLists.txt -- do not edit.\n")
foreach(fn IN LISTS MODE_REGISTERS)
    string(APPEND MODE_REGISTRY_INC "MODE_REGISTER(${fn})\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/mode_registry.inc"
     CONTENT "${MODE_REGISTRY_INC}")

message(STATUS "SnowGlobe Kconfig mode/model: ${SNOWGLOBE_MODEL_ID} (house=${CONFIG_SNOWGLOBE_MODEL_HOUSE} dog=${CONFIG_SNOWGLOBE_MODEL_DOG} tree=${CONFIG_SNOWGLOBE_MODEL_TREE} standee=${CONFIG_SNOWGLOBE_MODEL_STANDEE} earth=${CONFIG_SNOWGLOBE_MODEL_EARTH})")
message(STATUS "SnowGlobe Kconfig modes: weather=${MODE_WEATHER_ENABLED} (provider openmeteo=${CONFIG_SNOWGLOBE_WEATHER_PROVIDER_OPENMETEO}) earth=${MODE_EARTH_ENABLED} text=${MODE_TEXT_ENABLED} timed_text=${MODE_TIMED_TEXT_ENABLED} files=${MODE_FILES_ENABLED} dog=${CONFIG_SNOWGLOBE_MODEL_DOG} standee=${MODE_STANDEE_ENABLED}")
message(STATUS "SnowGlobe web modules: ${WEB_MODULE_REGISTERS}; mode setups: ${MODE_REGISTERS}")

idf_component_register(
    SRCS ${MAIN_SRCS}
    INCLUDE_DIRS ${MAIN_INCLUDES}
    EMBED_TXTFILES ${WEB_EMBED_FILES}
    REQUIRES
        bsp
        middleware
        drivers
        shapo-gfx
        esp_http_client
        esp_http_server
        esp_timer
        esp_hw_support
        freertos
        nvs_flash
        mbedtls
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
#   data/app/snowglobe/common/{text,timed_text}/      -> /text, /timed_text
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
            set(SNOWGLOBE_COMMON_DIR "${LITTLEFS_DATA_DIR}/app/snowglobe/common")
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
