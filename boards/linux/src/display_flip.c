/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "display_flip.h"

void sg_flip_init(sg_flip *f, int shown) {
  f->shown = shown;
  f->pending = -1;
  f->copying = 0;
  f->copy_all = 0;
  f->blanked = 0;
}

static void stop_flipping(sg_flip *f) {
  f->copying = 1;
  /* Once a flip went wrong it is not certain which frame the buffer on the glass holds: the first copy is all of it. */
  f->copy_all = 1;
}

sg_show sg_flip_frame(sg_flip *f, int done) {
  /* A flip asked for one frame ago and still not seen: the screen does not answer in time. */
  if (!f->copying && f->pending >= 0) stop_flipping(f);
  if (f->blanked) return SG_SHOW_DROP;
  if (done == f->shown) {
    /* Drawn on the glass itself: the glass holds the whole frame. */
    f->copy_all = 0;
    return SG_SHOW_ALREADY;
  }
  return f->copying ? SG_SHOW_COPY : SG_SHOW_FLIP;
}

sg_show sg_flip_asked(sg_flip *f, int done, int ok) {
  if (ok) {
    f->pending = done;
    return SG_SHOW_FLIPPED;
  }
  stop_flipping(f);
  return SG_SHOW_COPY;
}

void sg_flip_arrived(sg_flip *f, int buffer) {
  /* A flip that arrives after copying began puts a buffer on the glass whose content is not known. */
  if (f->copying && buffer != f->shown) f->copy_all = 1;
  f->shown = buffer;
  f->pending = -1;
}

int sg_flip_must_wait(const sg_flip *f) { return !f->copying && f->pending >= 0; }

void sg_flip_copied(sg_flip *f) { f->copy_all = 0; }

void sg_flip_blanked(sg_flip *f) {
  /* Flipping shows a whole frame each time; a copy must then carry all of it. */
  if (f->copying) f->copy_all = 1;
  f->blanked = 1;
}

void sg_flip_redrawn(sg_flip *f) { f->blanked = 0; }
