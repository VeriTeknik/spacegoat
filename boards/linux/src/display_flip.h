/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Which of the display's two buffers is on the glass, what each of them still lacks, and how a finished frame gets
 * there (backend_drm.c). Pure: the kernel's answers come from the caller, so the choices are tested without a screen.
 *
 *   LVGL draws in a third buffer, in ordinary memory, that is never on the glass. A finished frame is copied into
 *   the screen buffer that is not on the glass (only what that buffer lacks), and the kernel is asked to show it at
 *   the screen's next refresh (a page flip). That buffer is not written again before its flip was seen.
 *   A flip the kernel refuses, or one still not seen when the next frame is finished, ends flipping for good: from
 *   then on a finished frame is copied onto the buffer on the glass, and a change can be seen while it is copied.
 *   That never waits for the screen. A flip that arrives after all puts the other buffer on the glass; it is brought
 *   up to date at once.
 */
#ifndef SG_DISPLAY_FLIP_H
#define SG_DISPLAY_FLIP_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
  SG_SHOW_FLIP,    /* copy the frame into sg_flip_target, then ask the kernel to show that buffer */
  SG_SHOW_FLIPPED, /* the flip was asked for: nothing more to do now */
  SG_SHOW_COPY     /* copy the frame onto the buffer on the glass (sg_flip_target) */
} sg_show;

typedef struct {
  int shown;   /* the buffer on the glass, as far as is known: 0 or 1 */
  int pending; /* the buffer a flip was asked for and not yet seen, or -1 */
  int copying; /* flipping has ended: frames are copied onto the glass */
} sg_flip;

void sg_flip_init(sg_flip *f, int shown);
/* A frame is finished. Call it after the kernel's waiting events were handled. */
sg_show sg_flip_frame(sg_flip *f);
/* The buffer the finished frame is copied into: the one not on the glass while flipping, else the one on it. */
int sg_flip_target(const sg_flip *f);
/* What the kernel said to the flip to `buffer`. */
sg_show sg_flip_asked(sg_flip *f, int buffer, int ok);
/* The kernel says `buffer` is on the glass now. 1 when that buffer must be brought up to date at once: a flip that
 * arrived after copying began shows a buffer that missed the frames copied onto the other. */
int sg_flip_arrived(sg_flip *f, int buffer);
/* Whether the next frame must wait for a flip before it writes a buffer. */
int sg_flip_must_wait(const sg_flip *f);
/* Whether a flip was asked for and never seen, flipping or not. The screen is not given back under one. */
int sg_flip_outstanding(const sg_flip *f);

/* What reading the kernel's events came to: `result` is what drmHandleEvent returned, `err` the errno after it. */
typedef enum {
  SG_EVENTS_TAKEN, /* handled */
  SG_EVENTS_AGAIN, /* a signal came first, or nothing was there yet: read again, within the same time */
  SG_EVENTS_BROKEN /* the screen answered with an error */
} sg_events;
sg_events sg_flip_events(int result, int err);

/* What a screen buffer lacks of the frame in the drawing buffer: a few rectangles (the end is not included), or all
 * of it. Each finished frame's rectangles are added to both buffers; a copy into a buffer clears what it lacks. */
#define SG_DAMAGE_MAX 32
typedef struct {
  uint16_t x1, y1, x2, y2;
} sg_rect;
typedef struct {
  int count, all;
  sg_rect r[SG_DAMAGE_MAX];
} sg_damage;
void sg_damage_clear(sg_damage *d);
void sg_damage_all(sg_damage *d);
void sg_damage_add(sg_damage *d, sg_rect r);

/* A blank, as far as the drawing goes (the caller makes both screen buffers black): the drawing buffer `frame` of
 * `size` bytes is made black as well, and both screen buffers lack all of it. Nothing drawn before a blank can then
 * reach the glass again, by a later frame or by a late flip; what is drawn after it shows over black. */
void sg_flip_blank(sg_damage lack[2], void *frame, size_t size);

/* How long the loop sleeps after a turn that took `elapsed_us`, so that turns start about every 33 ms, whatever
 * part of a turn went to waiting for the screen; never less than 10 ms, so a slow turn does not take the processor. */
#define SG_FRAME_US 33000u
#define SG_FRAME_REST_US 10000u
uint32_t sg_frame_sleep_us(uint32_t elapsed_us);
#endif
