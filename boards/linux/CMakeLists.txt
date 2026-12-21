# SPDX-License-Identifier: AGPL-3.0-or-later
# SpaceGoat display device on Linux. `-DSG_BACKEND=headless` (default: tests and screenshots, no window),
# `sdl` (a window on a desktop, for development), `drm` (a real screen on Linux: the device itself).
cmake_minimum_required(VERSION 3.16)
project(spacegoat_display C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(SG_BACKEND "headless" CACHE STRING "headless, sdl or drm")

# LVGL, pinned to the commit of release v9.6.0 and to the digest of its archive (boards/common/lvgl/cmake/lvgl-pin.cmake):
# what is fetched is checked before it is built, then fixed (boards/common/lvgl/cmake/lvgl-canvas-cache-drop.cmake says
# what and why). A local checkout can be given with -DSG_LVGL_DIR=...; it must carry the fix, and the build stops when
# it does not.
# The screen layer every LVGL board shares: the screens, the fonts, LVGL's configuration and its fix.
set(SG_LVGL_LAYER ${CMAKE_CURRENT_SOURCE_DIR}/../common/lvgl)
include(${SG_LVGL_LAYER}/cmake/lvgl-pin.cmake)
set(LV_BUILD_CONF_PATH ${SG_LVGL_LAYER}/lv_conf.h CACHE PATH "" FORCE)
set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CONFIG_LV_USE_THORVG OFF CACHE BOOL "" FORCE)
if(SG_BACKEND STREQUAL "sdl")
  add_compile_definitions(SG_BACKEND_SDL)
elseif(SG_BACKEND STREQUAL "drm")
  add_compile_definitions(SG_BACKEND_DRM)
endif()
set(SG_LVGL_FIX ${SG_LVGL_LAYER}/cmake/lvgl-canvas-cache-drop.cmake)
if(SG_LVGL_DIR)
  execute_process(COMMAND ${CMAKE_COMMAND} -DLVGL=${SG_LVGL_DIR} -DCHECK=1 -P ${SG_LVGL_FIX} RESULT_VARIABLE SG_LVGL_FIXED)
  if(NOT SG_LVGL_FIXED EQUAL 0)
    message(FATAL_ERROR "-DSG_LVGL_DIR=${SG_LVGL_DIR} cannot be built as it is")
  endif()
  add_subdirectory(${SG_LVGL_DIR} lvgl EXCLUDE_FROM_ALL)
else()
  include(FetchContent)
  FetchContent_Declare(lvgl URL https://github.com/lvgl/lvgl/archive/${SG_LVGL_COMMIT}.tar.gz URL_HASH SHA256=${SG_LVGL_SHA256}
    PATCH_COMMAND ${CMAKE_COMMAND} -DLVGL=<SOURCE_DIR> -P ${SG_LVGL_FIX})
  FetchContent_MakeAvailable(lvgl)
endif()

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
file(GLOB CORE_SRC CONFIGURE_DEPENDS ${ROOT}/core/src/*.c)
add_library(sg_core STATIC ${CORE_SRC} ${ROOT}/core/third_party/monocypher/monocypher.c ${ROOT}/core/third_party/monocypher/monocypher-ed25519.c)
target_include_directories(sg_core PUBLIC ${ROOT}/core/include PRIVATE ${ROOT}/core/third_party/monocypher)
# The core's own warnings are the core's test build's business (core/Makefile); the vendored library has none.
# The shapes and the face use libm.
target_link_libraries(sg_core PUBLIC m)

# The font is built into the program: a device has no source tree to read it from.
set(SG_FONT ${SG_LVGL_LAYER}/fonts/IBMPlexSans.ttf)
set(SG_FONT_C ${CMAKE_CURRENT_BINARY_DIR}/sg_font_ttf.c)
add_custom_command(OUTPUT ${SG_FONT_C}
  COMMAND ${CMAKE_COMMAND} -DIN=${SG_FONT} -DOUT=${SG_FONT_C} -P ${SG_LVGL_LAYER}/cmake/embed.cmake
  DEPENDS ${SG_FONT} ${SG_LVGL_LAYER}/cmake/embed.cmake VERBATIM)
# The face of the views' eyebrow and line (boards/common/lvgl/README.md: a subset of it).
set(SG_DISPLAY_FONT ${SG_LVGL_LAYER}/fonts/SpaceGrotesk-Medium-subset.ttf)
set(SG_DISPLAY_FONT_C ${CMAKE_CURRENT_BINARY_DIR}/sg_display_ttf.c)
add_custom_command(OUTPUT ${SG_DISPLAY_FONT_C}
  COMMAND ${CMAKE_COMMAND} -DIN=${SG_DISPLAY_FONT} -DOUT=${SG_DISPLAY_FONT_C} -DNAME=sg_display_ttf -P ${SG_LVGL_LAYER}/cmake/embed.cmake
  DEPENDS ${SG_DISPLAY_FONT} ${SG_LVGL_LAYER}/cmake/embed.cmake VERBATIM)
# LVGL's log callback (lv_conf.h, LV_LOG_PRINT_CB): LVGL itself calls it, so whatever links LVGL links it too.
add_library(sg_lvgl_log STATIC ${SG_LVGL_LAYER}/src/lvgl_log.c)
target_include_directories(sg_lvgl_log PUBLIC ${SG_LVGL_LAYER}/src)
target_link_libraries(sg_lvgl_log PRIVATE lvgl)
target_compile_options(sg_lvgl_log PRIVATE -Wall -Wextra -Werror -Wshadow)
target_link_libraries(lvgl PUBLIC sg_lvgl_log)
add_library(sg_ui STATIC ${SG_LVGL_LAYER}/src/ui.c ${SG_LVGL_LAYER}/src/view_draw.c src/backend_headless.c ${SG_FONT_C} ${SG_DISPLAY_FONT_C} ${ROOT}/boards/common/sg_strings.c
  ${ROOT}/boards/common/sg_status_view.c)
target_include_directories(sg_ui PUBLIC ${SG_LVGL_LAYER}/src src ${ROOT}/boards/common)
target_link_libraries(sg_ui PUBLIC sg_core lvgl)
target_compile_options(sg_ui PRIVATE -Wall -Wextra -Werror -Wshadow)

# The round board's own setup screen (boards/dfrobot-dfr1221/main/setup_menu.c) is drawn as that board builds it, and
# what its loop does when the setup network takes the screen (turn_rule.c) is run on the real flow.
add_executable(shots tools/shots.c ${ROOT}/boards/dfrobot-dfr1221/main/setup_menu.c ${ROOT}/boards/dfrobot-dfr1221/main/turn_rule.c
                     ${SG_LVGL_LAYER}/src/press.c)
target_include_directories(shots PRIVATE ${ROOT}/boards/dfrobot-dfr1221/main ${ROOT}/boards/esp-common/sg_esp
  ${ROOT}/boards/esp-common/sg_esp/tests/stubs)
target_link_libraries(shots sg_ui)
target_compile_options(shots PRIVATE -Wall -Wextra -Werror -Wshadow)

find_package(CURL REQUIRED)
find_package(Threads REQUIRED)
# The signed requests to the hub service: the display's and the updater's.
add_library(sg_hub STATIC src/hub.c)
target_include_directories(sg_hub PUBLIC src)
target_compile_options(sg_hub PRIVATE -Wall -Wextra -Werror -Wshadow)
target_link_libraries(sg_hub PUBLIC sg_core CURL::libcurl)
# The URL of a request: the longest origin and the longest path, whole or refused.
add_executable(hub_url_test tests/hub_url_test.c)
target_link_libraries(hub_url_test sg_hub)
target_compile_options(hub_url_test PRIVATE -Wall -Wextra -Werror -Wshadow)
add_library(sg_board STATIC src/store.c src/app.c ${SG_LVGL_LAYER}/src/press.c src/config.c src/net_address.c)
target_include_directories(sg_board PUBLIC src)
target_compile_options(sg_board PRIVATE -Wall -Wextra -Werror -Wshadow)
target_link_libraries(sg_board PUBLIC sg_core sg_hub sg_ui sg_setup_form CURL::libcurl Threads::Threads)

add_executable(store_test tests/store_test.c)
target_link_libraries(store_test sg_board)
target_compile_options(store_test PRIVATE -Wall -Wextra -Werror -Wshadow)

add_library(sg_setup_form STATIC src/setup_form.c)
target_include_directories(sg_setup_form PUBLIC src)
target_compile_options(sg_setup_form PRIVATE -Wall -Wextra -Werror -Wshadow)
add_executable(setup_form_test tests/setup_form_test.c)
target_link_libraries(setup_form_test sg_setup_form)
target_compile_options(setup_form_test PRIVATE -Wall -Wextra -Werror -Wshadow)

add_executable(status_view_test tests/status_view_test.c)
target_link_libraries(status_view_test sg_ui)
target_compile_options(status_view_test PRIVATE -Wall -Wextra -Werror -Wshadow)

# A view left for every other screen and entered again, many times: LVGL logs nothing at error level.
add_executable(view_leave_test tests/view_leave_test.c)
target_link_libraries(view_leave_test sg_ui)
target_compile_options(view_leave_test PRIVATE -Wall -Wextra -Werror -Wshadow)

# On a round display a line that grows after it was fitted is fitted again, and the screen keeps its largest letters.
# It includes ui.c itself to reach round_fit, so it takes the rest of the screens' layer but not ui.c.
add_executable(round_fit_test tests/round_fit_test.c ${SG_LVGL_LAYER}/src/view_draw.c src/backend_headless.c ${SG_FONT_C} ${SG_DISPLAY_FONT_C}
  ${ROOT}/boards/common/sg_strings.c ${ROOT}/boards/common/sg_status_view.c)
target_include_directories(round_fit_test PRIVATE ${SG_LVGL_LAYER}/src src ${ROOT}/boards/common)
target_link_libraries(round_fit_test sg_core lvgl)
target_compile_options(round_fit_test PRIVATE -Wall -Wextra -Werror -Wshadow)

add_executable(press_test tests/press_test.c)
target_link_libraries(press_test sg_board)
target_compile_options(press_test PRIVATE -Wall -Wextra -Werror -Wshadow)

add_executable(net_address_test tests/net_address_test.c)
target_link_libraries(net_address_test sg_board)
target_compile_options(net_address_test PRIVATE -Wall -Wextra -Werror -Wshadow)

add_executable(config_test tests/config_test.c)
target_link_libraries(config_test sg_board)
target_compile_options(config_test PRIVATE -Wall -Wextra -Werror -Wshadow)

# Which of the display's two buffers is on the screen (backend_drm.c), without a screen.
add_executable(display_flip_test tests/display_flip_test.c src/display_flip.c)
target_include_directories(display_flip_test PRIVATE src)
target_compile_options(display_flip_test PRIVATE -Wall -Wextra -Werror -Wshadow)

# The updater's decisions and its files (spec/update.md, sections 4 to 9): no LVGL, no display.
add_library(sg_update_flow STATIC src/update_flow.c src/update_state.c src/update_slots.c)
target_include_directories(sg_update_flow PUBLIC src)
target_link_libraries(sg_update_flow PUBLIC sg_core)
target_compile_options(sg_update_flow PRIVATE -Wall -Wextra -Werror -Wshadow)
add_executable(update_flow_test tests/update_flow_test.c)
target_link_libraries(update_flow_test sg_update_flow)
target_compile_options(update_flow_test PRIVATE -Wall -Wextra -Werror -Wshadow)
add_executable(update_state_test tests/update_state_test.c)
target_link_libraries(update_state_test sg_update_flow)
target_compile_options(update_state_test PRIVATE -Wall -Wextra -Werror -Wshadow)
add_executable(update_slots_test tests/update_slots_test.c)
target_link_libraries(update_slots_test sg_update_flow)
target_compile_options(update_slots_test PRIVATE -Wall -Wextra -Werror -Wshadow)

# The two release public keys the updater embeds (spec/update.md section 11), decoded from their text at build time;
# text that is not canonical, a key of small order or a mixed set stops the build (cmake/release-keys.cmake). There is
# no default: the file is named on every build that makes the updater, -DSG_RELEASE_KEYS=<file> (the published test
# pair is release-keys/test.keys). Without it the updater's targets stop with that message; the display builds as before.
set(SG_RELEASE_KEYS "" CACHE FILEPATH "release public keys, one `<id> ed25519:<base64url>` per line; required for sg-update")
set(SG_UPDATE_SRC src/update_main.c src/config.c ${SG_LVGL_LAYER}/src/press.c ${ROOT}/boards/common/sg_strings.c)
find_package(PkgConfig QUIET)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND PkgConfig_FOUND)
  pkg_check_modules(SYSTEMD IMPORTED_TARGET libsystemd)
endif()
if(SG_RELEASE_KEYS)
  set(SG_RELEASE_KEYS_H ${CMAKE_CURRENT_BINARY_DIR}/release-keys/sg_release_keys.h)
  add_custom_command(OUTPUT ${SG_RELEASE_KEYS_H}
    COMMAND ${CMAKE_COMMAND} -DIN=${SG_RELEASE_KEYS} -DOUT=${SG_RELEASE_KEYS_H} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/release-keys.cmake
    DEPENDS ${SG_RELEASE_KEYS} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/release-keys.cmake ${ROOT}/spec/vectors/update.json VERBATIM)
  add_custom_target(sg_release_keys DEPENDS ${SG_RELEASE_KEYS_H})
  # The updater with a stand-in for RAUC, for tests/update_app_test.py only: never installed.
  add_executable(sg-update-standin ${SG_UPDATE_SRC} tests/update_standin.c)
  add_dependencies(sg-update-standin sg_release_keys)
  target_include_directories(sg-update-standin PRIVATE src ${SG_LVGL_LAYER}/src ${ROOT}/boards/common ${CMAKE_CURRENT_BINARY_DIR}/release-keys)
  target_compile_definitions(sg-update-standin PRIVATE SG_UPDATE_STANDIN)
  target_link_libraries(sg-update-standin sg_update_flow sg_hub)
  target_compile_options(sg-update-standin PRIVATE -Wall -Wextra -Werror -Wshadow)
  # The updater itself: Linux, RAUC over D-Bus (sd-bus), built when libsystemd's headers are there (libsystemd-dev). A
  # build that must have it names the target: `--target sg-update` then fails loudly without them.
  if(SYSTEMD_FOUND)
    add_executable(sg-update ${SG_UPDATE_SRC} src/update_rauc.c)
    add_dependencies(sg-update sg_release_keys)
    target_include_directories(sg-update PRIVATE src ${SG_LVGL_LAYER}/src ${ROOT}/boards/common ${CMAKE_CURRENT_BINARY_DIR}/release-keys)
    target_link_libraries(sg-update sg_update_flow sg_hub PkgConfig::SYSTEMD)
    target_compile_options(sg-update PRIVATE -Wall -Wextra -Werror -Wshadow)
    target_compile_definitions(sg-update PRIVATE _GNU_SOURCE)
    # The RAUC binding driven by hand, for the QEMU test of the image layer (images/qemu-test): never installed.
    add_executable(rauc_probe tests/rauc_probe.c src/update_rauc.c)
    target_include_directories(rauc_probe PRIVATE src)
    target_link_libraries(rauc_probe sg_update_flow PkgConfig::SYSTEMD)
    target_compile_options(rauc_probe PRIVATE -Wall -Wextra -Werror -Wshadow)
  endif()
else()
  message(STATUS "sg-update: no release keys named (-DSG_RELEASE_KEYS=<file>); the updater is not built")
  foreach(target sg-update sg-update-standin)
    add_custom_target(${target}
      COMMAND ${CMAKE_COMMAND} -E echo "${target}: name the release keys with -DSG_RELEASE_KEYS=<file> (there is no default)"
      COMMAND ${CMAKE_COMMAND} -E false)
  endforeach()
endif()

# For the tests only, not installed: the hub requests timed on their own (tests/silent_lookup_test.py).
add_executable(hub_probe tests/hub_probe.c)
target_link_libraries(hub_probe sg_board)
target_compile_options(hub_probe PRIVATE -Wall -Wextra -Werror -Wshadow)

add_executable(sg-display-headless src/main_headless.c)
target_link_libraries(sg-display-headless sg_board)
target_compile_options(sg-display-headless PRIVATE -Wall -Wextra -Werror -Wshadow)

if(SG_BACKEND STREQUAL "sdl")
  find_package(SDL2 REQUIRED)
  # LVGL's SDL driver includes <SDL2/SDL.h>: the directory above SDL's own.
  get_target_property(SG_SDL_INC SDL2::SDL2 INTERFACE_INCLUDE_DIRECTORIES)
  foreach(dir ${SG_SDL_INC})
    target_include_directories(lvgl PUBLIC ${dir} ${dir}/..)
  endforeach()
  target_link_libraries(lvgl PUBLIC SDL2::SDL2)
  add_executable(sg-display-sdl src/main_sdl.c)
  target_link_libraries(sg-display-sdl sg_board SDL2::SDL2)
  target_compile_options(sg-display-sdl PRIVATE -Wall -Wextra -Werror -Wshadow)
endif()

if(SG_BACKEND STREQUAL "drm")
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
  pkg_check_modules(ALSA REQUIRED IMPORTED_TARGET alsa)
  add_executable(sg-display src/main_drm.c src/backend_drm.c src/display_flip.c src/input_evdev.c src/tone_alsa.c)
  target_link_libraries(sg-display sg_board PkgConfig::DRM PkgConfig::ALSA m)
  target_compile_options(sg-display PRIVATE -Wall -Wextra -Werror -Wshadow)
endif()

# The command that puts a card on this machine's display.
add_executable(sg-card src/card_cli.c)
target_link_libraries(sg-card sg_core Threads::Threads)
target_compile_options(sg-card PRIVATE -Wall -Wextra -Werror -Wshadow)
# For the tests only, not installed: says whether the device would take a card body (tests/card_cli_test.sh).
add_executable(card_check tests/card_check.c)
target_link_libraries(card_check sg_core)
target_compile_options(card_check PRIVATE -Wall -Wextra -Werror -Wshadow)
# The card service: Linux only (it asks the kernel who connected).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(sg-setup src/setup_daemon.c)
  target_link_libraries(sg-setup sg_setup_form)
  target_compile_options(sg-setup PRIVATE -Wall -Wextra -Werror -Wshadow)
  target_compile_definitions(sg-setup PRIVATE _GNU_SOURCE)
  add_executable(sg-cards src/cards_daemon.c src/cards_net.c)
  target_link_libraries(sg-cards sg_core)
  target_compile_options(sg-cards PRIVATE -Wall -Wextra -Werror -Wshadow)
  target_compile_definitions(sg-cards PRIVATE _GNU_SOURCE)
  # For the tests only, not installed: every fsync of a directory fails (tests/cards_state_test.py).
  add_library(fail_dirsync SHARED tests/fail_dirsync.c)
  target_link_libraries(fail_dirsync ${CMAKE_DL_LIBS})
endif()
