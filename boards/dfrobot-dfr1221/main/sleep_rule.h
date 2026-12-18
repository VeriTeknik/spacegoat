/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * When the screen goes dark (design 6a): only while the status is calm and none of the screens that must stay lit is
 * up, and only once nobody has touched the glass for the limit. Pure: the loop gives it the facts and the times, so it
 * is checked on the host (tests/sleep_rule_test.c).
 */
#ifndef SG_SLEEP_RULE_H
#define SG_SLEEP_RULE_H
#include <stdint.h>

#include "press.h"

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
  int lift_unheard;          /* the waking touch ended on silence, not on a reading that found the glass free */
  int light_off;             /* the backlight is physically off (sg_sleep_backlight): lit by the decision, it may
                              * still be off while the panel has not taken the wake frame */
  int just_lit;              /* the light came on after the last reading that worked: a finger that reading finds
                              * down came down while the glass was dark (the panel wait) and is the waking touch */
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
 * goes on to the press reading (sg_finger_reading, below), 0 when it is the waking touch's: from the reading
 * that lights a dark screen until one that finds the finger lifted (or SG_SLEEP_UNKNOWN_LIFT_MS of failed readings),
 * so that the touch is no tap, no swipe, no long press and no part of a hold. A failed reading is never taken for the
 * lift: the finger may still be down. `woke` (may be NULL) is set to 1 on the reading that lit the screen, else 0.
 * What the board cannot tell apart: the controller answers a bus fault and its own sleep (nothing on the glass) the
 * same way, so after SG_SLEEP_UNKNOWN_LIFT_MS of failed readings a finger that stayed down through a bus fault looks
 * like one that lifted. The board takes it as lifted, but not as seen to lift: until a reading finds the glass free,
 * a finger read is taken as that same finger (sg_finger_swallowed sets the press reading's `await_up`), and it only
 * ends itself: no tap (which would silence the reminders of an alert that came up during the silence), no swipe, no
 * hold, nothing that commits. The cost: after a wake the controller sleeps through, the person's next touch ends only
 * itself, and the touch after it acts (rereview 12 of 37: neither history can be told from the other, and the finger
 * that stayed down must not answer a screen that changed under it). */
int sg_sleep_finger(sg_sleep *s, int reading, uint64_t now_ms, int *woke);
/* After every turn: dark when sg_sleep_due says so for the time the screen has been quiet, lit at once otherwise (a
 * level that leaves calm lights it without a touch). The limit counts only while the facts are all quiet. */
void sg_sleep_turn(sg_sleep *s, const sg_sleep_facts *f, uint64_t now_ms, uint64_t limit_ms);
int sg_sleep_dark(const sg_sleep *s);
/* What the loop did to the backlight (`off`: it is off now). Until it is on, the screen is dark to the finger as well:
 * a touch is the waking one (sg_sleep_finger) even when the turn has decided on light, so a finger that comes while a
 * wake waits for the panel (an alert that lit the screen, its frame not taken in 100 ms) answers nothing. */
void sg_sleep_backlight(sg_sleep *s, int off);
/* The board polls the controller: a finger that comes down while the light comes on (inside the panel wait of a
 * successful wake) is first read with the light already on. So the first reading that works after the light came on
 * (sg_sleep_backlight from off to on), when it finds a finger down that is not already the waking touch, makes it the
 * waking touch: consumed through its lift like any other. */
/* Whether a new screen drawn now can count as on the glass (sg_flow_presented): only with the light on. The one
 * successful wake (the frame taken, then the light on) presents it; a panel wait while the light is still off does
 * not. */
int sg_sleep_may_present(const sg_sleep *s);
/* What the loop does with the backlight after the turn's one sleep decision (`dark`), with the light now off
 * (`light_off`): turned off at once when dark; turned on only once the panel has taken the frame drawn for the lit
 * screen (`frame_sent`, sg_panel_wait_sent), so the glass never lights on half of the frame that stood when it went
 * dark. Not sent yet: the light stays off and the next turn asks again (the wake is not lost: the light is still
 * off and the decision still lit). */
typedef enum { SG_BACKLIGHT_KEEP, SG_BACKLIGHT_OFF, SG_BACKLIGHT_ON } sg_backlight_do;
sg_backlight_do sg_backlight_step(int light_off, int dark, int frame_sent);

/* The touch controller's readings, for the press reading (press.h), after sg_sleep_finger let them through. A reading
 * that failed says nothing about a finger that is down: it neither lifts it nor, when the next reading finds it down,
 * starts a new press of it with a later beginning, which would let one finger put down on a new question answer it
 * after the guard (spec/device.md 8.1); and the time it is not heard from does not make it a hold. Only a controller
 * silent for SG_SLEEP_UNKNOWN_LIFT_MS has let it go, as for the touch that lit the screen: the press ends then as if
 * lifted where it was, when the silence began, marked `unconfirmed`: it never answers a committing button. Until a
 * reading then finds the glass free, the finger read again is taken as that same finger, and it only ends itself: no
 * input at all, its hold included (await_up). A finger found lifted after a shorter silence is taken as lifted when
 * the silence began (no hold grows in it). */
typedef struct {
  int unknown;               /* the readings since unknown_since_ms all failed */
  uint64_t unknown_since_ms;
  int await_up; /* a press was ended by silence, and no reading has found the glass free since */
} sg_touch_silence;
/* One reading (`reading`: SG_FINGER_UP, SG_FINGER_DOWN or SG_FINGER_UNKNOWN; `x`, `y` only when down): what the press
 * reading makes of it (sg_press_touch). */
sg_raw_input sg_finger_reading(sg_press *finger, sg_touch_silence *s, int reading, int32_t x, int32_t y, uint64_t now_ms);
/* After it, every reading: the hold of a finger heard from at the last reading (sg_press_tick); none while the
 * controller is silent. */
sg_raw_input sg_finger_tick(sg_press *finger, const sg_touch_silence *s, uint64_t now_ms);
/* A reading sg_sleep_finger kept from the press reading (the waking touch): it is still a reading of the glass. One
 * that worked ends a silence, as in sg_finger_reading; one that finds the glass free ends `await_up` too, so a press
 * a silence ended on the lit screen before it went dark does not make the next real press unconfirmed. The waking
 * touch ended on silence (`lift_unheard`): the glass was not found free, and `await_up` is set until it is. */
void sg_finger_swallowed(sg_touch_silence *s, sg_sleep *sl, int reading);
#endif
