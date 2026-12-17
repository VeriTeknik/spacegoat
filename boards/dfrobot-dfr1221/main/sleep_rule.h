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
#endif
