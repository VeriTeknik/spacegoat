/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>

#include "display_flip.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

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

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
