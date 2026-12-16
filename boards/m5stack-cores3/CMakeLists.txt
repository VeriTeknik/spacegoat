# SPDX-License-Identifier: AGPL-3.0-or-later
cmake_minimum_required(VERSION 3.16)
# The ESP32 platform layer every ESP-IDF board shares (sg_esp).
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../esp-common")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(spacegoat_cores3)
