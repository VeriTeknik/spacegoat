# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
# The ESP32 layer every ESP-IDF board shares (sg_core, sg_esp). LVGL is this board's own component (components/lvgl),
# built from the commit and with the fix every LVGL board shares (../common/lvgl).
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../esp-common")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(spacegoat_dfr1221)
