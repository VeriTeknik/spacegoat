/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>

#include "display_flip.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)


/* The display loop of main_drm.c, turn by turn, against a screen whose flips take `latency(n)` ms (n: the flip's
 * number): the wait before a buffer is touched again and the wait after a frame are 100 ms at most, a turn sleeps
 * 33 ms, LVGL draws into its two buffers in turn. A new screen is drawn on turn 0. `old_rule`: presented when the wait
 * after the frame ended with no flip out (the rule before frame serials). `redraw_turn`: the same screen is drawn
 * again on that turn (a focus moved, a badge changed), or -1. `drain_any`: the presentation check waits for (and so
 * reads) a flip out whether or not drawing still flips (sg_backend_drm_presented); 0 is the check before that, which
 * waited only as long as drawing had to (sg_flip_must_wait). Returns the turn the screen is presented on, or -1 when
 * it is not in `turns` turns. */
typedef unsigned (*latency_fn)(int n);
static unsigned steady110(int n) { (void)n; return 110; }
static unsigned one_slow(int n) { return n == 0 ? 150 : 16; }
static unsigned steady16(int n) { (void)n; return 16; }

static int loop_presents_x(latency_fn latency, int old_rule, int redraw_turn, int drain_any, int turns, int *copying_at_end) {
  sg_flip f;
  uint64_t t = 0, arrives = 0, want;
  int flips = 0, next_buf = 0, redraw = 1, turn;
  sg_flip_init(&f, 1);
  want = f.serial + 1;
  for (turn = 0; turn < turns; turn++) {
    int confirmed;
    if (turn == redraw_turn) redraw = 1;
    if (redraw) {
      /* flush_wait: the buffer is touched again only after the flip out came, 100 ms at most */
      if (sg_flip_must_wait(&f)) {
        if (arrives <= t + 100) {
          if (arrives > t) t = arrives;
          sg_flip_arrived(&f, f.pending);
        } else {
          t += 100;
        }
      }
      /* the frame is finished: a flip that came is taken first */
      if (f.pending >= 0 && arrives <= t) sg_flip_arrived(&f, f.pending);
      {
        int done = next_buf;
        next_buf = 1 - next_buf;
        if (sg_flip_frame(&f, done) == SG_SHOW_FLIP) {
          (void)sg_flip_asked(&f, done, 1);
          arrives = t + latency(flips++);
        } else {
          sg_flip_copied(&f);
        }
      }
      redraw = 0;
    }
    /* the wait after the frame (sg_backend_drm_presented) */
    if (old_rule || !drain_any ? sg_flip_must_wait(&f) : f.pending >= 0) {
      if (arrives <= t + 100) {
        if (arrives > t) t = arrives;
        sg_flip_arrived(&f, f.pending);
      } else {
        t += 100;
      }
    }
    if (old_rule) {
      confirmed = !sg_flip_must_wait(&f);
      if (!confirmed) redraw = 1;
    } else {
      int p = sg_flip_presented(&f, want);
      confirmed = p == 1;
      if (p < 0) redraw = 1;
    }
    if (confirmed) {
      if (copying_at_end) *copying_at_end = f.copying;
      return turn;
    }
    t += 33;
  }
  if (copying_at_end) *copying_at_end = f.copying;
  return -1;
}

static int loop_presents(latency_fn latency, int old_rule, int turns, int *copying_at_end) {
  return loop_presents_x(latency, old_rule, -1, 1, turns, copying_at_end);
}
static unsigned steady300(int n) { (void)n; return 300; }

int main(void) {
  sg_flip f;

  /* The screen starts on buffer 1; drawing starts in buffer 0 and never waits for nothing. */
  sg_flip_init(&f, 1);
  CHECK(f.shown == 1 && f.pending == -1 && !f.copying);
  CHECK(!sg_flip_must_wait(&f));

  /* A finished frame is flipped to; drawing waits for the flip; the flip arrives; the buffers take turns. */
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  CHECK(f.pending == 0 && f.shown == 1);
  CHECK(sg_flip_must_wait(&f));
  sg_flip_arrived(&f, 0);
  CHECK(f.shown == 0 && f.pending == -1 && !sg_flip_must_wait(&f));
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 1, 1) == SG_SHOW_FLIPPED);
  sg_flip_arrived(&f, 1);
  CHECK(f.shown == 1 && !f.copying);

  /* A blank while flipping changes nothing about which buffer shows: both are black. A frame finished after it was
   * begun before it, or draws only what changed onto black: it is dropped, until the screen is drawn anew whole. */
  sg_flip_blanked(&f);
  CHECK(f.shown == 1 && !f.copying);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_DROP);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_DROP);
  sg_flip_redrawn(&f);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  sg_flip_arrived(&f, 0);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 1, 1) == SG_SHOW_FLIPPED);
  sg_flip_arrived(&f, 1);

  /* A flip the kernel refuses ends flipping: the finished frame is copied, all of it, onto the glass. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 0) == SG_SHOW_COPY);
  CHECK(f.copying && f.copy_all && f.shown == 1 && f.pending == -1);
  CHECK(!sg_flip_must_wait(&f));
  sg_flip_copied(&f);
  CHECK(!f.copy_all);
  /* Then: drawn on the glass itself is already there; drawn in the other buffer is copied (only what changed). */
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_ALREADY);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_COPY && !f.copy_all);
  sg_flip_copied(&f);
  /* Never a flip again, and never a wait. */
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_COPY);
  CHECK(!sg_flip_must_wait(&f));
  /* A blank while copying: nothing is shown until the screen is drawn anew, and then the next copy is the whole
   * frame. */
  sg_flip_blanked(&f);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_DROP);
  sg_flip_redrawn(&f);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_COPY && f.copy_all);
  sg_flip_copied(&f);

  /* A flip that is still not seen when the next frame is finished: flipping ends there, nothing waits again. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  /* (the wait ran out here; drawing went on into buffer 1, still on the glass) */
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_ALREADY);
  CHECK(f.copying && !f.copy_all && !sg_flip_must_wait(&f));
  /* The late flip arrives after all: buffer 0 is on the glass, and what it holds is not known: all of it is copied. */
  sg_flip_arrived(&f, 0);
  CHECK(f.shown == 0 && f.pending == -1 && f.copy_all);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_COPY);
  sg_flip_copied(&f);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_ALREADY);
  /* A late flip naming the buffer already believed on the glass changes nothing. */
  sg_flip_arrived(&f, 0);
  CHECK(!f.copy_all);

  /* Seen in time (late, but before the next frame was finished): flipping goes on. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  sg_flip_arrived(&f, 0);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP && !f.copying);

  /* Frame serials: the glass is known by the frame on it. A flip shows the frame it was asked for when it comes. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP && f.serial == 1);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  CHECK(sg_flip_presented(&f, 1) == 0); /* out, not yet seen: wait */
  sg_flip_arrived(&f, 0);
  CHECK(f.glass == 1 && sg_flip_presented(&f, 1) == 1);
  CHECK(sg_flip_presented(&f, 2) == -1); /* a later screen needs a later frame */

  /* A late flip of an older frame does not present a newer screen. Frame 1 (screen A) is flipped to and late; the
   * screen changes to B, whose first frame is 2, drawn on the buffer on the glass while the flip of 1 is out. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_ALREADY && f.copying && f.serial == 2);
  CHECK(f.glass == 0 && sg_flip_presented(&f, 2) == -1); /* the flip of 1 can still put buffer 0 there */
  sg_flip_arrived(&f, 0);
  CHECK(f.glass == 1 && sg_flip_presented(&f, 2) == -1); /* A is on the glass, not B */
  /* Copied onto the buffer on the glass with no flip out: B is there. */
  CHECK(sg_flip_frame(&f, 1) == SG_SHOW_COPY && f.copy_all);
  sg_flip_copied(&f);
  CHECK(f.glass == 3 && sg_flip_presented(&f, 2) == 1);
  /* The same while copying: a copy made while a flip is out is not on the glass yet. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_COPY); /* into buffer 0 again, copied onto 1 */
  sg_flip_copied(&f);
  CHECK(f.glass == 0 && sg_flip_presented(&f, 2) == -1);

  /* A flip that comes after a blank shows black: nothing is presented by it. */
  sg_flip_init(&f, 1);
  CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
  CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
  sg_flip_blanked(&f);
  CHECK(sg_flip_presented(&f, 1) == -1);
  sg_flip_arrived(&f, 0);
  CHECK(f.glass == 0 && sg_flip_presented(&f, 1) == -1);

  /* The loop: flips that always take 110 ms present the screen within a few turns, and flipping goes on. Under the
   * old rule (presented when the wait ended with no flip out) the screen was never presented. */
  {
    int copying = -1, at;
    at = loop_presents(steady110, 0, 50, &copying);
    CHECK(at >= 0 && at <= 3);
    CHECK(copying == 0);
    CHECK(loop_presents(steady110, 1, 50, NULL) == -1);
    /* One flip slower than the wait, then quick ones: presented soon. */
    at = loop_presents(one_slow, 0, 50, NULL);
    CHECK(at >= 0 && at <= 3);
    /* A screen that answers in time: presented on the turn it is drawn. */
    CHECK(loop_presents(steady16, 0, 50, NULL) == 0);
    /* The same screen drawn again (turn 1) while the flip of its first frame is still out: drawing stops flipping and
     * waits for nothing; then the screen stands still. The flip that shows it comes late and must still be read:
     * presented. Before, the check waited only as drawing had to, nothing read that flip, and the screen was never
     * presented. */
    at = loop_presents_x(steady300, 0, 1, 1, 50, &copying);
    CHECK(at >= 0 && at <= 2);
    CHECK(copying == 1);
    CHECK(loop_presents_x(steady300, 0, 1, 0, 50, NULL) == -1);
  }

  /* CodeRabbit on 37 (the copy fallback): a flip whose event never comes. Without giving it up, no frame drawn after it
   * counts as on the glass, and the questions that wait for their screen to be presented can never be answered. Given
   * up on (sg_flip_lost, after FLIP_LOST_MS in backend_drm.c): the frame it was to show is not on the glass (it must be
   * drawn again), the next one is copied whole and is presented. Should the flip come after all, the glass holds a
   * buffer whose content is not known: nothing counts as presented until the next copy. */
  {
    uint64_t want;
    sg_flip_init(&f, 1);
    CHECK(sg_flip_frame(&f, 0) == SG_SHOW_FLIP);
    CHECK(sg_flip_asked(&f, 0, 1) == SG_SHOW_FLIPPED);
    sg_flip_arrived(&f, 0);
    /* A new screen, flipped to; its event never comes. */
    CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP);
    want = f.serial;
    CHECK(sg_flip_asked(&f, 1, 1) == SG_SHOW_FLIPPED);
    CHECK(sg_flip_presented(&f, want) == 0);
    sg_flip_lost(&f);
    CHECK(f.pending == -1 && f.copying && f.copy_all);
    CHECK(!sg_flip_must_wait(&f));
    CHECK(sg_flip_presented(&f, want) == -1);
    /* Drawn again, into the buffer not on the glass: copied whole onto it, and presented. */
    CHECK(sg_flip_frame(&f, 1) == SG_SHOW_COPY);
    CHECK(f.copy_all);
    sg_flip_copied(&f);
    CHECK(sg_flip_presented(&f, want) == 1);
    /* The lost flip comes after all: buffer 1 is on the glass, holding whatever LVGL drew there since. */
    sg_flip_arrived(&f, 1);
    CHECK(f.shown == 1);
    CHECK(sg_flip_presented(&f, want) == -1);
    /* The next frame is copied whole onto it, and presents the screen again. */
    CHECK(sg_flip_frame(&f, 0) == SG_SHOW_COPY);
    CHECK(f.copy_all);
    sg_flip_copied(&f);
    CHECK(sg_flip_presented(&f, want) == 1);
    /* Nothing out: giving up changes nothing. */
    sg_flip_lost(&f);
    CHECK(sg_flip_presented(&f, want) == 1 && f.pending == -1);
  }

  /* Re-review 8 of 37: after a flip was given up on, it may still put the other buffer on the glass at any moment.
   * A frame drawn on the buffer on the glass is not on the glass until it is in the other buffer too (SG_SHOW_SYNC),
   * in either order of the buffers; and when the flip comes after all, even on a question that stands still with no
   * frame drawn since, the presentation is taken back once (sg_flip_take_revoked). */
  {
    int order;
    for (order = 0; order < 2; order++) {
      const int a = order, b = 1 - order; /* `a` on the glass, the lost flip to `b` */
      uint64_t want;
      sg_flip_init(&f, a);
      /* A frame flipped to `b`; its event does not come in time. */
      CHECK(sg_flip_frame(&f, b) == SG_SHOW_FLIP);
      want = f.serial;
      CHECK(sg_flip_asked(&f, b, 1) == SG_SHOW_FLIPPED);
      sg_flip_lost(&f);
      CHECK(f.late == b && f.shown == a);
      CHECK(sg_flip_presented(&f, want) == -1);
      /* Drawn again on `a`, the buffer on the glass: not presented by the drawing alone. */
      CHECK(sg_flip_frame(&f, a) == SG_SHOW_SYNC);
      CHECK(sg_flip_presented(&f, want) == -1);
      /* Once it is in `b` as well, it is on the glass whichever buffer shows. */
      sg_flip_copied(&f);
      CHECK(sg_flip_presented(&f, want) == 1);
      CHECK(sg_flip_take_revoked(&f) == 0);
      /* The question stands still: no frame is drawn. The lost flip comes after all. */
      sg_flip_arrived(&f, b);
      CHECK(f.shown == b && f.late == -1);
      CHECK(sg_flip_take_revoked(&f) == 1);
      CHECK(sg_flip_take_revoked(&f) == 0);
      CHECK(sg_flip_presented(&f, want) == -1);
      /* Drawn again: no flip can come any more, so a frame on the glass's own buffer is on the glass. */
      CHECK(sg_flip_frame(&f, b) == SG_SHOW_ALREADY);
      CHECK(sg_flip_presented(&f, want) == 1);
    }
    /* A copy onto the buffer on the glass leaves the frame in both: presented, and taken back when the flip comes. */
    sg_flip_init(&f, 0);
    CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP);
    CHECK(sg_flip_asked(&f, 1, 1) == SG_SHOW_FLIPPED);
    sg_flip_lost(&f);
    CHECK(sg_flip_frame(&f, 1) == SG_SHOW_COPY);
    sg_flip_copied(&f);
    CHECK(sg_flip_presented(&f, f.serial) == 1);
    sg_flip_arrived(&f, 1);
    CHECK(sg_flip_take_revoked(&f) == 1);
    /* Blanked meanwhile: nothing was presented, nothing is taken back. */
    sg_flip_init(&f, 0);
    CHECK(sg_flip_frame(&f, 1) == SG_SHOW_FLIP);
    CHECK(sg_flip_asked(&f, 1, 1) == SG_SHOW_FLIPPED);
    sg_flip_lost(&f);
    sg_flip_blanked(&f);
    sg_flip_arrived(&f, 1);
    CHECK(sg_flip_take_revoked(&f) == 0);
    CHECK(f.late == -1);
  }

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
