/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Which of the display's two buffers is on the glass, and how a finished frame gets there (backend_drm.c). Pure: the
 * kernel's answers come from the caller, so the choices are tested without a screen.
 *
 *   A frame is finished in the buffer that is not on the glass, and the kernel is asked to show it at the screen's
 *   next refresh (a page flip). Drawing waits for that flip before it touches the other buffer.
 *   A flip the kernel refuses, or one still not seen when the next frame is finished, ends flipping for good: from
 *   then on a frame finished in the other buffer is copied onto the buffer on the glass, and one finished on the
 *   glass itself stays there: as a single buffer was drawn before. That never waits for the screen.
 *
 *   Every finished frame has a serial, one more than the frame before. What is on the glass is known by serial
 *   (`glass`): the frame a flip showed, when the kernel says the flip came; a frame copied onto, or drawn on, the
 *   buffer on the glass when no flip is out that could still put another buffer there. A screen is presented when
 *   the glass holds the first frame drawn for it or a later one (sg_flip_presented): whichever wait or path saw it.
 */
#ifndef SG_DISPLAY_FLIP_H
#define SG_DISPLAY_FLIP_H
#include <stdint.h>

typedef enum {
  SG_SHOW_FLIP,    /* ask the kernel to show the finished buffer */
  SG_SHOW_FLIPPED, /* the flip was asked for: nothing more to do now */
  SG_SHOW_COPY,    /* copy the finished frame onto the buffer on the glass */
  SG_SHOW_ALREADY, /* the finished buffer is the one on the glass */
  SG_SHOW_SYNC,    /* the finished buffer is the one on the glass, and a flip given up on may still put the other
                    * there: copy the whole frame onto that other buffer too, then sg_flip_copied */
  SG_SHOW_DROP     /* a frame begun before a blank: not shown, and both buffers made black again */
} sg_show;

typedef struct {
  int shown;    /* the buffer on the glass, as far as is known: 0 or 1 */
  int pending;  /* the buffer a flip was asked for and not yet seen, or -1 */
  int copying;  /* flipping has ended: frames are copied */
  int copy_all; /* the buffer on the glass may not hold the frame before: the next copy is the whole frame */
  int blanked;  /* blanked from outside, and not yet drawn anew whole: no frame is shown until it is */
  uint64_t serial;         /* the serial of the frame finished last; 0 before the first */
  uint64_t pending_serial; /* the serial of the frame the flip out shows (pending >= 0) */
  uint64_t glass;          /* the serial of the latest frame known to be on the glass; 0 when none is */
  int late;    /* the buffer of a flip given up on (sg_flip_lost) whose event has not come, or -1 */
  int revoked; /* that flip came after all: what the glass shows was not known (sg_flip_take_revoked) */
} sg_flip;

void sg_flip_init(sg_flip *f, int shown);
/* A frame is finished in buffer `done`. Call it after the kernel's waiting events were handled. */
sg_show sg_flip_frame(sg_flip *f, int done);
/* What the kernel said to the flip that sg_flip_frame asked for. */
sg_show sg_flip_asked(sg_flip *f, int done, int ok);
/* The kernel says buffer `buffer` is on the glass now. */
void sg_flip_arrived(sg_flip *f, int buffer);
/* The flip out has not been seen for so long (backend_drm.c, FLIP_LOST_MS) that the kernel is taken never to send its
 * event: flipping ends, as when a flip is refused, and the next frame is copied onto the buffer on the glass, whole.
 * Until then nothing could present a new screen, and the questions waiting on it could not be answered.
 * The flip may still come, and put the other buffer on the glass at any moment: until its event is read, a frame
 * drawn on the buffer on the glass is copied onto the other one as well (SG_SHOW_SYNC), so that the frame counted as
 * on the glass is there whichever buffer shows. Should the flip come after all (sg_flip_arrived), what the glass
 * showed meanwhile is not known: no frame counts as on it until the next one is finished, and the presentation the
 * program took from it is taken back (sg_flip_take_revoked). Nothing when no flip is out. */
void sg_flip_lost(sg_flip *f);
/* 1 once after a flip given up on came after all (not while blanked): a screen presented before may not have been on
 * the glass as it was counted, so it is new again, drawn again, and its guard starts again. */
int sg_flip_take_revoked(sg_flip *f);
/* Whether drawing must wait for a flip before it touches a buffer. */
int sg_flip_must_wait(const sg_flip *f);
/* The whole frame, or only what was drawn, was copied onto the buffer on the glass. */
void sg_flip_copied(sg_flip *f);
/* Both buffers were made black from outside the drawing. Frames finished after this are dropped until
 * sg_flip_redrawn: they were begun on what stood before the blank, or draw only part of the screen on black. */
void sg_flip_blanked(sg_flip *f);
/* Everything is drawn anew from the next frame on: frames are shown again. */
void sg_flip_redrawn(sg_flip *f);
/* Whether frame `want` (a serial) or a later one is on the glass: 1 it is; 0 not yet, but a flip that is out shows
 * one (wait for it); -1 not, and nothing out will show one: a frame must be drawn again. */
int sg_flip_presented(const sg_flip *f, uint64_t want);
#endif
