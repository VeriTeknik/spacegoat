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
  s->lift_unheard = 0;
  s->light_off = 0;
  s->just_lit = 0;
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
  /* The first reading that works since the light came on: a finger it finds down came down on a dark glass. */
  if (s->just_lit && reading != SG_FINGER_UNKNOWN) {
    s->just_lit = 0;
    if (down && !s->waking) {
      s->waking = 1;
      return 0;
    }
  }
  /* The waking touch, until a reading finds the finger lifted; that reading is its too (its lift is no tap). A reading
   * that failed is not that one: the finger may still be down, and the next reading that works would start a press of
   * it. Only a controller silent for SG_SLEEP_UNKNOWN_LIFT_MS has let it go. */
  if (s->waking) {
    if (reading == SG_FINGER_UP) s->waking = 0;
    else if (reading == SG_FINGER_UNKNOWN && now_ms >= s->unknown_since_ms && now_ms - s->unknown_since_ms >= SG_SLEEP_UNKNOWN_LIFT_MS) {
      s->waking = 0;
      s->lift_unheard = 1;
      /* The silence was its lift: no reading since the light came on found a new finger, so none is left to take. */
      s->just_lit = 0;
    }
    return 0;
  }
  /* Dark by the decision, or still dark on the glass: a wake whose frame the panel has not taken yet. */
  if (down && sg_sleep_wake_eats_touch(s->dark || s->light_off)) {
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

void sg_sleep_backlight(sg_sleep *s, int off) {
  if (s->light_off && !off) s->just_lit = 1;
  if (off) s->just_lit = 0;
  s->light_off = off ? 1 : 0;
}

int sg_sleep_may_present(const sg_sleep *s) { return !s->dark && !s->light_off; }

sg_backlight_do sg_backlight_step(int light_off, int dark, int frame_sent) {
  if (dark) return light_off ? SG_BACKLIGHT_KEEP : SG_BACKLIGHT_OFF;
  if (!light_off) return SG_BACKLIGHT_KEEP;
  return frame_sent ? SG_BACKLIGHT_ON : SG_BACKLIGHT_KEEP;
}

/* A finger down through a silence of SG_SLEEP_UNKNOWN_LIFT_MS: the controller is kept awake while the screen is lit,
 * so that silence is a fault and the finger may still be down. The press ends then, answering nothing, and until a
 * reading finds the glass free the finger read again is that same one (await_up). Asked of every reading, the one that
 * worked included: a silence is as long when the reading that ends it works as when it fails. */
static int silence_ends_the_press(sg_press *finger, sg_touch_silence *s, uint64_t now_ms) {
  if (!s->unknown || !finger->down || now_ms < s->unknown_since_ms || now_ms - s->unknown_since_ms < SG_SLEEP_UNKNOWN_LIFT_MS)
    return 0;
  (void)sg_press_touch(finger, 0, finger->x, finger->y, s->unknown_since_ms);
  s->await_up = 1;
  return 1;
}

sg_raw_input sg_finger_reading(sg_press *finger, sg_touch_silence *s, int reading, int32_t x, int32_t y, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  if (reading != SG_FINGER_UNKNOWN) {
    sg_raw_input in;
    /* The silence this reading ends, measured before the reading is taken: a second of it ended the press, whether
     * the finger is read down again (the same finger) or lifted (its lift, never a tap). */
    (void)silence_ends_the_press(finger, s, now_ms);
    /* The finger a silence ended, read again before the glass was seen free: it may be the same finger, put down on a
     * screen that may since have changed (an alert came in during the silence). It only ends itself. */
    const int same_finger = s->await_up;
    /* A finger found lifted after a silence was last heard down when the silence began: it was held until then at
     * most, so a hold is measured to that moment, not to this reading. */
    const int lifted_unheard = s->unknown && reading == SG_FINGER_UP && finger->down;
    const uint64_t at = lifted_unheard ? s->unknown_since_ms : now_ms;
    /* Lifted somewhere in the silence, and the silence reaches the hold: it may have been a hold as well as a touch.
     * Neither is known, so it is a touch that commits nothing. */
    const int unconfirmed =
        s->await_up || (lifted_unheard && !finger->spent && now_ms >= finger->since_ms && now_ms - finger->since_ms >= SG_PRESS_HOLD_MS);
    s->unknown = 0;
    in = sg_press_touch(finger, reading == SG_FINGER_DOWN, x, y, at);
    /* After a press the silence ended, the finger may never have left the glass: whatever it does before a reading
     * finds the glass free is that same finger's, and commits nothing; the reading that finds it free ends this. */
    if (in.kind != SG_RAW_NONE && unconfirmed) in.unconfirmed = 1;
    if (reading == SG_FINGER_UP) s->await_up = 0;
    return same_finger ? none : in;
  }
  if (!s->unknown) {
    s->unknown = 1;
    s->unknown_since_ms = now_ms;
  }
  /* The press ends here, answering nothing: not even a tap that commits nothing (it would silence an alert's
   * reminders). */
  (void)silence_ends_the_press(finger, s, now_ms);
  return none;
}

sg_raw_input sg_finger_tick(sg_press *finger, const sg_touch_silence *s, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  sg_raw_input in;
  if (s->unknown) return none;
  in = sg_press_tick(finger, now_ms);
  /* Held, the finger a silence ended is no hold either (sg_finger_reading). */
  if (s->await_up) return none;
  return in;
}

void sg_finger_swallowed(sg_touch_silence *s, sg_sleep *sl, int reading) {
  if (sl->lift_unheard) {
    /* The waking touch ended unheard: the finger may still be down, and what it does next commits nothing until a
     * reading finds the glass free (sg_finger_reading). */
    sl->lift_unheard = 0;
    s->await_up = 1;
  }
  if (reading == SG_FINGER_UNKNOWN) return;
  s->unknown = 0;
  if (reading == SG_FINGER_UP) s->await_up = 0;
}

int sg_touch_keeper_want(const sg_touch_keeper *k, int lit, int reading_worked, uint64_t now_ms) {
  const int target = lit ? 1 : 0;
  if (!reading_worked) return -1;
  if (!k->known || k->awake != target) return target;
  if (lit && now_ms >= k->checked_ms && now_ms - k->checked_ms >= SG_TOUCH_AWAKE_RECHECK_MS) return 1;
  return -1;
}

void sg_touch_keeper_done(sg_touch_keeper *k, int wrote, int ok, uint64_t now_ms) {
  if (!ok) {
    k->known = 0;
    k->failures++;
    return;
  }
  k->known = 1;
  k->awake = wrote ? 1 : 0;
  k->checked_ms = now_ms;
  k->failures = 0;
}

void sg_touch_keeper_forget(sg_touch_keeper *k) { k->known = 0; }

void sg_touch_keeper_heard(sg_touch_keeper *k, int lit, int reading_worked, uint64_t now_ms) {
  if (reading_worked) {
    k->silent = 0;
    return;
  }
  if (!k->silent) {
    k->silent = 1;
    k->silent_since_ms = now_ms;
  }
  if (lit && now_ms >= k->silent_since_ms && now_ms - k->silent_since_ms >= SG_TOUCH_KEEPER_SILENT_MS) k->known = 0;
}
