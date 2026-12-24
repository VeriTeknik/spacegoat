/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * How long something was pressed, and what that means (spec/device.md, section 8.1). Pure: the times come from the
 * caller, so the three thresholds are tested without a device.
 *
 *   keyboard: a key acts when it goes down; a held key does not repeat. The hold key (F12) held 5 s is a hold.
 *   button:   released before 1 s: short. Released between 1 s and 5 s: long. Held 5 s: a hold, and its release
 *             is nothing.
 *   touch:    lifted before 5 s: a touch where it was lifted, or a swipe when it went at least 60 pixels across
 *             and more across than up or down between where it came down and where it was lifted. On a board that
 *             sets `flick_px`, a flick is a swipe as well: lifted within 250 ms, at least that far across
 *             (`flick_quick_px` when lifted in less than 100 ms), and at least twice as far across as up or down.
 *             Held 5 s: a hold, and lifting is nothing, however far it went.
 */
#ifndef SG_PRESS_H
#define SG_PRESS_H
#include <stdint.h>

#include "sg/core.h"
#include "sg_raw_input.h"

#define SG_PRESS_LONG_MS 1000u
#define SG_PRESS_HOLD_MS 5000u
#define SG_PRESS_SWIPE_PX 60
#define SG_PRESS_FLICK_MS 250u
#define SG_PRESS_FLICK_QUICK_MS 100u

typedef enum { SG_KEYC_OTHER, SG_KEYC_FOCUS, SG_KEYC_SELECT, SG_KEYC_TAP, SG_KEYC_HOLD } sg_key_class;

/* One thing that can be held: the hold key of a keyboard, a button, a finger. */
typedef struct {
  uint64_t since_ms;
  int down;  /* it is being held */
  int spent; /* the hold was reported; the release means nothing */
  int32_t x, y;   /* where it is now */
  int32_t x0, y0; /* where it came down */
  /* For a finger: how far across a flick goes at least, in pixels. The board's, set once and kept by every call here;
   * both 0: no flicks. A finger that goes over the glass fast is read only two or three times, so little of its way is
   * seen. It has to be more than a plain tap drifts on that panel. */
  int32_t flick_px;
  /* The same for a finger lifted in less than 100 ms, of which less still is seen; 0: flick_px. Set by itself, with
   * flick_px 0, only such quick ones are flicks. */
  int32_t flick_quick_px;
} sg_press;

/* `value` as evdev gives it: 1 down, 0 up, 2 repeat. */
sg_raw_input sg_press_keyboard(sg_press *hold_key, sg_key_class key, int value, uint64_t now_ms);
sg_raw_input sg_press_button(sg_press *button, int value, uint64_t now_ms);
/* `down`: the finger is on the glass at x, y (already in screen pixels). Call it for every report. */
sg_raw_input sg_press_touch(sg_press *finger, int down, int32_t x, int32_t y, uint64_t now_ms);
/* One whole report of a touch screen: sg_press_touch, with `gesture` set when a second finger was on the glass at any
 * moment of this touch. A gesture is nothing here: the touch is spent, so that lifting the fingers in any order
 * touches no button, whatever else the same report says. */
sg_raw_input sg_press_touch_report(sg_press *finger, int down, int32_t x, int32_t y, int gesture, uint64_t now_ms);
/* Call often: reports the hold at the moment it becomes one, once. */
sg_raw_input sg_press_tick(sg_press *press, uint64_t now_ms);
/* Inputs read and not yet taken, each with the moment it was made (on the clock of the press times). At most 16: a
 * hold is never lost to a full queue (it takes the place of the newest input), anything else that does not fit is
 * dropped. */
#define SG_PRESS_QUEUE 16
typedef struct {
  sg_raw_input in[SG_PRESS_QUEUE];
  uint64_t at_ms[SG_PRESS_QUEUE];
  unsigned head, count;
  uint64_t shown_ms; /* when the screen that is up now was put on the glass */
  uint64_t blank_ms; /* when the screen came back after it was made black: nothing made before is taken, a hold neither */
} sg_press_queue;
void sg_press_queue_push(sg_press_queue *q, sg_raw_input in, uint64_t at_ms);
/* The next input that answers the screen that is up, or SG_RAW_NONE. */
sg_raw_input sg_press_queue_pop(sg_press_queue *q);
/* A new screen is on the glass since `now_ms`: what was made before it answers the screen that went, and is not
 * taken. A hold is the exception: it opens the menu from any screen, and five seconds are not asked twice. */
void sg_press_queue_shown(sg_press_queue *q, uint64_t now_ms);
/* The screen was black and is drawn again since `now_ms`: what was made before was made on no screen at all, and is
 * not taken, a hold neither (a hold opens the menu, where the reset question is). Holds for every later pop. */
void sg_press_queue_blanked(sg_press_queue *q, uint64_t now_ms);
/* Something that came down before `floor_ms` and is still held is spent: its release and its hold are nothing. */
void sg_press_void_before(sg_press *press, uint64_t floor_ms);
/* Whatever is held now is spent, whenever it came down: for a caller that knows the finger came down before the screen
 * it is about to draw, where comparing times can tie (a reading and a turn in the same millisecond). */
void sg_press_spend(sg_press *press);
/* What an input means on the screen that is up (spec/device.md, section 8.1). `hit`: for a touch, 1 on the primary
 * button, 2 on the secondary, 0 elsewhere. `focus_secondary` is the caller's: moved here, reset by the caller when
 * the screen changes. */
sg_input sg_press_meaning(sg_raw_kind kind, int has_primary, int has_secondary, int hit, int *focus_secondary);
/* What an input does while views turn on the status screen (spec/device.md, sections 8.1 and 10.5): SG_IN_PRIMARY
 * is the next view, SG_IN_SECONDARY the previous one. A swipe from right to left, a key that chooses (Enter) and a
 * long press of a single button are the next view; a swipe from left to right and the key that moves the focus (Tab,
 * the arrows) the previous one; anything else turns nothing. A single button has no way back. */
sg_input sg_press_view_input(sg_raw_kind kind);
/* Whose an input taken this turn is: the board's own screen's (a setup screen, its note) when that screen had the
 * glass the turn before (`shown_before`) or has it now (`on_now`). One that left the glass this turn (its note ran
 * out, its session ended) still had it while the finger was down: the input answers nothing on the screen that comes
 * back (spec/device.md 8.1). 1: the board's own screen's. */
/* 1 for an input that chooses by the focus (Enter, a long press of the one button): what it chooses is where the focus
 * is drawn, so it waits while a move of the focus is not on the glass yet. */
int sg_press_selects_by_focus(sg_raw_kind kind);
/* 1 when a selection by the focus (sg_press_selects_by_focus) is refused: the focus moved and its frame is not on the
 * glass yet (`focus_presenting`), or the press began (`down_ms`; 0 not known: `now_ms`) before the moment the last
 * moved focus was presented (`focus_shown_ms`), or in that same millisecond: a key held, or queued, from when the
 * glass still showed the focus elsewhere. All three are on one clock, best the presses' own: a press moved to another
 * clock may land a millisecond off. Any other input, a touch on a button included, is never refused here. */
int sg_press_focus_refuses(sg_raw_kind kind, int focus_presenting, uint64_t focus_shown_ms, uint64_t down_ms, uint64_t now_ms);
int sg_press_board_screen_had_it(int shown_before, int on_now);
/* The device went away while it was held: nothing was pressed. */
void sg_press_drop(sg_press *press);
/* Two clocks a loop may have: the one the presses are timed on (on Linux CLOCK_MONOTONIC, which stands still while the
 * machine sleeps) and its own (CLOCK_BOOTTIME, which counts the sleep). A press's beginning is moved to the loop's
 * clock by how long ago it began, which is right unless the machine slept in between: then the press would seem to
 * have begun after the sleep, and the guard of a committing button (spec/device.md 8.1) would count from the wrong
 * moment. A sleep is seen as the loop's clock running ahead of the presses' by more than SG_PRESS_SLEEP_SLACK_MS. */
#define SG_PRESS_SLEEP_SLACK_MS 20u
typedef struct {
  uint64_t gap_ms;   /* the loop's clock less the presses', at the last turn */
  uint64_t floor_ms; /* on the presses' clock: a press begun before it began before a sleep, and is not taken */
  int known;
} sg_press_clocks;
/* Once a turn, both clocks read together: 1 when the machine slept since the last turn. Every press begun before
 * this moment is then not taken (sg_press_clocks_down), the one held through the sleep included. */
int sg_press_clocks_turn(sg_press_clocks *c, uint64_t loop_ms, uint64_t press_now_ms);
/* When a press that began at `down_ms` on the presses' clock began on the loop's: `*out`, 0 when it is not known
 * (`down_ms` 0). It is placed a millisecond early, never later than its own millisecond on the loop's clock: the two
 * clocks are read in whole milliseconds apart. 0, or -1 when it began before a sleep a turn saw: it is not taken at
 * all. */
int sg_press_clocks_down(const sg_press_clocks *c, uint64_t loop_ms, uint64_t press_now_ms, uint64_t down_ms, uint64_t *out);
/* Where on a screen `size` pixels across a touch is, when the panel reported `raw` in a range that runs from `from`
 * (the screen's first pixel) to `to` (its last). `from` may be the larger of the two: a panel mounted the other
 * way round. What is outside the range is at the edge. */
int32_t sg_touch_place(int32_t raw, int32_t from, int32_t to, int32_t size);
/* "x-from x-to y-from y-to", each 0 to 65535, the two ends of an axis not the same. 0, or -1. */
int sg_touch_range_parse(const char *text, int32_t out[4]);
#endif
