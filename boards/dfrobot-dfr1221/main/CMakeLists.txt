# SPDX-License-Identifier: AGPL-3.0-or-later
# The board: its panel and touch, its loop with the worker and the setup network, its ground and boot screen, sleep and
# tones, and the screens and the press reading every LVGL board shares (../../common/lvgl), drawn in round mode. Storage, the network, the setup network and
# the hub client are the shared sg_esp component (../../esp-common/sg_esp).
set(layer "${CMAKE_CURRENT_LIST_DIR}/../../common/lvgl")
idf_component_register(
  SRCS "app_main.c" "panel.c" "touch.c" "worker.c" "worker_lane.c" "setup_net.c" "setup_menu.c" "turn_rule.c" "dial.c" "sleep_rule.c" "tone.c"
       "${layer}/src/ui.c" "${layer}/src/press.c" "${layer}/src/view_draw.c" "../../common/sg_strings.c" "../../common/sg_status_view.c"
  INCLUDE_DIRS "." "${layer}/src" "../../common"
  PRIV_REQUIRES sg_core sg_esp lvgl esp_lcd esp_driver_spi esp_driver_i2c esp_driver_ledc esp_driver_gpio esp_driver_i2s esp_timer
                esp_psram esp_app_format
  LDFRAGMENTS "linker.lf")

# The fonts are built into the program (boards/common/lvgl/fonts), under the names the screen layer declares.
if(NOT CMAKE_BUILD_EARLY_EXPANSION)
  foreach(font "IBMPlexSans.ttf;sg_font_ttf" "SpaceGrotesk-Medium-subset.ttf;sg_display_ttf")
    list(GET font 0 file)
    list(GET font 1 name)
    add_custom_command(OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/${name}.c"
      COMMAND ${CMAKE_COMMAND} -DIN=${layer}/fonts/${file} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/${name}.c -DNAME=${name}
              -P ${layer}/cmake/embed.cmake
      DEPENDS "${layer}/fonts/${file}" "${layer}/cmake/embed.cmake" VERBATIM)
    target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/${name}.c")
  endforeach()
endif()
