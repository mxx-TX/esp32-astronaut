# The following five lines of boilerplate have to be in your project's
# CMakeLists in this exact order for cmake to work correctly
cmake_minimum_required(VERSION 3.22)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3-astronaut VERSION 0.1.0)

# GCC esp-15.2.0 can crash in the RTL IRA pass on ESP-IDF's RGB LCD driver.
# This board uses ST77916 over SPI, so the RGB implementation is not used.
# Keep its symbols available for esp_lvgl_port, but compile this single file
# without optimization until the toolchain is updated to esp-15.3.0 or newer.
set_source_files_properties(
    "${IDF_PATH}/components/esp_lcd/rgb/esp_lcd_panel_rgb.c"
    TARGET_DIRECTORY __idf_esp_lcd
    PROPERTIES COMPILE_OPTIONS "-O0"
)
