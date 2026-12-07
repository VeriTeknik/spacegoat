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
 */
#ifndef SG_DISPLAY_FLIP_H
#define SG_DISPLAY_FLIP_H

typedef enum {
  SG_SHOW_FLIP,    /* ask the kernel to show the finished buffer */
  SG_SHOW_FLIPPED, /* the flip was asked for: nothing more to do now */
  SG_SHOW_COPY,    /* copy the finished frame onto the buffer on the glass */
  SG_SHOW_ALREADY, /* the finished buffer is the one on the glass */
  SG_SHOW_DROP     /* a frame begun before a blank: not shown, and both buffers made black again */
} sg_show;

typedef struct {
  int shown;    /* the buffer on the glass, as far as is known: 0 or 1 */
  int pending;  /* the buffer a flip was asked for and not yet seen, or -1 */
  int copying;  /* flipping has ended: frames are copied */
  int copy_all; /* the buffer on the glass may not hold the frame before: the next copy is the whole frame */
  int blanked;  /* blanked from outside, and not yet drawn anew whole: no frame is shown until it is */
} sg_flip;

void sg_flip_init(sg_flip *f, int shown);
/* A frame is finished in buffer `done`. Call it after the kernel's waiting events were handled. */
sg_show sg_flip_frame(sg_flip *f, int done);
/* What the kernel said to the flip that sg_flip_frame asked for. */
sg_show sg_flip_asked(sg_flip *f, int done, int ok);
/* The kernel says buffer `buffer` is on the glass now. */
void sg_flip_arrived(sg_flip *f, int buffer);
/* Whether drawing must wait for a flip before it touches a buffer. */
int sg_flip_must_wait(const sg_flip *f);
/* The whole frame, or only what was drawn, was copied onto the buffer on the glass. */
void sg_flip_copied(sg_flip *f);
/* Both buffers were made black from outside the drawing. Frames finished after this are dropped until
 * sg_flip_redrawn: they were begun on what stood before the blank, or draw only part of the screen on black. */
void sg_flip_blanked(sg_flip *f);
/* Everything is drawn anew from the next frame on: frames are shown again. */
void sg_flip_redrawn(sg_flip *f);
#endif
