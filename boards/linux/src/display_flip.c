/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "display_flip.h"

#include <errno.h>
#include <string.h>

void sg_flip_init(sg_flip *f, int shown) {
  f->shown = shown;
  f->pending = -1;
  f->copying = 0;
}

sg_show sg_flip_frame(sg_flip *f) {
  /* A flip asked for one frame ago and still not seen: the screen does not answer in time. */
  if (!f->copying && f->pending >= 0) f->copying = 1;
  return f->copying ? SG_SHOW_COPY : SG_SHOW_FLIP;
}

int sg_flip_target(const sg_flip *f) { return f->copying ? f->shown : 1 - f->shown; }

sg_show sg_flip_asked(sg_flip *f, int buffer, int ok) {
  if (ok) {
    f->pending = buffer;
    return SG_SHOW_FLIPPED;
  }
  f->copying = 1;
  return SG_SHOW_COPY;
}

int sg_flip_arrived(sg_flip *f, int buffer) {
  /* While flipping, a buffer is flipped to only once it holds the frame. After copying began, the buffer a late flip
   * shows is the one frames were no longer copied into. */
  int behind = f->copying && buffer != f->shown;
  f->shown = buffer;
  f->pending = -1;
  return behind;
}

int sg_flip_must_wait(const sg_flip *f) { return !f->copying && f->pending >= 0; }

int sg_flip_outstanding(const sg_flip *f) { return f->pending >= 0; }

sg_events sg_flip_events(int result, int err) {
  if (result == 0) return SG_EVENTS_TAKEN;
  return err == EINTR || err == EAGAIN ? SG_EVENTS_AGAIN : SG_EVENTS_BROKEN;
}

void sg_damage_clear(sg_damage *d) {
  d->count = 0;
  d->all = 0;
}

void sg_damage_all(sg_damage *d) {
  d->count = 0;
  d->all = 1;
}

void sg_damage_add(sg_damage *d, sg_rect r) {
  int i;
  if (d->all) return;
  for (i = 0; i < d->count; i++)
    if (r.x1 >= d->r[i].x1 && r.y1 >= d->r[i].y1 && r.x2 <= d->r[i].x2 && r.y2 <= d->r[i].y2) return;
  if (d->count == SG_DAMAGE_MAX) {
    sg_damage_all(d);
    return;
  }
  d->r[d->count++] = r;
}

void sg_flip_blank(sg_damage lack[2], void *frame, size_t size) {
  /* The frame kept for the screen buffers is what the blank removes: a later copy, or the catch-up of a late flip,
   * would put it back. */
  if (frame) memset(frame, 0, size);
  sg_damage_all(&lack[0]);
  sg_damage_all(&lack[1]);
}

uint32_t sg_frame_sleep_us(uint32_t elapsed_us) {
  if (elapsed_us >= SG_FRAME_US - SG_FRAME_REST_US) return SG_FRAME_REST_US;
  return SG_FRAME_US - elapsed_us;
}
