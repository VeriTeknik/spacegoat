/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdlib.h>

#include "ui.h"

typedef struct { int32_t w, h; uint8_t *rgb; } target;

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  target *t = lv_display_get_user_data(disp);
  int32_t aw = area->x2 - area->x1 + 1;
  for (int32_t y = area->y1; y <= area->y2; y++) {
    for (int32_t x = area->x1; x <= area->x2; x++) {
      const uint8_t *s = px + 4 * ((y - area->y1) * aw + (x - area->x1));
      uint8_t *o = t->rgb + 3 * (y * t->w + x);
      o[0] = s[2];
      o[1] = s[1];
      o[2] = s[0];
    }
  }
  lv_display_flush_ready(disp);
}

lv_display_t *sg_backend_headless(int32_t width, int32_t height, uint8_t *rgb) {
  lv_display_t *disp;
  target *t;
  void *buf;
  if (width < 1 || height < 1 || width > SG_UI_SIDE_MAX || height > SG_UI_SIDE_MAX) return NULL;
  disp = lv_display_create(width, height);
  t = malloc(sizeof *t);
  buf = malloc((size_t)width * (size_t)height * 4u);
  if (!disp || !t || !buf) return NULL;
  t->w = width;
  t->h = height;
  t->rgb = rgb;
  lv_display_set_user_data(disp, t);
  lv_display_set_buffers(disp, buf, NULL, (uint32_t)(width * height * 4), LV_DISPLAY_RENDER_MODE_FULL);
  lv_display_set_flush_cb(disp, flush);
  return disp;
}
