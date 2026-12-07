/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* LVGL as this board uses it: 32-bit colour, the C library's allocator, one thread, fonts from a TTF at run time. */
#ifndef LV_CONF_H
#define LV_CONF_H
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_USE_OS LV_OS_NONE
#define LV_USE_TINY_TTF 1
#define LV_USE_QRCODE 1 /* the setup network, for a phone to read */
#define LV_TINY_TTF_FILE_SUPPORT 0
#define LV_TINY_TTF_CACHE_GLYPH_CNT 256
#define LV_USE_LOG 1
#define LV_LOG_PRINTF 0 /* a callback writes to standard error */
/* That callback (src/lvgl_log.c), set by lv_init itself: nothing LVGL says is missed, lv_init's own lines included. */
#define LV_LOG_PRINT_CB sg_lvgl_log_print
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_FONT_MONTSERRAT_14 1
#ifdef SG_BACKEND_SDL
#define LV_USE_SDL 1
#define LV_SDL_INCLUDE_PATH <SDL2/SDL.h>
#define LV_SDL_RENDER_MODE LV_DISPLAY_RENDER_MODE_DIRECT
#define LV_SDL_BUF_COUNT 1
#define LV_SDL_FULLSCREEN 0
#define LV_SDL_DIRECT_EXIT 1 /* closing the window ends the program */
#endif
#endif
