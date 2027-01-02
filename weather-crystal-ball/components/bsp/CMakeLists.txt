# BSP layer: base board API + concrete boards.
#
# base_board/ holds the common hardware API exposed upwards
# (board::BaseBoard, board runtime, platform:: key/IMU usage, display strip
# service). Each board folder only composes the chip drivers (drivers/*)
# through platform base classes and implements the board differences.
set(BSP_SRCS
    "base_board/base_board.cpp"
    "base_board/bsp_board.cpp"
    "base_board/imu_device.cpp"
    "base_board/key.cpp"
    "base_board/screen/panel_out.cpp"
)
if(CONFIG_SNOWGLOBE_BOARD_SNOWGLOBE_BOARD)
    list(APPEND BSP_SRCS "snowglobe_board/board_snowglobe_board.cpp")
    set(BSP_BOARD_DIR "snowglobe_board")
else()
    list(APPEND BSP_SRCS "snowglobe_prod_board/board_snowglobe_prod_board.cpp")
    set(BSP_BOARD_DIR "snowglobe_prod_board")
endif()

idf_component_register(
    SRCS ${BSP_SRCS}
    INCLUDE_DIRS
        "base_board"
        "base_board/screen"
        "${BSP_BOARD_DIR}"
    REQUIRES
        middleware
        drivers
        shapo-gfx
        freertos
        esp_driver_gpio
        esp_driver_spi
        esp_driver_i2c
        esp_adc
    PRIV_REQUIRES
        esp_timer
        esp_hw_support
)

target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -Wno-error=format-truncation)
