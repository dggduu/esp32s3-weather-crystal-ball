# Snowglobe demo (ported from example-esp32s3-echomouth) on the ESP32-S3
# minimal dev board + BOE1.8 ST77916 360x360 QSPI screen + GPIO6 TouchKey.
cmake_minimum_required(VERSION 3.16)

# ShapoGFX is an ESP-IDF component itself (named shapo-gfx), checked out at
# components/shapo-gfx (v1.32.0). Export SHAPOGFX_PATH to point at another
# checkout if needed.
if(DEFINED ENV{SHAPOGFX_PATH})
    set(SHAPOGFX_PATH_DIR "$ENV{SHAPOGFX_PATH}")
else()
    get_filename_component(SHAPOGFX_PATH_DIR "${CMAKE_CURRENT_LIST_DIR}/components/shapo-gfx" ABSOLUTE)
endif()
if(NOT EXISTS "${SHAPOGFX_PATH_DIR}/include/shapoco/gfx2d/graphics2d.hpp")
    message(FATAL_ERROR
        "ShapoGFX not found at ${SHAPOGFX_PATH_DIR}: clone https://github.com/shapoco/shapo-gfx "
        "into components/shapo-gfx or export SHAPOGFX_PATH=<path to shapo-gfx>")
endif()
message(STATUS "ShapoGFX: ${SHAPOGFX_PATH_DIR}")

# components/shapo-gfx keeps the component name "shapo-gfx" required by the
# main component.
set(EXTRA_COMPONENT_DIRS
    "${CMAKE_CURRENT_LIST_DIR}/components")

# Only main and its dependencies are built (main -> touchkey / shapo-gfx / esp_lcd_st77916).
set(COMPONENTS main)

# Resources (standee .sst models, text / timed-text JSON scripts) are stored in
# the littlefs partition built from ./data (see main/CMakeLists.txt) and managed
# from the web portal or tools/snowglobe_cli.py.

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(echomouth-boe18-st77916-snowglobe)
