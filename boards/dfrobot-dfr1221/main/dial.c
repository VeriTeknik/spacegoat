/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The round screen's ground and its boot screen.
 *
 * Both follow Maylo Quota Dial's boot splash (github.com/ugurozer84/maylo-quota-dial, MayloQuotaDial/BootSplash.h,
 * with Dial::arc, Dial::mix and Dial::c565 from MayloQuotaDial/Dial.h and radialBackground from
 * MayloQuotaDial/MayloQuotaDial.ino, at commit 3a343806e9a5f0f25efc2dac14e2f3312fd32a8b): the gradient's palette by
 * radius, its colours, the two arcs (their centre, radius, angles, weight and colours) and the 950 ms the splash
 * stands. The drawing is written again here in C, on an image LVGL puts on its bottom layer; the splash's
 * "MAYLO / QUOTA DIAL" became "SpaceGoat" and the version, in the screens' own display face; and under the screens the
 * arcs are dimmed (ARC_SHADE_SCREENS), with Maylo's own `shade`. Its notice:
 *
 *   MIT License
 *
 *   Copyright (c) 2026 Maylo Quota Dial contributors
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy
 *   of this software and associated documentation files (the "Software"), to deal
 *   in the Software without restriction, including without limitation the rights
 *   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *   copies of the Software, and to permit persons to whom the Software is
 *   furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all
 *   copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 *   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 *   SOFTWARE.
 */
#include "dial.h"

#include <math.h>
#include <stdint.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "panel.h"
#include "ui.h"

static const char *TAG = "sg_dial";

#define SIDE SG_PANEL_SIDE
#define MID (SIDE / 2)
#define PI_F 3.14159265f

/* The gradient's two ends. Maylo's splash calls radialBackground(0x061017, 0x19343c), whose palette (below) puts its
 * second colour, the lighter one, at the centre; the build plan asks for the darker one at the centre, which keeps the
 * screens' white text on the darkest ground and the views' black rectangle less of a patch. The plan's order is kept;
 * Maylo's is these two values swapped. */
#define GROUND_CENTRE 0x061017u
#define GROUND_EDGE 0x19343cu
/* The arcs: radius 135, a dot of radius 2 at every step, from one colour to the other. */
#define ARC_RADIUS 135
#define ARC_WEIGHT 2
#define ARC_DIM 0x3b9ca8u
#define ARC_BRIGHT 0x67dec2u
/* How much of their colour the arcs keep (Maylo's `shade`): whole on the boot screen, which has two short lines in the
 * middle; under the screens, whose lines run from one side of the circle to the other and cross the arcs, so little
 * that white text over them stays as readable as over the ground. */
#define ARC_SHADE_BOOT 1.0f
#define ARC_SHADE_SCREENS 0.4f
/* The boot screen's two lines (Maylo's "MAYLO" and "QUOTA DIAL" colours). */
#define BOOT_TITLE 0xe7faf7u
#define BOOT_LINE 0x7ab2b2u
#define BOOT_TITLE_PX 46

/* Maylo's Dial::mix: each channel from a to b by t, cut to 0..1, truncated. */
static uint32_t mix(uint32_t a, uint32_t b, float t) {
  int r = (int)((a >> 16) & 255), g = (int)((a >> 8) & 255), h = (int)(a & 255);
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  r += (int)((float)((int)((b >> 16) & 255) - r) * t);
  g += (int)((float)((int)((b >> 8) & 255) - g) * t);
  h += (int)((float)((int)(b & 255) - h) * t);
  return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)h;
}

/* Maylo's Dial::c565, which is LVGL's RGB565 too. */
static uint16_t c565(uint32_t c) { return (uint16_t)(((c >> 8) & 0xF800u) | ((c >> 5) & 0x07E0u) | ((c >> 3) & 31u)); }

/* A filled disc of radius w, cut to the image. */
static void dot(uint16_t *px, int x, int y, int w, uint16_t color) {
  int dx, dy;
  for (dy = -w; dy <= w; dy++)
    for (dx = -w; dx <= w; dx++)
      if (dx * dx + dy * dy <= w * w && x + dx >= 0 && x + dx < SIDE && y + dy >= 0 && y + dy < SIDE)
        px[(y + dy) * SIDE + x + dx] = color;
}

/* Maylo's Dial::arc: from angle `from`, `width` radians clockwise (y grows downwards), a dot at every step of about
 * 1.2 pixels, its colour from a to b along the way, `shade` of it (1: all, 0: black). */
static void arc(uint16_t *px, int x, int y, int r, float from, float width, int weight, uint32_t a, uint32_t b,
                float shade) {
  int steps = (int)ceilf(width * (float)r / 1.20f), i;
  float step, step_c, step_s, c = cosf(from), s = sinf(from);
  if (width <= 0) return;
  if (steps < 1) steps = 1;
  step = width / (float)steps;
  step_c = cosf(step);
  step_s = sinf(step);
  for (i = 0; i <= steps; i++) {
    float t = (float)i / (float)steps, next_c;
    dot(px, x + (int)lroundf(c * (float)r), y + (int)lroundf(s * (float)r), weight, c565(mix(0, mix(a, b, t), shade)));
    next_c = c * step_c - s * step_s;
    s = s * step_c + c * step_s;
    c = next_c;
  }
}

/* Maylo's radialBackground: a palette by whole radius, the centre's colour at 0 and the edge's at 178; past 178 black
 * (the glass ends at 180). */
static void ground(uint16_t *px) {
  uint16_t pal[256] = {0};
  int r, x, y;
  for (r = 0; r <= 178; r++) pal[r] = c565(mix(GROUND_EDGE, GROUND_CENTRE, (float)(180 - r) / 190.0f));
  for (y = 0; y < SIDE; y++)
    for (x = 0; x < SIDE; x++) {
      int dx = x - MID, dy = y - MID;
      float d = sqrtf((float)(dx * dx + dy * dy));
      px[y * SIDE + x] = pal[d <= 178.0f ? (unsigned)d : 255u];
    }
}

/* The ground's pixels, the image they are and the object that shows it; NULL when there was no PSRAM for them. */
static uint16_t *px;
static lv_image_dsc_t image;
static lv_obj_t *shown;

/* Both arcs, over the ground; drawn again in place, they cover exactly the pixels they covered before. */
static void arcs(float shade) {
  arc(px, MID, MID, ARC_RADIUS, -PI_F * 0.4f, PI_F * 0.8f, ARC_WEIGHT, ARC_DIM, ARC_BRIGHT, shade);
  arc(px, MID, MID, ARC_RADIUS, PI_F * 0.6f, PI_F * 0.8f, ARC_WEIGHT, ARC_BRIGHT, ARC_DIM, shade);
}

/* The arcs at `shade`, on the glass from the next frame. LVGL's image caches are off (lv_conf.h leaves them at 0), so
 * the image's pixels are read where they are, every frame; with a cache on, a changed image would have to be dropped
 * from it. */
static void reshade(float shade) {
  if (!px) return;
  arcs(shade);
  lv_obj_invalidate(shown);
}

void sg_dial_views(int on) {
  static int views;
  on = on ? 1 : 0;
  if (!px || on == views) return;
  views = on;
  /* The ground again, whole: the arcs were drawn into it. */
  ground(px);
  if (!on) arcs(ARC_SHADE_SCREENS);
  lv_obj_invalidate(shown);
}

void sg_dial_backdrop(lv_display_t *disp) {
  px = heap_caps_malloc(SIDE * SIDE * sizeof *px, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!px) {
    ESP_LOGE(TAG, "no PSRAM for the ground (%u bytes): it stays plain", (unsigned)(SIDE * SIDE * sizeof *px));
    return;
  }
  ground(px);
  /* As the screens will have them; the boot screen brightens them for its own time. */
  arcs(ARC_SHADE_SCREENS);
  image.header.magic = LV_IMAGE_HEADER_MAGIC;
  image.header.cf = LV_COLOR_FORMAT_RGB565;
  image.header.w = SIDE;
  image.header.h = SIDE;
  image.header.stride = SIDE * sizeof *px;
  image.data_size = SIDE * SIDE * sizeof *px;
  image.data = (const uint8_t *)px;
  /* Over the plain ground app_main gave the layer, which shows wherever the image is not. Never freed: it stands for
   * as long as the program runs. */
  shown = lv_image_create(lv_display_get_layer_bottom(disp));
  lv_obj_set_clickable(shown, false);
  lv_obj_set_pos(shown, 0, 0);
  lv_image_set_src(shown, &image);
}

void sg_dial_boot(lv_display_t *disp, uint32_t ms) {
  lv_obj_t *top = lv_display_get_layer_top(disp), *title, *line;
  const lv_font_t *small = sg_ui_font(0, SG_UI_FONT_SMALL);
  lv_font_t *face = lv_tiny_ttf_create_data(sg_display_ttf, sg_display_ttf_len, BOOT_TITLE_PX * SIDE / 360);
  int64_t until;
  reshade(ARC_SHADE_BOOT);
  /* A face that cannot be made (no memory): the screens' own title size, which already exists. */
  if (face) face->fallback = sg_ui_font(0, SG_UI_FONT_TITLE);
  title = lv_label_create(top);
  lv_label_set_text(title, "SpaceGoat");
  lv_obj_set_style_text_font(title, face ? face : sg_ui_display_font(0, SG_UI_FONT_TITLE), 0);
  lv_obj_set_style_text_color(title, lv_color_hex(BOOT_TITLE), 0);
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -18 * SIDE / 360);
  line = lv_label_create(top);
  lv_label_set_text(line, esp_app_get_description()->version);
  lv_obj_set_style_text_font(line, small, 0);
  lv_obj_set_style_text_color(line, lv_color_hex(BOOT_LINE), 0);
  lv_obj_align_to(line, title, LV_ALIGN_OUT_BOTTOM_MID, 0, 8 * SIDE / 360);
  lv_refr_now(disp);
  until = esp_timer_get_time() + (int64_t)ms * 1000;
  while (esp_timer_get_time() < until) {
    lv_timer_handler();
    vTaskDelay(pdMS_TO_TICKS(20));
  }
  lv_obj_delete(line);
  lv_obj_delete(title);
  if (face) lv_tiny_ttf_destroy(face);
  reshade(ARC_SHADE_SCREENS);
}
