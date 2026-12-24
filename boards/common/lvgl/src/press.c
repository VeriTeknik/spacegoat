/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "press.h"

static sg_raw_input none(void) {
  sg_raw_input in = {SG_RAW_NONE, 0, 0, 0, 0};
  return in;
}
/* `down_ms`: when the press that made it began. */
static sg_raw_input of(sg_raw_kind kind, uint64_t down_ms) {
  sg_raw_input in = {kind, 0, 0, down_ms, 0};
  return in;
}

/* A "down" for something that is already down (its "up" was lost on the way) is the same press: it does not start
 * the time over, and a hold already reported stays reported. */
static void begin(sg_press *p, uint64_t now_ms) {
  if (p->down) return;
  p->down = 1;
  p->spent = 0;
  p->since_ms = now_ms;
}

/* How long it has been held; a clock that went backwards has held it for no time. */
static uint64_t held_for(const sg_press *p, uint64_t now_ms) { return now_ms > p->since_ms ? now_ms - p->since_ms : 0; }

void sg_press_drop(sg_press *p) {
  p->down = 0;
  p->spent = 0;
}

sg_raw_input sg_press_tick(sg_press *p, uint64_t now_ms) {
  if (!p->down || p->spent || held_for(p, now_ms) < SG_PRESS_HOLD_MS) return none();
  p->spent = 1;
  return of(SG_RAW_HOLD, p->since_ms);
}

sg_raw_input sg_press_keyboard(sg_press *hold_key, sg_key_class key, int value, uint64_t now_ms) {
  if (key == SG_KEYC_HOLD) {
    if (value == 1) begin(hold_key, now_ms);
    if (value == 0) {
      /* Five seconds is a hold even when sg_press_tick was not asked before the key came up. */
      int due = hold_key->down && !hold_key->spent && held_for(hold_key, now_ms) >= SG_PRESS_HOLD_MS;
      sg_press_drop(hold_key);
      if (due) return of(SG_RAW_HOLD, hold_key->since_ms);
    }
    return none();
  }
  /* Only the moment a key goes down counts: a repeat is the same press. */
  if (value != 1) return none();
  switch (key) {
    case SG_KEYC_FOCUS: return of(SG_RAW_FOCUS_NEXT, now_ms);
    case SG_KEYC_SELECT: return of(SG_RAW_SELECT, now_ms);
    case SG_KEYC_TAP: return of(SG_RAW_TAP, now_ms);
    default: return none();
  }
}

sg_raw_input sg_press_button(sg_press *button, int value, uint64_t now_ms) {
  if (value == 1) {
    begin(button, now_ms);
    return none();
  }
  if (value == 0) {
    int was_down = button->down, spent = button->spent;
    uint64_t held = held_for(button, now_ms);
    sg_press_drop(button);
    if (!was_down || spent) return none();
    /* Five seconds is a hold even when sg_press_tick was not asked in time: it is never a choice. */
    if (held >= SG_PRESS_HOLD_MS) return of(SG_RAW_HOLD, button->since_ms);
    return of(held < SG_PRESS_LONG_MS ? SG_RAW_BUTTON_SHORT : SG_RAW_BUTTON_LONG, button->since_ms);
  }
  return none();
}

sg_raw_input sg_press_touch(sg_press *finger, int down, int32_t x, int32_t y, uint64_t now_ms) {
  if (down) {
    if (!finger->down) {
      finger->x0 = x;
      finger->y0 = y;
    }
    begin(finger, now_ms);
    finger->x = x;
    finger->y = y;
    return none();
  }
  {
    sg_raw_input in = {SG_RAW_TOUCH, finger->x, finger->y, finger->since_ms, 0};
    int was_down = finger->down, spent = finger->spent;
    uint64_t held = held_for(finger, now_ms);
    /* In screen pixels, as the caller placed them; only the two ends count, not the way between. */
    int64_t dx = (int64_t)finger->x - finger->x0, dy = (int64_t)finger->y - finger->y0;
    int64_t across = dx < 0 ? -dx : dx, up_down = dy < 0 ? -dy : dy;
    sg_press_drop(finger);
    if (!was_down || spent) return none();
    /* Five seconds is a hold wherever the finger went: a swipe never stands in for it. */
    if (held >= SG_PRESS_HOLD_MS) return of(SG_RAW_HOLD, finger->since_ms);
    const int32_t flick = held < SG_PRESS_FLICK_QUICK_MS && finger->flick_quick_px > 0 ? finger->flick_quick_px : finger->flick_px;
    if ((across >= SG_PRESS_SWIPE_PX && across > up_down) ||
        (flick > 0 && held <= SG_PRESS_FLICK_MS && across >= flick && across >= 2 * up_down))
      return of(dx < 0 ? SG_RAW_SWIPE_NEXT : SG_RAW_SWIPE_PREV, finger->since_ms);
    return in;
  }
}

sg_raw_input sg_press_touch_report(sg_press *finger, int down, int32_t x, int32_t y, int gesture, uint64_t now_ms) {
  sg_raw_input in;
  /* Spent before the report is read: the second finger may have come in the report that lifts the first. */
  if (gesture && finger->down) finger->spent = 1;
  in = sg_press_touch(finger, down, x, y, now_ms);
  /* And after: when both fingers came down in this one report, the touch that has just begun is already spent. */
  if (gesture && finger->down) finger->spent = 1;
  return in;
}

int sg_press_selects_by_focus(sg_raw_kind kind) { return kind == SG_RAW_SELECT || kind == SG_RAW_BUTTON_LONG; }

int sg_press_focus_refuses(sg_raw_kind kind, int focus_presenting, uint64_t focus_shown_ms, uint64_t down_ms, uint64_t now_ms) {
  if (!sg_press_selects_by_focus(kind)) return 0;
  if (focus_presenting) return 1;
  /* Both are whole milliseconds: a press begun in the millisecond the frame went to the glass may have begun before it,
   * so it is refused too (pressing again chooses). Not known when it began: now, which is after it. */
  if (down_ms) return down_ms <= focus_shown_ms;
  return now_ms < focus_shown_ms;
}

int sg_press_board_screen_had_it(int shown_before, int on_now) { return shown_before || on_now; }

sg_input sg_press_view_input(sg_raw_kind kind) {
  switch (kind) {
    case SG_RAW_SWIPE_NEXT:
    case SG_RAW_SELECT:
    case SG_RAW_BUTTON_LONG: return SG_IN_PRIMARY;
    /* On a screen with two buttons this key is how a keyboard reaches the secondary one; with no focus to move, it
     * is the secondary input itself. */
    case SG_RAW_FOCUS_NEXT:
    case SG_RAW_SWIPE_PREV: return SG_IN_SECONDARY;
    default: return SG_IN_NONE;
  }
}

sg_input sg_press_meaning(sg_raw_kind kind, int has_primary, int has_secondary, int hit, int *focus_secondary) {
  const int buttons = has_primary || has_secondary, two = has_primary && has_secondary;
  /* The focus is only ever on a button that is there. */
  const int on_secondary = *focus_secondary && has_secondary;
  switch (kind) {
    case SG_RAW_FOCUS_NEXT:
      if (two) *focus_secondary = !on_secondary;
      return SG_IN_NONE;
    case SG_RAW_SELECT:
    case SG_RAW_BUTTON_LONG:
      if (!buttons) return SG_IN_NONE;
      return on_secondary ? SG_IN_SECONDARY : SG_IN_PRIMARY;
    case SG_RAW_BUTTON_SHORT:
      if (!buttons) return SG_IN_TAP;
      if (two) *focus_secondary = !on_secondary;
      return SG_IN_NONE;
    case SG_RAW_TAP: return SG_IN_TAP;
    case SG_RAW_HOLD: return SG_IN_HOLD;
    case SG_RAW_TOUCH:
      if (hit == 1 && has_primary) return SG_IN_PRIMARY;
      if (hit == 2 && has_secondary) return SG_IN_SECONDARY;
      return SG_IN_TAP;
    /* A swipe turns views and nothing else: it is never an answer to a question. */
    default: return SG_IN_NONE;
  }
}

void sg_press_queue_push(sg_press_queue *q, sg_raw_input in, uint64_t at_ms) {
  if (in.kind == SG_RAW_NONE) return;
  if (q->count == SG_PRESS_QUEUE) {
    if (in.kind == SG_RAW_HOLD) {
      q->in[(q->head + q->count - 1) % SG_PRESS_QUEUE] = in;
      q->at_ms[(q->head + q->count - 1) % SG_PRESS_QUEUE] = at_ms;
    }
    return;
  }
  q->in[(q->head + q->count) % SG_PRESS_QUEUE] = in;
  q->at_ms[(q->head + q->count) % SG_PRESS_QUEUE] = at_ms;
  q->count++;
}

sg_raw_input sg_press_queue_pop(sg_press_queue *q) {
  while (q->count) {
    sg_raw_input in = q->in[q->head];
    uint64_t at = q->at_ms[q->head];
    q->head = (q->head + 1) % SG_PRESS_QUEUE;
    q->count--;
    /* Made while the screen was black: an answer to nothing, a hold neither. */
    if (at < q->blank_ms) continue;
    if (in.kind == SG_RAW_HOLD || at >= q->shown_ms) return in;
  }
  return none();
}

void sg_press_queue_shown(sg_press_queue *q, uint64_t now_ms) {
  if (now_ms > q->shown_ms) q->shown_ms = now_ms;
}

int32_t sg_touch_place(int32_t raw, int32_t from, int32_t to, int32_t size) {
  int64_t span = (int64_t)to - from, at = (int64_t)raw - from;
  if (span == 0 || size <= 0) return 0;
  /* Counted from `from` in the direction of `to`, whichever way that is. */
  if (span < 0) {
    span = -span;
    at = -at;
  }
  if (at < 0) at = 0;
  if (at > span) at = span;
  return (int32_t)(at * (size - 1) / span);
}

int sg_touch_range_parse(const char *text, int32_t out[4]) {
  int i;
  if (!text) return -1;
  for (i = 0; i < 4; i++) {
    int32_t v = 0;
    int digits = 0;
    while (*text == ' ' || *text == '\t') text++;
    for (; *text >= '0' && *text <= '9'; text++) {
      v = v * 10 + (*text - '0');
      if (++digits > 5) return -1;
    }
    if (digits == 0 || v > 65535) return -1;
    out[i] = v;
  }
  while (*text == ' ' || *text == '\t') text++;
  if (*text || out[0] == out[1] || out[2] == out[3]) return -1;
  return 0;
}

void sg_press_queue_blanked(sg_press_queue *q, uint64_t now_ms) {
  if (now_ms > q->blank_ms) q->blank_ms = now_ms;
  sg_press_queue_shown(q, now_ms);
}

void sg_press_void_before(sg_press *p, uint64_t floor_ms) {
  if (p->down && p->since_ms < floor_ms) p->spent = 1;
}

void sg_press_spend(sg_press *p) {
  if (p->down) p->spent = 1;
}

int sg_press_clocks_turn(sg_press_clocks *c, uint64_t loop_ms, uint64_t press_now_ms) {
  const uint64_t gap = loop_ms > press_now_ms ? loop_ms - press_now_ms : 0;
  int slept = c->known && gap > c->gap_ms + SG_PRESS_SLEEP_SLACK_MS;
  if (slept && press_now_ms > c->floor_ms) c->floor_ms = press_now_ms;
  c->gap_ms = gap;
  c->known = 1;
  return slept;
}

int sg_press_clocks_down(const sg_press_clocks *c, uint64_t loop_ms, uint64_t press_now_ms, uint64_t down_ms, uint64_t *out) {
  uint64_t back;
  *out = 0;
  if (!down_ms) return 0;
  if (down_ms < c->floor_ms) return -1;
  back = press_now_ms > down_ms ? press_now_ms - down_ms : 0;
  /* One millisecond earlier: the two clocks are read in whole milliseconds apart, so loop_ms - press_now_ms can be a
   * millisecond more than the true distance between them, and the press would seem to begin up to a millisecond
   * late. Moved back by one, it is never later than its own millisecond on the loop's clock: a guard counted from it
   * (sg_commit_too_soon) is never shorter than on one clock. */
  back += 1u;
  *out = loop_ms > back ? loop_ms - back : 1;
  return 0;
}
