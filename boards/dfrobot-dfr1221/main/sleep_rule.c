/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sleep_rule.h"

#include <stddef.h>

int sg_sleep_calm(const sg_sleep_facts *f) {
  if (!f || !f->calm) return 0;
  return !(f->alert_frame || f->pairing || f->setup_or_menu || f->confirm);
}

int sg_sleep_wake_eats_touch(int was_dark) { return was_dark != 0; }

void sg_sleep_init(sg_sleep *s, uint64_t now_ms) {
  s->dark = 0;
  s->waking = 0;
  s->lift_unheard = 0;
  s->light_off = 0;
  s->just_lit = 0;
  s->just_lit_timed = 0;
  s->just_lit_ms = 0;
  s->finger_down = 0;
  sg_dark_init(&s->rule);
  (void)now_ms;
}

int sg_sleep_finger(sg_sleep *s, int reading, uint64_t now_ms, int *woke) {
  const int down = reading == SG_FINGER_DOWN;
  /* An input begins at the reading that first finds the finger, and that is its time (8.5). A reading that was not
   * answered is no lift: the finger read after it is the same one until a reading finds the glass free (8.1), as the
   * press reading's await_up has it, so it starts no count again. */
  const int began = down && !s->finger_down;
  if (woke) *woke = 0;
  if (began) sg_dark_input(&s->rule, now_ms);
  if (reading != SG_FINGER_UNKNOWN) {
    s->finger_down = down;
  } else if (s->dark || s->light_off) {
    /* Dark, the controller sleeps by itself (sg_touch_keeper), and it sleeps only when nothing touches it: its silence
     * there is no finger, so the next touch is a new one and lights the screen. Lit, it is kept awake and a silence is
     * a fault that says nothing about the finger. */
    s->finger_down = 0;
  }
  /* Only near the light coming on: a lit screen a controller left silent for longer (a wake without a touch, the
   * controller asleep since nothing touched it) takes its first touch as an ordinary one. */
  if (s->just_lit) {
    if (!s->just_lit_timed) {
      s->just_lit_timed = 1;
      s->just_lit_ms = now_ms;
    } else if (now_ms >= s->just_lit_ms && now_ms - s->just_lit_ms > SG_SLEEP_JUST_LIT_MS) {
      s->just_lit = 0;
    }
  }
  /* The first reading that works since the light came on: a finger it finds down came down on a dark glass. */
  if (s->just_lit && reading != SG_FINGER_UNKNOWN) {
    s->just_lit = 0;
    if (down && !s->waking) {
      s->waking = 1;
      return 0;
    }
  }
  /* The waking touch, until a reading finds the finger lifted; that reading is its too (its lift is no tap). A reading
   * the controller did not answer ends it too, but not as a lift: the finger may still be down, and until a reading
   * finds the glass free it answers nothing (lift_unheard, then the press reading's await_up). */
  if (s->waking) {
    if (reading == SG_FINGER_UP) {
      s->waking = 0;
    } else if (reading == SG_FINGER_UNKNOWN) {
      s->waking = 0;
      s->lift_unheard = 1;
      /* No reading since the light came on found a new finger, so none is left to take. */
      s->just_lit = 0;
    }
    return 0;
  }
  /* Dark by the decision, or still dark on the glass: a wake whose frame the panel has not taken yet. */
  if (down && sg_sleep_wake_eats_touch(s->dark || s->light_off)) {
    if (!began) {
      /* A finger that was already down when the screen went dark is no new input: it lights nothing, and it answers
       * nothing until it lifts (taken as the waking touch's, without the wake). Only a new touch lights the screen. */
      s->waking = 1;
      return 0;
    }
    /* A new touch on the dark glass: an input, timed above, which keeps the quiet time from darkening it again in
     * this very turn. */
    s->dark = 0;
    s->waking = 1;
    if (woke) *woke = 1;
    return 0;
  }
  return 1;
}

void sg_sleep_turn(sg_sleep *s, const sg_sleep_facts *f, const sg_device_settings *settings, uint64_t now_ms) {
  /* The period counts from the later of the last input and the moment the screen became calm (the core keeps both):
   * a level back to calm after an hour of alerts gets its own period. */
  s->dark = sg_dark_step(&s->rule, sg_sleep_calm(f), settings, now_ms);
}

int sg_sleep_dark(const sg_sleep *s) { return s->dark; }

void sg_sleep_backlight(sg_sleep *s, int off) {
  if (s->light_off && !off) {
    s->just_lit = 1;
    s->just_lit_timed = 0;
  }
  if (off) s->just_lit = 0;
  s->light_off = off ? 1 : 0;
}

int sg_sleep_may_present(const sg_sleep *s) { return !s->dark && !s->light_off; }

sg_backlight_do sg_backlight_step(int light_off, int dark, int frame_sent) {
  if (dark) return light_off ? SG_BACKLIGHT_KEEP : SG_BACKLIGHT_OFF;
  if (!light_off) return SG_BACKLIGHT_KEEP;
  return frame_sent ? SG_BACKLIGHT_ON : SG_BACKLIGHT_KEEP;
}

sg_raw_input sg_finger_reading(sg_press *finger, sg_touch_silence *s, int reading, int32_t x, int32_t y, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  sg_raw_input in;
  int same_finger;
  if (reading == SG_FINGER_UNKNOWN) {
    /* A press the controller did not answer for, even once, does nothing: it ends here with no input, and the finger
     * read again is that same one until a reading finds the glass free. */
    if (finger->down) {
      sg_press_drop(finger);
      s->await_up = 1;
    }
    return none;
  }
  same_finger = s->await_up;
  in = sg_press_touch(finger, reading == SG_FINGER_DOWN, x, y, now_ms);
  if (reading == SG_FINGER_UP) s->await_up = 0;
  return same_finger ? none : in;
}

sg_raw_input sg_finger_tick(sg_press *finger, const sg_touch_silence *s, uint64_t now_ms) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0, 0, 0};
  sg_raw_input in = sg_press_tick(finger, now_ms);
  /* Held, the finger an unanswered reading ended is no hold either. */
  return s->await_up ? none : in;
}

void sg_finger_swallowed(sg_touch_silence *s, sg_sleep *sl, int reading) {
  if (sl->lift_unheard) {
    /* The waking touch ended on an unanswered reading: the finger may still be down, and it answers nothing until a
     * reading finds the glass free. */
    sl->lift_unheard = 0;
    s->await_up = 1;
  }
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

void sg_touch_keeper_heard(sg_touch_keeper *k, int lit, int reading_worked) {
  if (lit && !reading_worked) k->known = 0;
}

int sg_touch_starter_due(const sg_touch_starter *s, uint64_t now_ms) { return !s->open && now_ms >= s->next_ms; }

sg_touch_start_note sg_touch_starter_done(sg_touch_starter *s, int ok, uint64_t now_ms) {
  if (ok) {
    s->open = 1;
    s->failures = 0;
    return SG_TOUCH_START_OPENED;
  }
  s->open = 0;
  s->next_ms = now_ms + SG_TOUCH_START_RETRY_MS;
  return ++s->failures == 1u ? SG_TOUCH_START_FAILING : SG_TOUCH_START_QUIET;
}

void sg_touch_opened(sg_touch_silence *s, sg_press *finger) {
  sg_press_drop(finger);
  s->await_up = 1;
}
