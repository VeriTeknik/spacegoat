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
}

int sg_sleep_finger(sg_sleep *s, int down, uint64_t now_ms, int *woke) {
  if (woke) *woke = 0;
  if (down) s->quiet_since_ms = now_ms;
  /* The waking touch, until a reading finds the finger lifted; that reading is its too (its lift is no tap). */
  if (s->waking) {
    if (!down) s->waking = 0;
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
