# SPDX-License-Identifier: AGPL-3.0-or-later
# A fix to LVGL v9.6.0, the release pinned in CMakeLists.txt, made to its sources before they are built:
#   cmake -DLVGL=<LVGL source directory> [-DCHECK=1] -P lvgl-canvas-cache-drop.cmake
# lv_canvas_destructor (src/widgets/canvas/lv_canvas.c) drops `&canvas->draw_buf` from the image cache: the address of
# the pointer field, not the buffer. lv_image_src_get_type then reads the first byte of that field, the low byte of the
# pointer it holds, as an image's magic number, and for about one canvas address in sixteen logs
# "lv_image_src_get_type: image src ... invalid magic". Nothing else comes of it here: the image caches are off, so
# the lookup that follows finds nothing. With the fix the canvas drops only the buffer it owns.
# Not `lv_image_cache_drop(canvas->draw_buf)`: a QR code (lv_qrcode, a canvas) frees its own buffer in its destructor,
# which runs before the canvas's, and that would read freed memory every time a QR code is deleted.
# The text replaced must be there exactly once, or the fix already made: a new LVGL release stops the build here
# rather than go without it. With CHECK=1 nothing is written: a local checkout (-DSG_LVGL_DIR) must carry the fix.
cmake_minimum_required(VERSION 3.16)
set(file "${LVGL}/src/widgets/canvas/lv_canvas.c")
set(before "    lv_image_cache_drop(&canvas->draw_buf);\n")
set(after "    if(canvas->draw_buf == &canvas->static_buf) lv_image_cache_drop(&canvas->static_buf);\n")
if(NOT EXISTS "${file}")
  message(FATAL_ERROR "no ${file}: LVGL is not where it was said to be")
endif()
file(READ "${file}" text)

# How many times `piece` is in the text.
function(times piece out)
  string(LENGTH "${text}" whole)
  string(REPLACE "${piece}" "" rest "${text}")
  string(LENGTH "${rest}" left)
  string(LENGTH "${piece}" one)
  math(EXPR n "(${whole} - ${left}) / ${one}")
  set(${out} ${n} PARENT_SCOPE)
endfunction()
times("${before}" unfixed)
times("${after}" fixed)

if(unfixed EQUAL 0 AND fixed EQUAL 1)
  return()
endif()
if(CHECK)
  message(FATAL_ERROR "${LVGL} does not carry the canvas fix this board needs; make it with\n"
    "  cmake -DLVGL=${LVGL} -P ${CMAKE_CURRENT_LIST_FILE}")
endif()
if(NOT unfixed EQUAL 1 OR NOT fixed EQUAL 0)
  message(FATAL_ERROR "${file} is not the LVGL v9.6.0 this fix was written for")
endif()
string(REPLACE "${before}" "${after}" text "${text}")
file(WRITE "${file}" "${text}")
