/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "press.h"

static sg_raw_input none(void) {
  sg_raw_input in = {SG_RAW_NONE, 0, 0};
  return in;
}
static sg_raw_input of(sg_raw_kind kind) {
  sg_raw_input in = {kind, 0, 0};
  return in;
}

static void begin(sg_press *p, uint64_t now_ms) {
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
  return of(SG_RAW_HOLD);
}

sg_raw_input sg_press_keyboard(sg_press *hold_key, sg_key_class key, int value, uint64_t now_ms) {
  if (key == SG_KEYC_HOLD) {
    if (value == 1) begin(hold_key, now_ms);
    if (value == 0) sg_press_drop(hold_key);
    return none();
  }
  /* Only the moment a key goes down counts: a repeat is the same press. */
  if (value != 1) return none();
  switch (key) {
    case SG_KEYC_FOCUS: return of(SG_RAW_FOCUS_NEXT);
    case SG_KEYC_SELECT: return of(SG_RAW_SELECT);
    case SG_KEYC_TAP: return of(SG_RAW_TAP);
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
    if (held >= SG_PRESS_HOLD_MS) return of(SG_RAW_HOLD);
    return of(held < SG_PRESS_LONG_MS ? SG_RAW_BUTTON_SHORT : SG_RAW_BUTTON_LONG);
  }
  return none();
}

sg_raw_input sg_press_touch(sg_press *finger, int down, int32_t x, int32_t y, uint64_t now_ms) {
  if (down) {
    if (!finger->down) begin(finger, now_ms);
    finger->x = x;
    finger->y = y;
    return none();
  }
  {
    sg_raw_input in = {SG_RAW_TOUCH, finger->x, finger->y};
    int was_down = finger->down, spent = finger->spent;
    uint64_t held = held_for(finger, now_ms);
    sg_press_drop(finger);
    if (!was_down || spent) return none();
    return held >= SG_PRESS_HOLD_MS ? of(SG_RAW_HOLD) : in;
  }
}
