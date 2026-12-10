# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(
    camper-van-hub
    VERSION 1.0
    LANGUAGES C CXX)

target_sources(app PRIVATE
    src/main.cpp
    src/events.cpp
    ${ZEPHYR_BASE}/../modules/lib/gui/lvgl/src/drivers/draw/eve/lv_draw_eve_display.c
)

target_include_directories(app PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    # Protocol definitions shared with the AVR nodes (camper-van/common/protocol)
    ${CMAKE_CURRENT_SOURCE_DIR}/../../../common/protocol
)

add_subdirectory(src/controls)
add_subdirectory(src/display)
add_subdirectory(src/network)