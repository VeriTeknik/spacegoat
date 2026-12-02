/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The screens of the display device, drawn with LVGL from what the core's screen flow hands out. This layer decides
 * nothing: which screen, which buttons, which name and whether a status may be shown all come in sg_flow_view. */
#ifndef SG_UI_H
#define SG_UI_H
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "sg/core.h"
#include "sg_strings.h"

typedef struct {
  const sg_flow_view *view;
  const char *fingerprint;
  sg_lang lang;
  uint64_t wall_unix;  /* for "for how long"; read only on the status screen */
  int dev_mode;        /* a line that says stored secrets are not protected by hardware */
  int focus_secondary; /* which button has the focus; the primary one unless the person moved it */
} sg_ui_frame;

/* `ttf` must stay valid for as long as the display does. Returns 0, or -1 when the font cannot be used. */
int sg_ui_create(lv_display_t *disp, const void *ttf, size_t ttf_len);
/* Builds the screen again only when something on it changed. */
void sg_ui_draw(const sg_ui_frame *frame);
/* For tests: the name of the first thing on the screen that does not fit where it is; 0 when everything fits. */
int sg_ui_overflowing(char *where, size_t cap);
/* For a touch screen: 1 when the point is on the primary button, 2 on the secondary, 0 elsewhere. */
int sg_ui_button_at(int32_t x, int32_t y);

/* A display that draws into memory: `rgb` receives width*height*3 bytes after every lv_refr_now. */
lv_display_t *sg_backend_headless(int32_t width, int32_t height, uint8_t *rgb);
#endif
