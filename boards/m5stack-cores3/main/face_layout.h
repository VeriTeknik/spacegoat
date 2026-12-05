/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Where the face's dots go on this board's 320 x 240 screen (spec/device.md, "The face"). Pure and in plain C, so the
 * firmware and a host test (tests/face_layout_test.c) compile the same file.
 *
 * The face stands in a band across the screen: two eyes of 16 x 12 dots, a lit dot a 5-pixel square on a 6-pixel
 * pitch, so an eye is 95 x 71 pixels, a little under a third of the screen's width. The band leaves room on every side
 * for the furthest the eyes may look or tremble, so they never leave it and never meet each other.
 */
#ifndef SG_FACE_LAYOUT_H
#define SG_FACE_LAYOUT_H

#include "sg/core.h"

#define SG_BAND_SCREEN_W 320
#define SG_BAND_SCREEN_H 240
#define SG_BAND_PITCH 6 /* from one dot to the next */
#define SG_BAND_DOT 5   /* the side of a lit dot */
#define SG_BAND_EYE_W (SG_FACE_W * SG_BAND_PITCH - (SG_BAND_PITCH - SG_BAND_DOT)) /* 95 */
#define SG_BAND_EYE_H (SG_FACE_H * SG_BAND_PITCH - (SG_BAND_PITCH - SG_BAND_DOT)) /* 71 */
#define SG_BAND_EYE_GAP 40
/* The furthest the eyes stand off their place, in pixels. The core's look and tremble reach 14 and 3; an offset
 * beyond these is held at them. */
#define SG_BAND_SHIFT_X 20
#define SG_BAND_SHIFT_Y 4
#define SG_BAND_W (2 * SG_BAND_EYE_W + SG_BAND_EYE_GAP + 2 * SG_BAND_SHIFT_X) /* 270 */
#define SG_BAND_H (SG_BAND_EYE_H + 2 * SG_BAND_SHIFT_Y)                     /* 79 */
#define SG_BAND_X ((SG_BAND_SCREEN_W - SG_BAND_W) / 2)                      /* 25 */

/*
 * The status screen, in rows below its top margin (6, or 24 under the development banner). A text is placed by its
 * font's cell, which holds every glyph with its accents and tails: 22 rows for the small font, 36 for the large one.
 */
#define SG_CELL_SMALL 22
#define SG_CELL_LARGE 36
#define SG_ROW_COMPANY 0  /* the level's dot and the company's name */
#define SG_ROW_BAND 22    /* the face */
#define SG_ROW_EYEBROW 101
#define SG_ROW_LINE 123   /* one line of the large font, or one or two of the small one */
#define SG_LINE_STEP 18   /* from one line of the small font to the next when the sentence takes two */
#define SG_ROW_ITEMS 164  /* critical: the item in turn, and under it how many more */
#define SG_ITEM_STEP 20
/* The screen the hub cannot be read on keeps its title and texts where they were; the closed eyes stand above. */
#define SG_ROW_OFFLINE_BAND 16
#define SG_ROW_OFFLINE_TITLE 100
/* The alert frame's three rows at the bottom of the screen. */
#define SG_FRAME_W 3

#ifdef __cplusplus
extern "C" {
#endif

/* One rectangle of the band: `lit` 1 in the face's colour, 0 in the background's. Never empty, never off the screen. */
typedef void (*sg_band_rect_fn)(void *ctx, int x, int y, int w, int h, int lit);

/* The face's look in whole pixels: its offsets in thousandths of an eye, rounded, and held within the band. */
void sg_band_shift(const sg_face *f, int *px, int *py);

/*
 * Paints the band whose top row is `top`: every pixel of it exactly once, lit or background, so nothing is cleared
 * first and nothing flickers. The parts of the band off the screen are not painted.
 */
void sg_band_paint(const sg_face *f, int top, sg_band_rect_fn emit, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
