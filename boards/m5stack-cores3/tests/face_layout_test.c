/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of where the face is drawn (../esp-common/sg_esp/face_layout.c), over every face the core makes in a
 * minute of 10 ms steps: nothing lands off the screen or outside the band, every pixel of the band is painted exactly
 * once, every lit dot is drawn whole, the two eyes never meet, and the band and the texts of the status screen do not
 * overlap.
 * Build: see the CI job, or
 *   cc -I main -I ../esp-common/sg_esp -I ../../core/include tests/face_layout_test.c \
 *      ../esp-common/sg_esp/face_layout.c ../../core/src/sg_face.c \
 *      main/third_party/u8g2_fonts/sg_fonts.c -lm -o /tmp/flt && /tmp/flt
 */
#include <stdio.h>
#include <string.h>

#include "face_layout.h"
#include "third_party/u8g2_fonts/sg_fonts.h"

static int failures, checks;

#define CHECK(cond, ...)                 \
  do {                                   \
    checks++;                            \
    if (!(cond)) {                       \
      if (failures < 20) {               \
        printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__);             \
        printf("\n");                    \
      }                                  \
      failures++;                        \
    }                                    \
  } while (0)

/* What one paint drew. */
typedef struct {
  unsigned char painted[SG_BAND_SCREEN_H][SG_BAND_SCREEN_W]; /* times each pixel was painted */
  unsigned char lit[SG_BAND_SCREEN_H][SG_BAND_SCREEN_W];
  int rects, bad, empty;
  int eye_x0[2], eye_x1[2]; /* the lit columns of each eye: the left eye's are left of the screen's middle */
} canvas;

static void emit(void *ctx, int x, int y, int w, int h, int lit) {
  canvas *c = ctx;
  c->rects++;
  if (w <= 0 || h <= 0) { c->empty++; return; }
  if (x < 0 || y < 0 || x + w > SG_BAND_SCREEN_W || y + h > SG_BAND_SCREEN_H) { c->bad++; return; }
  for (int yy = y; yy < y + h; yy++)
    for (int xx = x; xx < x + w; xx++) {
      c->painted[yy][xx]++;
      c->lit[yy][xx] = (unsigned char)lit;
    }
}

static int lit_dots(const sg_face *f) {
  int n = 0;
  for (int e = 0; e < 2; e++)
    for (int y = 0; y < SG_FACE_H; y++)
      for (int x = 0; x < SG_FACE_W; x++) n += (f->rows[e][y] >> x) & 1;
  return n;
}

static canvas cv;

/* One face painted at `top`; `what` names it in a failure. */
static void check_paint(const sg_face *f, int top, const char *what) {
  int px, py, outside = 0, twice = 0, missed = 0, lit = 0;
  int left_max = -1, right_min = SG_BAND_SCREEN_W;
  memset(&cv, 0, sizeof cv);
  sg_band_paint(f, top, emit, &cv);
  sg_band_shift(f, &px, &py);
  CHECK(px >= -SG_BAND_SHIFT_X && px <= SG_BAND_SHIFT_X && py >= -SG_BAND_SHIFT_Y && py <= SG_BAND_SHIFT_Y,
        "%s: shift %d,%d beyond the band", what, px, py);
  CHECK(cv.bad == 0 && cv.empty == 0, "%s: %d rectangles off the screen, %d empty", what, cv.bad, cv.empty);
  for (int y = 0; y < SG_BAND_SCREEN_H; y++)
    for (int x = 0; x < SG_BAND_SCREEN_W; x++) {
      int in = x >= SG_BAND_X && x < SG_BAND_X + SG_BAND_W && y >= top && y < top + SG_BAND_H;
      if (!in && cv.painted[y][x]) outside++;
      if (in && cv.painted[y][x] > 1) twice++;
      if (in && cv.painted[y][x] == 0) missed++;
      if (cv.painted[y][x] && cv.lit[y][x]) {
        lit++;
        if (x < SG_BAND_SCREEN_W / 2) { if (x > left_max) left_max = x; }
        else if (x < right_min) right_min = x;
      }
    }
  CHECK(outside == 0, "%s: %d pixels painted outside the band", what, outside);
  CHECK(twice == 0, "%s: %d pixels painted more than once", what, twice);
  CHECK(missed == 0, "%s: %d pixels of the band not painted", what, missed);
  CHECK(lit == lit_dots(f) * SG_BAND_DOT * SG_BAND_DOT, "%s: %d lit pixels for %d dots", what, lit, lit_dots(f));
  /* The eyes stay on their own sides of the screen, the gap between them never closing to less than its own width
   * less what the eyes' look takes from neither side (both eyes move together). */
  if (lit) CHECK(right_min - left_max > SG_BAND_EYE_GAP - 1, "%s: the eyes are %d pixels apart", what, right_min - left_max - 1);
}

int main(void) {
  static const sg_tone tones[] = {SG_TONE_NONE, SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL, SG_TONE_LOCAL};
  static const int tops[] = {6, 24}; /* the screen's top margin, and under the development banner */
  sg_face f;
  char what[160];
  int shift_x_max = 0, shift_y_max = 0, frames = 0, rects_max = 0;
  int dots_max[sizeof tones / sizeof tones[0]][2] = {{0}}; /* the most dots a face of each tone lit, open or closed */

  /* The layout: the band fits the screen, and the status screen's parts follow each other without overlapping. */
  CHECK(SG_BAND_EYE_W == 95 && SG_BAND_EYE_H == 71, "eye %dx%d", SG_BAND_EYE_W, SG_BAND_EYE_H);
  CHECK(SG_BAND_EYE_W * 3 >= SG_BAND_SCREEN_W * 85 / 100 && SG_BAND_EYE_W * 3 <= SG_BAND_SCREEN_W,
        "an eye is not about a third of the screen: %d", SG_BAND_EYE_W);
  CHECK(SG_BAND_X >= SG_FRAME_W && SG_BAND_X + SG_BAND_W <= SG_BAND_SCREEN_W - SG_FRAME_W, "the band meets the alert frame");
  /* The cells are the fonts' own: a u8g2 font says its bounding box height in byte 10. */
  CHECK(sg_font_helvR10_te[10] == SG_CELL_SMALL, "small cell %d", sg_font_helvR10_te[10]);
  CHECK(sg_font_helvB18_te[10] == SG_CELL_LARGE, "large cell %d", sg_font_helvB18_te[10]);
  CHECK(SG_ROW_COMPANY + SG_CELL_SMALL <= SG_ROW_BAND, "the company line runs into the face");
  CHECK(SG_ROW_BAND + SG_BAND_H <= SG_ROW_EYEBROW, "the face runs into the eyebrow");
  CHECK(SG_ROW_EYEBROW + SG_CELL_SMALL <= SG_ROW_LINE, "the eyebrow runs into the line");
  CHECK(SG_ROW_LINE + SG_CELL_LARGE <= SG_ROW_ITEMS, "the line in the large font runs into the items");
  CHECK(SG_ROW_LINE + SG_LINE_STEP + SG_CELL_SMALL <= SG_ROW_ITEMS, "two lines in the small font run into the items");
  for (unsigned k = 0; k < sizeof tops / sizeof tops[0]; k++) {
    CHECK(tops[k] + SG_ROW_ITEMS + SG_ITEM_STEP + SG_CELL_SMALL <= SG_BAND_SCREEN_H - SG_FRAME_W,
          "top %d: the items run into the alert frame", tops[k]);
    CHECK(tops[k] + SG_ROW_OFFLINE_BAND + SG_BAND_H <= tops[k] + SG_ROW_OFFLINE_TITLE, "the closed eyes run into the title");
  }

  /* Every face of a minute, in 10 ms steps, at both margins. */
  for (unsigned k = 0; k < sizeof tops / sizeof tops[0]; k++)
    for (unsigned ti = 0; ti < sizeof tones / sizeof tones[0]; ti++)
      for (int reachable = 0; reachable <= 1; reachable++)
        for (int step = 0; step <= 6000; step++) {
          int px, py;
          sg_view_source source = tones[ti] == SG_TONE_LOCAL ? SG_VIEW_LOCAL : SG_VIEW_SERVICE;
          sg_face_dots(source, tones[ti], reachable, (float)step * 0.01f, &f);
          snprintf(what, sizeof what, "top %d tone %d reachable %d t %d.%02d", tops[k], (int)tones[ti], reachable, step / 100, step % 100);
          check_paint(&f, tops[k] + SG_ROW_BAND, what);
          if (lit_dots(&f) > dots_max[ti][reachable]) dots_max[ti][reachable] = lit_dots(&f);
          if (cv.rects > rects_max) rects_max = cv.rects;
          sg_band_shift(&f, &px, &py);
          if (px < 0) px = -px;
          if (py < 0) py = -py;
          if (px > shift_x_max) shift_x_max = px;
          if (py > shift_y_max) shift_y_max = py;
          frames++;
        }
  /* The faces painted are faces: every tone, open and closed, lights dots in the minute, so the checks of the lit
   * pixels and of the gap between the eyes above were made on eyes and not on an empty band. */
  for (unsigned ti = 0; ti < sizeof tones / sizeof tones[0]; ti++)
    for (int reachable = 0; reachable <= 1; reachable++)
      CHECK(dots_max[ti][reachable] >= 2, "tone %d reachable %d: the face lit %d dots", (int)tones[ti], reachable, dots_max[ti][reachable]);
  /* The core's own movement fits without being held: a held offset would be a face that stops at an edge. */
  CHECK(shift_x_max < SG_BAND_SHIFT_X && shift_y_max < SG_BAND_SHIFT_Y, "the core moved the eyes %d,%d pixels", shift_x_max, shift_y_max);
  CHECK(shift_x_max > 0 && shift_y_max > 0, "the eyes never moved: %d,%d", shift_x_max, shift_y_max);

  /* An offset beyond anything the core makes is held at the band's edge, and a band partly off the screen is cut. */
  memset(&f, 0, sizeof f);
  for (int e = 0; e < 2; e++)
    for (int y = 0; y < SG_FACE_H; y++) f.rows[e][y] = 0xFFFF;
  {
    static const int16_t far[][2] = {{32767, 32767}, {-32768, -32768}, {32767, -32768}, {-32768, 32767}, {0, 0}};
    for (unsigned i = 0; i < sizeof far / sizeof far[0]; i++) {
      f.dx = far[i][0];
      f.dy = far[i][1];
      snprintf(what, sizeof what, "every dot lit, offset %d,%d", f.dx, f.dy);
      check_paint(&f, 6 + SG_ROW_BAND, what);
    }
    memset(&cv, 0, sizeof cv);
    sg_band_paint(&f, SG_BAND_SCREEN_H - 20, emit, &cv);
    CHECK(cv.bad == 0 && cv.empty == 0 && cv.rects > 0, "a band below the screen: %d off, %d empty", cv.bad, cv.empty);
    memset(&cv, 0, sizeof cv);
    sg_band_paint(&f, -40, emit, &cv);
    CHECK(cv.bad == 0 && cv.empty == 0 && cv.rects > 0, "a band above the screen: %d off, %d empty", cv.bad, cv.empty);
    memset(&cv, 0, sizeof cv);
    sg_band_paint(NULL, 30, emit, &cv);
    CHECK(cv.rects == 0, "no face: %d rectangles", cv.rects);
  }

  printf("%d frames, largest look %d,%d pixels, at most %d rectangles a frame; %d checks, %d failed\n", frames, shift_x_max,
         shift_y_max, rects_max, checks, failures);
  return failures != 0;
}
