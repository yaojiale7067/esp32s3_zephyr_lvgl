cmake_minimum_required(VERSION 3.20.0)

# 带 qualifier 的板子（esp32s3_devkitm/esp32s3/procpu）不会自动认领
# boards/<board>.overlay，这里显式指定，避免依赖文件名约定。
set(DTC_OVERLAY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/boards/esp32s3_devkitm.overlay")

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(esp32s3_panel)

# FAT：让 elm FAT 读 MBR 找分区（见 src/app_fatfs_config.h）
# 必须在 find_package(Zephyr) 之后，这些是 Zephyr 提供的 CMake 函数。
zephyr_compile_definitions(ZEPHYR_CONFIG_OVERRIDE="app_fatfs_config.h")
zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src)

target_sources(app PRIVATE
    src/main.c
    src/dht11.c
    src/ft6336.c
    src/i2c_soft.c
    src/ili9341_panel.c
    src/nrf24.c
    src/sd_card.c
    src/screen_dht.c
    src/screen_file.c
    src/screen_nrf.c
    src/screen_relay.c
    src/shell_cmds.c
    src/ui_panel.c
)

# 中文字库和 UI 组件库直接从 Arduino 版复用：
# 它们只是纯 C 的 LVGL 代码，不依赖 Arduino API。
target_sources(app PRIVATE
    legacy/lib/lvgl/src/ui_test/fonts/ui_font_cjk12.c
    legacy/lib/lvgl/src/ui_test/ui_kit.c
)

target_include_directories(app PRIVATE
    src
    legacy/lib/lvgl/src/ui_test          # ui_kit.h 等界面层头文件
    legacy/lib/lvgl/src/ui_test/screens
)
