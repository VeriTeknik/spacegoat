# SPDX-License-Identifier: AGPL-3.0-or-later
# LVGL as an ESP-IDF component, the same LVGL the Linux board builds (boards/common/lvgl): the archive of the pinned
# commit is downloaded into the build directory when the project is configured, checked against its SHA-256, fixed
# (cmake/lvgl-canvas-cache-drop.cmake says what and why), then built by LVGL's own CMakeLists.txt, which registers the
# component through its env_support/cmake/esp.cmake. LVGL's Kconfig is not this component's, so no CONFIG_LV_* option
# exists (CONFIG_LV_CONF_SKIP among them): LVGL reads the shared lv_conf.h, which is on the include path below.
set(layer "${CMAKE_CURRENT_LIST_DIR}/../../../common/lvgl")
include("${layer}/cmake/lvgl-pin.cmake")

# The first, script-mode pass only asks what the component needs: what esp.cmake would say, without the download.
if(CMAKE_BUILD_EARLY_EXPANSION)
  idf_component_register(PRIV_REQUIRES esp_timer log)
  return()
endif()

set(fetched "${CMAKE_BINARY_DIR}/sg_lvgl")
set(lvgl "${fetched}/lvgl-${SG_LVGL_COMMIT}")
if(NOT EXISTS "${lvgl}/CMakeLists.txt")
  set(archive "${fetched}/lvgl-${SG_LVGL_COMMIT}.tar.gz")
  file(DOWNLOAD "https://github.com/lvgl/lvgl/archive/${SG_LVGL_COMMIT}.tar.gz" "${archive}"
    EXPECTED_HASH SHA256=${SG_LVGL_SHA256} TLS_VERIFY ON STATUS got)
  list(GET got 0 got_code)
  if(NOT got_code EQUAL 0)
    message(FATAL_ERROR "LVGL ${SG_LVGL_COMMIT} could not be downloaded: ${got}")
  endif()
  # Unpacked beside its final place and moved there whole: an unpacking cut short never looks like a finished one.
  file(REMOVE_RECURSE "${fetched}/unpack")
  file(ARCHIVE_EXTRACT INPUT "${archive}" DESTINATION "${fetched}/unpack")
  file(RENAME "${fetched}/unpack/lvgl-${SG_LVGL_COMMIT}" "${lvgl}")
  file(REMOVE_RECURSE "${fetched}/unpack")
endif()
# Every configure: the fix is made once and found made after that; anything else stops the build.
execute_process(COMMAND ${CMAKE_COMMAND} -DLVGL=${lvgl} -P "${layer}/cmake/lvgl-canvas-cache-drop.cmake"
  RESULT_VARIABLE fixed)
if(NOT fixed EQUAL 0)
  message(FATAL_ERROR "LVGL in ${lvgl} cannot be built as it is")
endif()

include("${lvgl}/CMakeLists.txt")

# The shared configuration, for LVGL and for whoever includes lvgl.h.
target_include_directories(${COMPONENT_LIB} PUBLIC "${layer}")
# lv_conf.h names the log callback (LV_LOG_PRINT_CB): LVGL itself calls it, so it is built with LVGL.
target_sources(${COMPONENT_LIB} PRIVATE "${layer}/src/lvgl_log.c")
