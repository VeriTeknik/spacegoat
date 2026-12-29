/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * When the screen goes dark (spec/device.md 8.5). The rule itself is the core's (sg_dark, sg/core.h): the settings'
 * period (`screenOff`, 0 never) and quiet time, the last input and the moment the screen became calm. What is this
 * board's stays here: which of its screens are calm, the touch that lights a dark screen, the backlight step, the panel
 * wait, and the touch controller kept awake and opened. Pure: the loop gives it the facts and the times, so it is
 * checked on the host (tests/sleep_rule_test.c).
 */
#ifndef SG_SLEEP_RULE_H
#define SG_SLEEP_RULE_H
#include <stdint.h>

#include "press.h"
#include "sg/core.h"

/* What is true on the glass this turn; 0 false, anything else true. */
typedef struct {
  int calm;          /* the status screen stands with the level calm */
  int alert_frame;   /* the frame of a fresh alert is up */
  int pairing;       /* the pairing code is shown */
  int setup_or_menu; /* the setup network has the screen, or is asked for */
  int confirm;       /* a question waits: the company, or the reset */
} sg_sleep_facts;

/* Whether the screen is calm in the sense of 8.5: `calm` and none of the others. The core's rule (sg_dark) is judged on
 * this; anything that is not calm lights the screen in the turn that learns it. */
int sg_sleep_calm(const sg_sleep_facts *f);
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
  sg_dark rule;              /* the core's rule and its bookkeeping: when the screen became calm, the last input */
  int finger_down;           /* the last answered reading found a finger: a DOWN after it, an unanswered reading
                              * between them or not, is that same finger and no new input */
  int lift_unheard;          /* the waking touch ended on an unanswered reading, not on one that found the glass free */
  int light_off;             /* the backlight is physically off (sg_sleep_backlight): lit by the decision, it may
                              * still be off while the panel has not taken the wake frame */
  int just_lit;              /* the light came on after the last reading that worked: a finger that reading finds
                              * down came down while the glass was dark (the panel wait) and is the waking touch */
  int just_lit_timed;        /* just_lit has its first reading's time (just_lit_ms): it holds SG_SLEEP_JUST_LIT_MS */
  uint64_t just_lit_ms;
} sg_sleep;

/* How long after the light came on a finger first read down is still the one that came on the dark glass. A finger
 * that comes down during the panel wait wakes a sleeping controller, which answers at the next poll; past this, a
 * controller that has not answered since a wake without a touch (it sleeps while nothing touches it) is no sign of a
 * finger, and its first touch is an ordinary one on a lit screen, not a waking one (8.5). */
#define SG_SLEEP_JUST_LIT_MS 200u

/* What one reading of the touch controller said: the finger is off the glass, on it, or nothing (the reading failed:
 * a bus error, or a controller that sleeps and does not answer). */
#define SG_FINGER_UP 0
#define SG_FINGER_DOWN 1
#define SG_FINGER_UNKNOWN (-1)

/* Lit, and no input since the device started (in the quiet time a calm screen is then dark at once). */
void sg_sleep_init(sg_sleep *s, uint64_t now_ms);
/* One reading of the finger (`reading`: SG_FINGER_UP, SG_FINGER_DOWN or SG_FINGER_UNKNOWN). A finger that comes down
 * is an input of 8.5, timed when it began (the reading that first finds it); the waking touch is one too. A finger
 * still down from before the screen went dark is no new input: it lights nothing and answers nothing until it lifts,
 * and only a new touch lights the screen. Returns 1 when the reading
 * goes on to the press reading (sg_finger_reading, below), 0 when it is the waking touch's: from the reading that
 * lights a dark screen until one that finds the finger lifted, so that the touch is no tap, no swipe, no long press and
 * no part of a hold. `woke` (may be NULL) is set to 1 on the reading that lit the screen, else 0. A reading the
 * controller does not answer ends the waking touch too, but not as a lift (`lift_unheard`): the finger may still be
 * down, and until a reading finds the glass free it answers nothing (sg_finger_swallowed sets the press reading's
 * `await_up`). */
int sg_sleep_finger(sg_sleep *s, int reading, uint64_t now_ms, int *woke);
/* After every turn: dark exactly when the core's rule says so (sg_dark_step) for whether the screen is calm
 * (sg_sleep_calm) and the settings in force (`settings`, sg_flow_settings; NULL: the defaults, which never darken a
 * screen outside the quiet time). Lit at once otherwise: a level that leaves calm, the quiet time ending, or a period
 * that no longer holds lights it without a touch. No change of settings and no new calm answer starts a count again. */
void sg_sleep_turn(sg_sleep *s, const sg_sleep_facts *f, const sg_device_settings *settings, uint64_t now_ms);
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

/* The touch controller's readings, for the press reading (press.h), after sg_sleep_finger let them through. The plain
 * rule (spec/device.md 8.1): a press the controller did not answer for, even once, does nothing. A reading that fails
 * while a finger is down ends that press with no input of any kind (no tap, no swipe, no hold, nothing that commits
 * or silences an alert), and until a reading finds the glass free (`await_up`) the finger read again is taken as that
 * same one and does nothing either. A reading that finds no finger always ends `await_up`: the controller is kept
 * awake while the screen is lit (sg_touch_keeper), so its next answer after the finger lifts says so. No time decides
 * any of it. */
typedef struct {
  int await_up; /* an unanswered reading ended a press, and no reading has found the glass free since */
} sg_touch_silence;
/* One reading (`reading`: SG_FINGER_UP, SG_FINGER_DOWN or SG_FINGER_UNKNOWN; `x`, `y` only when down): what the press
 * reading makes of it (sg_press_touch). */
sg_raw_input sg_finger_reading(sg_press *finger, sg_touch_silence *s, int reading, int32_t x, int32_t y, uint64_t now_ms);
/* After it, every reading: the hold of the finger (sg_press_tick); none while `await_up`. */
sg_raw_input sg_finger_tick(sg_press *finger, const sg_touch_silence *s, uint64_t now_ms);
/* A reading sg_sleep_finger kept from the press reading (the waking touch): it is still a reading of the glass. One
 * that finds the glass free ends `await_up`; a waking touch that ended on an unanswered reading (`lift_unheard`) sets
 * it. */
void sg_finger_swallowed(sg_touch_silence *s, sg_sleep *sl, int reading);

/*
 * Keeping the touch controller awake while the screen is lit (spec/device.md 8.5). The CST816 goes to sleep by itself
 * when nothing touches it for a moment and then answers no reading: a finger lifted just before that is never seen to
 * lift, and that silence cannot be told from a fault on the bus. So while the screen is lit its auto-sleep is off
 * (register 0xFE, DisAutoSleep, non-zero): it answers every reading, a lift is a reading that finds no finger, and a
 * silence is a fault. While the screen is dark its auto-sleep is on again: a touch still wakes it and its reading
 * lights the screen (the driver polls, as before). A write is verified by reading the register back; a write or a
 * read-back that fails is a fault the loop logs, and the next reading that works tries again. The controller may
 * have reset and lost the setting, so it is written again on every wake and checked again every
 * SG_TOUCH_AWAKE_RECHECK_MS while lit. Writes go only on a turn whose reading worked: a controller that does not answer
 * takes no write.
 */
#define SG_TOUCH_AWAKE_RECHECK_MS 10000u
typedef struct {
  int known;           /* the setting was read back after the last write */
  int awake;           /* what was read back: auto-sleep off */
  uint64_t checked_ms; /* when it was last read back */
  unsigned failures;   /* writes or read-backs that failed since the last that worked */
} sg_touch_keeper;
/* Every reading, before sg_touch_keeper_want: one the controller did not answer while the screen is lit
 * (`lit`) may mean it reset and lost the setting, so what was read back is forgotten and the next reading that works
 * writes it again and reads it back. One extra write per glitch; no time decides it. */
void sg_touch_keeper_heard(sg_touch_keeper *k, int lit, int reading_worked);
/* What to write this turn: 1 auto-sleep off (lit), 0 on (dark), -1 nothing. `lit`: the screen is lit by the decision
 * (sg_sleep_dark false); `reading_worked`: this turn's reading of the controller was answered. */
int sg_touch_keeper_want(const sg_touch_keeper *k, int lit, int reading_worked, uint64_t now_ms);
/* The write of `wrote` (sg_touch_keeper_want's answer) and its read-back: `ok` when both worked and the register
 * reads back as written. */
void sg_touch_keeper_done(sg_touch_keeper *k, int wrote, int ok, uint64_t now_ms);
/* The screen woke (or the controller was reset): the setting is written again whatever was read before. */
void sg_touch_keeper_forget(sg_touch_keeper *k);

/*
 * Opening the touch controller (sg_touch_start), until it is open. A start that fails (the bus cannot be made, the
 * device not added) is tried again every SG_TOUCH_START_RETRY_MS, never given up on: one failure at boot must not
 * leave the device without touch until it restarts. Its failures are counted apart from failed readings and from the
 * keeper's: the loop logs the first of a run and the start that ends it, not every try.
 */
#define SG_TOUCH_START_RETRY_MS 1500u
typedef struct {
  int open;          /* the last start worked; readings go to the controller */
  uint64_t next_ms;  /* when to try again */
  unsigned failures; /* starts that failed since the last that worked */
} sg_touch_starter;
/* Whether to call sg_touch_start now: not open, and the time to try again has come (at once the first time). */
int sg_touch_starter_due(const sg_touch_starter *s, uint64_t now_ms);
/* What became of the start: what the loop logs. */
typedef enum { SG_TOUCH_START_QUIET, SG_TOUCH_START_FAILING, SG_TOUCH_START_OPENED } sg_touch_start_note;
/* SG_TOUCH_START_FAILING for the first failure of a run, SG_TOUCH_START_OPENED for a start that works (the loop then
 * sets the controller up as at boot), SG_TOUCH_START_QUIET for a failure that is not the first. */
sg_touch_start_note sg_touch_starter_done(sg_touch_starter *s, int ok, uint64_t now_ms);
/* The controller was just opened (every SG_TOUCH_START_OPENED, the first at boot included): a finger already on the
 * glass came down while no reading could see it, on a screen that may since have changed ("Pair again", an alert). It
 * is taken as a press the controller did not answer for: no press is held, and nothing is taken until a reading finds
 * the glass free (`await_up`). The controller, just reset and kept awake, reports no finger at its first answer when
 * there is none, so this costs nothing then. A dark screen's waking touch is still the waking touch (sg_sleep_finger),
 * and its lift ends this as well. */
void sg_touch_opened(sg_touch_silence *s, sg_press *finger);
#endif
