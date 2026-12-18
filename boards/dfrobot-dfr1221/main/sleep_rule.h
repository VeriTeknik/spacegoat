/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * When the screen goes dark (design 6a): only while the status is calm and none of the screens that must stay lit is
 * up, and only once nobody has touched the glass for the limit. Pure: the loop gives it the facts and the times, so it
 * is checked on the host (tests/sleep_rule_test.c).
 */
#ifndef SG_SLEEP_RULE_H
#define SG_SLEEP_RULE_H
#include <stdint.h>

/* What is true on the glass this turn; 0 false, anything else true. */
typedef struct {
  int calm;          /* the status screen stands with the level calm */
  int alert_frame;   /* the frame of a fresh alert is up */
  int pairing;       /* the pairing code is shown */
  int setup_or_menu; /* the setup network has the screen, or is asked for */
  int confirm;       /* a question waits: the company, or the reset */
} sg_sleep_facts;

/* True only when `calm` and none of the others, and nothing touched the glass for `limit_ms` (`idle_ms`). Asked every
 * turn: once it is false the screen is lit again, so a level that leaves calm lights it without a touch. */
int sg_sleep_due(const sg_sleep_facts *f, uint64_t idle_ms, uint64_t limit_ms);
/* True when the screen was dark (`was_dark`): the touch that lights it does nothing else, from the moment it comes
 * down until it lifts. Not a tap, not a swipe, not a part of a five-second hold. */
int sg_sleep_wake_eats_touch(int was_dark);

/*
 * The loop's whole part of it, as one step the host can run: whether the screen is dark, and what becomes of each
 * reading of the finger. The loop gives it the facts after every turn and every reading of the touch controller, and
 * does what it says: the backlight off while sg_sleep_dark, on otherwise; a reading sg_sleep_finger refuses never
 * reaches the press reading (the loop calls sg_press_drop on the finger instead, and sg_press_queue_blanked once when
 * `woke` is set).
 */
typedef struct {
  int dark;                  /* the backlight is off */
  int waking;                /* the finger that lit the screen is still on the glass */
  uint64_t quiet_since_ms;   /* since when the screen has had nothing to say and nobody touched it */
  int unknown;               /* the readings since unknown_since_ms all failed */
  uint64_t unknown_since_ms;
} sg_sleep;

/* What one reading of the touch controller said: the finger is off the glass, on it, or nothing (the reading failed:
 * a bus error, or a controller that sleeps and does not answer, which it does only with nothing on the glass). */
#define SG_FINGER_UP 0
#define SG_FINGER_DOWN 1
#define SG_FINGER_UNKNOWN (-1)
/* While the waking touch is on the glass, readings that fail without a break for this long are taken as its lift: a
 * controller that went to sleep has nothing on it. A shorter run of failures (one bus error under a finger that stays
 * down) says nothing, and the touch is still the waking one. */
#define SG_SLEEP_UNKNOWN_LIFT_MS 1000u

void sg_sleep_init(sg_sleep *s, uint64_t now_ms);
/* One reading of the finger (`reading`: SG_FINGER_UP, SG_FINGER_DOWN or SG_FINGER_UNKNOWN). Returns 1 when the reading
 * goes on to the press reading (an unknown one as "off the glass"), 0 when it is the waking touch's: from the reading
 * that lights a dark screen until one that finds the finger lifted (or SG_SLEEP_UNKNOWN_LIFT_MS of failed readings),
 * so that the touch is no tap, no swipe, no long press and no part of a hold. A failed reading is never taken for the
 * lift: the finger may still be down. `woke` (may be NULL) is set to 1 on the reading that lit the screen, else 0. */
int sg_sleep_finger(sg_sleep *s, int reading, uint64_t now_ms, int *woke);
/* After every turn: dark when sg_sleep_due says so for the time the screen has been quiet, lit at once otherwise (a
 * level that leaves calm lights it without a touch). The limit counts only while the facts are all quiet. */
void sg_sleep_turn(sg_sleep *s, const sg_sleep_facts *f, uint64_t now_ms, uint64_t limit_ms);
int sg_sleep_dark(const sg_sleep *s);
#endif
