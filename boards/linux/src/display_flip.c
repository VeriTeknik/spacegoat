/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "display_flip.h"

void sg_flip_init(sg_flip *f, int shown) {
  f->shown = shown;
  f->pending = -1;
  f->copying = 0;
  f->copy_all = 0;
  f->blanked = 0;
  f->serial = f->pending_serial = f->glass = 0;
  f->late = -1;
  f->revoked = 0;
}

static void stop_flipping(sg_flip *f) {
  f->copying = 1;
  /* Once a flip went wrong it is not certain which frame the buffer on the glass holds: the first copy is all of it. */
  f->copy_all = 1;
}

sg_show sg_flip_frame(sg_flip *f, int done) {
  /* A flip asked for one frame ago and still not seen: the screen does not answer in time. */
  if (!f->copying && f->pending >= 0) stop_flipping(f);
  f->serial++;
  if (f->blanked) return SG_SHOW_DROP;
  if (done == f->shown) {
    /* Drawn on the glass itself: the glass holds the whole frame, unless a flip still out puts the other buffer
     * there after it. */
    f->copy_all = 0;
    /* A flip given up on may still put the other buffer on the glass: the frame is on the glass only once it is in
     * both (sg_flip_copied after the copy). */
    if (f->late >= 0) return SG_SHOW_SYNC;
    if (f->pending < 0) f->glass = f->serial;
    return SG_SHOW_ALREADY;
  }
  return f->copying ? SG_SHOW_COPY : SG_SHOW_FLIP;
}

sg_show sg_flip_asked(sg_flip *f, int done, int ok) {
  if (ok) {
    f->pending = done;
    f->pending_serial = f->serial;
    return SG_SHOW_FLIPPED;
  }
  stop_flipping(f);
  return SG_SHOW_COPY;
}

void sg_flip_arrived(sg_flip *f, int buffer) {
  /* A flip that arrives after copying began puts a buffer on the glass whose content is not known. */
  if (f->copying && buffer != f->shown) f->copy_all = 1;
  /* The frame that flip was asked for is on the glass now: older than a frame copied since, perhaps, and then it is
   * what the person sees. Not after a blank: the buffer is black. */
  if (f->pending >= 0 && buffer == f->pending && !f->blanked) f->glass = f->pending_serial;
  /* A flip that was given up on (sg_flip_lost) came after all: the other buffer is on the glass, and what it holds
   * now is not known. No frame is known to be there until one is copied onto it. */
  else if (f->pending < 0 && buffer != f->shown) f->glass = 0;
  /* That flip came: what the glass showed since it was given up on is not known for certain, so what the program took
   * as presented is taken back. Not after a blank: nothing was presented, and the glass is black. */
  if (f->pending < 0 && f->late >= 0 && buffer == f->late) {
    f->glass = 0;
    if (!f->blanked) f->revoked = 1;
  }
  if (buffer == f->late || f->pending >= 0) f->late = -1;
  f->shown = buffer;
  f->pending = -1;
}

int sg_flip_take_revoked(sg_flip *f) {
  int r = f->revoked;
  f->revoked = 0;
  return r;
}

void sg_flip_lost(sg_flip *f) {
  if (f->pending < 0) return;
  /* Not waited for any more: frames are copied onto the buffer on the glass, the first one whole, and each copy is
   * what is on the glass. The frame that flip was to show is not: it was never seen there. */
  stop_flipping(f);
  f->late = f->pending;
  f->pending = -1;
}

int sg_flip_must_wait(const sg_flip *f) { return !f->copying && f->pending >= 0; }

void sg_flip_copied(sg_flip *f) {
  f->copy_all = 0;
  /* On the glass, unless a flip still out puts the other buffer there after it. */
  if (f->pending < 0) f->glass = f->serial;
}

void sg_flip_blanked(sg_flip *f) {
  /* Flipping shows a whole frame each time; a copy must then carry all of it. */
  if (f->copying) f->copy_all = 1;
  f->blanked = 1;
  f->glass = 0;
}

void sg_flip_redrawn(sg_flip *f) { f->blanked = 0; }

int sg_flip_presented(const sg_flip *f, uint64_t want) {
  if (f->glass >= want && f->glass != 0) return 1;
  if (f->pending >= 0 && f->pending_serial >= want && !f->blanked) return 0;
  return -1;
}
