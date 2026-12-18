/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sleep_rule.h"

#include <stddef.h>

int sg_sleep_due(const sg_sleep_facts *f, uint64_t idle_ms, uint64_t limit_ms) {
  if (!f || !f->calm) return 0;
  if (f->alert_frame || f->pairing || f->setup_or_menu || f->confirm) return 0;
  return idle_ms >= limit_ms;
}

int sg_sleep_wake_eats_touch(int was_dark) { return was_dark != 0; }

void sg_sleep_init(sg_sleep *s, uint64_t now_ms) {
  s->dark = 0;
  s->waking = 0;
  s->quiet_since_ms = now_ms;
  s->unknown = 0;
  s->unknown_since_ms = now_ms;
}

int sg_sleep_finger(sg_sleep *s, int reading, uint64_t now_ms, int *woke) {
  const int down = reading == SG_FINGER_DOWN;
  if (woke) *woke = 0;
  if (reading != SG_FINGER_UNKNOWN) {
    s->unknown = 0;
  } else if (!s->unknown) {
    s->unknown = 1;
    s->unknown_since_ms = now_ms;
  }
  if (down) s->quiet_since_ms = now_ms;
  /* The waking touch, until a reading finds the finger lifted; that reading is its too (its lift is no tap). A reading
   * that failed is not that one: the finger may still be down, and the next reading that works would start a press of
   * it. Only a controller silent for SG_SLEEP_UNKNOWN_LIFT_MS has let it go. */
  if (s->waking) {
    if (reading == SG_FINGER_UP) s->waking = 0;
    else if (reading == SG_FINGER_UNKNOWN && now_ms >= s->unknown_since_ms && now_ms - s->unknown_since_ms >= SG_SLEEP_UNKNOWN_LIFT_MS)
      s->waking = 0;
    return 0;
  }
  if (down && sg_sleep_wake_eats_touch(s->dark)) {
    s->dark = 0;
    s->waking = 1;
    if (woke) *woke = 1;
    return 0;
  }
  return 1;
}

void sg_sleep_turn(sg_sleep *s, const sg_sleep_facts *f, uint64_t now_ms, uint64_t limit_ms) {
  /* The limit counts only while the screen has nothing to say: whatever the time, a turn that is not quiet starts it
   * again, so a level back to calm after an hour of alerts gets its own limit. */
  if (!sg_sleep_due(f, UINT64_MAX, 0)) s->quiet_since_ms = now_ms;
  s->dark = sg_sleep_due(f, now_ms >= s->quiet_since_ms ? now_ms - s->quiet_since_ms : 0, limit_ms);
}

int sg_sleep_dark(const sg_sleep *s) { return s->dark; }

sg_raw_input sg_finger_reading(sg_press *finger, sg_touch_silence *s, int reading, int32_t x, int32_t y, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  if (reading != SG_FINGER_UNKNOWN) {
    s->unknown = 0;
    return sg_press_touch(finger, reading == SG_FINGER_DOWN, x, y, now_ms);
  }
  if (!s->unknown) {
    s->unknown = 1;
    s->unknown_since_ms = now_ms;
  }
  if (finger->down && now_ms >= s->unknown_since_ms && now_ms - s->unknown_since_ms >= SG_SLEEP_UNKNOWN_LIFT_MS) {
    /* No lift was seen: the press may answer a button that commits nothing, never one that commits. */
    sg_raw_input in = sg_press_touch(finger, 0, finger->x, finger->y, s->unknown_since_ms);
    if (in.kind != SG_RAW_NONE) in.unconfirmed = 1;
    return in;
  }
  return none;
}

sg_raw_input sg_finger_tick(sg_press *finger, const sg_touch_silence *s, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  if (s->unknown) return none;
  return sg_press_tick(finger, now_ms);
}
