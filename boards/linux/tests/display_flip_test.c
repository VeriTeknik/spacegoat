/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "display_flip.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

/*
 * A screen of W cells on one line, drawn as backend_drm.c draws it: LVGL changes cells of the drawing buffer, the
 * finished frame is copied into a screen buffer by what that buffer lacks, and the kernel shows one of the two.
 * `glass` is the buffer the kernel really shows, which the program learns only from flip events.
 */
#define W 8
static sg_flip f;
static sg_damage lack[2];
static int drawing[W], screen[2][W], glass, frames, wrote_glass_while_flipping;

static sg_rect cells(int x1, int x2) {
  sg_rect r = {(uint16_t)x1, 0, (uint16_t)x2, 1};
  return r;
}

static void start(void) {
  memset(drawing, 0, sizeof drawing);
  memset(screen, 0, sizeof screen);
  frames = wrote_glass_while_flipping = 0;
  glass = 1;
  sg_flip_init(&f, 1);
  sg_damage_all(&lack[0]);
  sg_damage_all(&lack[1]);
}

static void copy_into(int b) {
  int c, x;
  if (lack[b].all) {
    memcpy(screen[b], drawing, sizeof drawing);
  } else {
    for (c = 0; c < lack[b].count; c++)
      for (x = lack[b].r[c].x1; x < lack[b].r[c].x2; x++) screen[b][x] = drawing[x];
  }
  sg_damage_clear(&lack[b]);
}

/* A frame that changed cells x1..x2-1; `ok` is whether the kernel takes a flip. What flush() does with it. */
static sg_show finish(int x1, int x2, int ok) {
  sg_show show;
  int x, t;
  frames++;
  for (x = x1; x < x2; x++) drawing[x] = frames;
  sg_damage_add(&lack[0], cells(x1, x2));
  sg_damage_add(&lack[1], cells(x1, x2));
  show = sg_flip_frame(&f);
  t = sg_flip_target(&f);
  if (show == SG_SHOW_FLIP && t == glass) wrote_glass_while_flipping++;
  copy_into(t);
  if (show == SG_SHOW_FLIP) {
    show = sg_flip_asked(&f, t, ok);
    if (show == SG_SHOW_COPY) copy_into(sg_flip_target(&f));
  }
  return show;
}

/* The kernel shows `b` and says so. */
static void arrive(int b) {
  glass = b;
  if (sg_flip_arrived(&f, b)) copy_into(b);
}

static int glass_is_whole(void) { return memcmp(screen[glass], drawing, sizeof drawing) == 0; }

/* What sg_backend_drm_blank does: the screen buffers black (backend_drm.c), and the drawing state by sg_flip_blank. */
static void blank(void) {
  memset(screen, 0, sizeof screen);
  sg_flip_blank(lack, drawing, sizeof drawing);
}

/* No cell of the glass holds a frame drawn before frame `after`. */
static int nothing_from_before(int after) {
  int x;
  for (x = 0; x < W; x++)
    if (screen[glass][x] != 0 && screen[glass][x] < after) return 0;
  return 1;
}

int main(void) {
  sg_damage d;
  int i;

  /* The screen starts on buffer 1; the first frame goes into buffer 0, and nothing is waited for. */
  start();
  CHECK(f.shown == 1 && f.pending == -1 && !f.copying);
  CHECK(!sg_flip_must_wait(&f) && !sg_flip_outstanding(&f));
  CHECK(sg_flip_target(&f) == 0);

  /* A finished frame is copied into the buffer off the glass and flipped to; the next frame waits for the flip. */
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  CHECK(f.pending == 0 && f.shown == 1 && sg_flip_must_wait(&f) && sg_flip_outstanding(&f));
  arrive(0);
  CHECK(f.shown == 0 && f.pending == -1 && !sg_flip_must_wait(&f) && glass_is_whole());
  CHECK(sg_flip_target(&f) == 1);
  /* Small changes: each buffer gets what it lacks, also what changed while the other one was shown. */
  CHECK(finish(2, 3, 1) == SG_SHOW_FLIPPED);
  arrive(1);
  CHECK(glass_is_whole());
  CHECK(finish(5, 6, 1) == SG_SHOW_FLIPPED);
  arrive(0);
  CHECK(glass_is_whole()); /* buffer 0 missed cell 2 of the frame before; it was copied with cell 5 */
  for (i = 0; i < 20; i++) {
    CHECK(finish(i % W, i % W + 1, 1) == SG_SHOW_FLIPPED);
    arrive(f.pending);
    CHECK(glass_is_whole());
  }
  CHECK(!f.copying && wrote_glass_while_flipping == 0);

  /* A flip the kernel refuses ends flipping: the frame is copied onto the glass, and so is every frame after it. */
  start();
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  arrive(0);
  CHECK(finish(3, 4, 0) == SG_SHOW_COPY);
  CHECK(f.copying && f.shown == 0 && f.pending == -1 && !sg_flip_outstanding(&f));
  CHECK(sg_flip_target(&f) == 0 && glass_is_whole());
  CHECK(finish(1, 2, 1) == SG_SHOW_COPY && glass_is_whole());
  CHECK(!sg_flip_must_wait(&f));

  /* A flip still not seen when the next frame is finished: flipping ends there, nothing waits again, and the frame
   * goes onto the buffer believed on the glass. */
  start();
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  arrive(0);
  CHECK(finish(2, 4, 1) == SG_SHOW_FLIPPED);
  CHECK(f.pending == 1);
  CHECK(finish(6, 7, 1) == SG_SHOW_COPY);
  CHECK(f.copying && sg_flip_target(&f) == 0 && !sg_flip_must_wait(&f));
  CHECK(glass_is_whole()); /* the kernel still shows 0, which got the frame */
  /* The flip is still outstanding: the screen is not given back under it, also while copying. */
  CHECK(sg_flip_outstanding(&f));
  CHECK(finish(0, 1, 1) == SG_SHOW_COPY);
  /* The late flip arrives after all: buffer 1, which missed the frames copied onto 0, is brought up to date at once
   * and the glass is whole without waiting for the next frame. */
  arrive(1);
  CHECK(f.shown == 1 && f.pending == -1 && !sg_flip_outstanding(&f));
  CHECK(glass_is_whole());
  CHECK(finish(4, 5, 1) == SG_SHOW_COPY && sg_flip_target(&f) == 1 && glass_is_whole());
  /* A late flip naming the buffer already believed on the glass needs nothing. */
  CHECK(sg_flip_arrived(&f, 1) == 0);

  /* Seen in time (late, but before the next frame was finished): flipping goes on, nothing is copied at arrival. */
  start();
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  CHECK(sg_flip_arrived(&f, 0) == 0);
  glass = 0;
  CHECK(finish(1, 2, 1) == SG_SHOW_FLIPPED && !f.copying);

  /* A blank makes both screen buffers black, and the drawing buffer too: nothing drawn before it reaches the glass
   * again. The next frame brings what was drawn after it, over black. */
  start();
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  arrive(0);
  blank();
  CHECK(nothing_from_before(frames));
  CHECK(finish(2, 3, 1) == SG_SHOW_FLIPPED);
  arrive(1);
  CHECK(glass_is_whole());
  CHECK(nothing_from_before(frames)); /* only cell 2, drawn after the blank, is not black */
  CHECK(screen[glass][2] == frames);

  /* A late flip after a blank: the buffer it shows is caught up from the drawing buffer, which holds nothing from
   * before the blank. */
  start();
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  arrive(0);
  CHECK(finish(0, W, 1) == SG_SHOW_FLIPPED);
  CHECK(finish(0, W, 1) == SG_SHOW_COPY); /* the flip to 1 was not seen in time */
  blank();
  arrive(1);
  CHECK(glass == 1 && nothing_from_before(frames + 1));
  /* And the next frame shows only what was drawn after the blank. */
  CHECK(finish(5, 6, 1) == SG_SHOW_COPY);
  CHECK(nothing_from_before(frames) && screen[glass][5] == frames);

  /* What a screen buffer lacks: a rectangle inside one already there is not kept twice; too many is all of it. */
  sg_damage_clear(&d);
  CHECK(d.count == 0 && !d.all);
  sg_damage_add(&d, cells(0, 4));
  sg_damage_add(&d, cells(1, 2));
  CHECK(d.count == 1 && !d.all);
  sg_damage_add(&d, cells(3, 6));
  CHECK(d.count == 2);
  for (i = 0; i < SG_DAMAGE_MAX; i++) {
    sg_rect r = {(uint16_t)i, 1, (uint16_t)(i + 1), 2};
    sg_damage_add(&d, r);
  }
  CHECK(d.all);
  sg_damage_add(&d, cells(0, 1));
  CHECK(d.all);
  sg_damage_clear(&d);
  CHECK(d.count == 0 && !d.all);

  /* Reading the kernel's events: a signal that came first is read again, within the same time; an error is not. */
  CHECK(sg_flip_events(0, 0) == SG_EVENTS_TAKEN);
  CHECK(sg_flip_events(-1, EINTR) == SG_EVENTS_AGAIN);
  CHECK(sg_flip_events(-1, EAGAIN) == SG_EVENTS_AGAIN);
  CHECK(sg_flip_events(-1, EIO) == SG_EVENTS_BROKEN);
  CHECK(sg_flip_events(-1, 0) == SG_EVENTS_BROKEN);

  /* The loop's pace: turns start about every 33 ms, a wait for the screen included; a slow turn still rests. */
  CHECK(sg_frame_sleep_us(0) == SG_FRAME_US);
  CHECK(sg_frame_sleep_us(8000) == SG_FRAME_US - 8000);
  CHECK(sg_frame_sleep_us(SG_FRAME_US - SG_FRAME_REST_US) == SG_FRAME_REST_US);
  CHECK(sg_frame_sleep_us(30000) == SG_FRAME_REST_US);
  CHECK(sg_frame_sleep_us(500000) == SG_FRAME_REST_US);

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
