/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Where the face's dots go: see face_layout.h. No floating point and no memory of its own. */
#include "face_layout.h"

#include <stddef.h>

/* `v` thousandths of `size` pixels, rounded half away from zero, held within `limit`. */
static int pixels(int v, int size, int limit) {
  long p = (long)v * size;
  p = p >= 0 ? (p + 500) / 1000 : -((-p + 500) / 1000);
  if (p > limit) return limit;
  if (p < -limit) return -limit;
  return (int)p;
}

void sg_band_shift(const sg_face *f, int *px, int *py) {
  *px = f ? pixels(f->dx, SG_BAND_EYE_W, SG_BAND_SHIFT_X) : 0;
  *py = f ? pixels(f->dy, SG_BAND_EYE_H, SG_BAND_SHIFT_Y) : 0;
}

/* Hands on the part of a rectangle that is on the screen, if any. */
static void put(sg_band_rect_fn emit, void *ctx, int x, int y, int w, int h, int lit) {
  if (x < 0) { w += x; x = 0; }
  if (y < 0) { h += y; y = 0; }
  if (x + w > SG_BAND_SCREEN_W) w = SG_BAND_SCREEN_W - x;
  if (y + h > SG_BAND_SCREEN_H) h = SG_BAND_SCREEN_H - y;
  if (w > 0 && h > 0) emit(ctx, x, y, w, h, lit);
}

/*
 * Row by row, left to right: the background above the eyes, then for each row of dots the dots and what lies between
 * them, then the row of background under it, then the background below the eyes. Each pixel is painted once, so the
 * band changes from one frame to the next without being cleared in between.
 */
void sg_band_paint(const sg_face *f, int top, sg_band_rect_fn emit, void *ctx) {
  const int left = SG_BAND_X, right = SG_BAND_X + SG_BAND_W, bottom = top + SG_BAND_H;
  const int gap = SG_BAND_PITCH - SG_BAND_DOT;
  int px, py, eye_x[2], eye_y, row;
  if (!f || !emit) return;
  sg_band_shift(f, &px, &py);
  eye_x[0] = left + SG_BAND_SHIFT_X + px;
  eye_x[1] = eye_x[0] + SG_BAND_EYE_W + SG_BAND_EYE_GAP;
  eye_y = top + SG_BAND_SHIFT_Y + py;
  put(emit, ctx, left, top, SG_BAND_W, eye_y - top, 0);
  for (row = 0; row < SG_FACE_H; row++) {
    const int y = eye_y + row * SG_BAND_PITCH;
    int cursor = left, eye, col;
    for (eye = 0; eye < 2; eye++)
      for (col = 0; col < SG_FACE_W; col++) {
        const int x = eye_x[eye] + col * SG_BAND_PITCH;
        if (!((f->rows[eye][row] >> col) & 1u)) continue;
        if (x > cursor) put(emit, ctx, cursor, y, x - cursor, SG_BAND_DOT, 0);
        put(emit, ctx, x, y, SG_BAND_DOT, SG_BAND_DOT, 1);
        cursor = x + SG_BAND_DOT;
      }
    if (cursor < right) put(emit, ctx, cursor, y, right - cursor, SG_BAND_DOT, 0);
    if (row + 1 < SG_FACE_H) put(emit, ctx, left, y + SG_BAND_DOT, SG_BAND_W, gap, 0);
  }
  put(emit, ctx, left, eye_y + SG_BAND_EYE_H, SG_BAND_W, bottom - (eye_y + SG_BAND_EYE_H), 0);
}
