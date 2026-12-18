/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* What an input device saw, before the loop gives it a meaning: shared by every board that draws with LVGL. */
#ifndef SG_RAW_INPUT_H
#define SG_RAW_INPUT_H
#include <stdint.h>

/* What an input device saw. The loop turns it into one of the flow's four inputs. */
typedef enum {
  SG_RAW_NONE,
  SG_RAW_FOCUS_NEXT,   /* a keyboard's arrows or Tab */
  SG_RAW_SELECT,       /* Enter */
  SG_RAW_TAP,          /* the space bar */
  SG_RAW_HOLD,         /* five seconds, on any device */
  SG_RAW_TOUCH,        /* a touch or a click at x, y */
  SG_RAW_BUTTON_SHORT, /* a single button: move the focus, or a tap where there is nothing to choose */
  SG_RAW_BUTTON_LONG,  /* a single button held for a second: choose */
  SG_RAW_SWIPE_NEXT,   /* a finger drawn across a touch screen from right to left */
  SG_RAW_SWIPE_PREV    /* and from left to right */
} sg_raw_kind;
/* `down_ms`: when the press that made it began (a key went down, a button or a finger came down), on the clock of the
 * press times; 0 when not known. A committing button takes no press that began too soon (spec/device.md 8.1).
 * `unconfirmed`: 1 when the press was not seen to end (a touch controller that stopped answering under the finger):
 * a committing button takes nothing from it (sg_flow_tick.input_unconfirmed). */
typedef struct {
  sg_raw_kind kind;
  int32_t x, y;
  uint64_t down_ms;
  uint8_t unconfirmed;
} sg_raw_input;

#endif
