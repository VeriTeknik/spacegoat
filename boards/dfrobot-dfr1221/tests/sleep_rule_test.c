/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of when the screen goes dark (../main/sleep_rule.c, plan Review Focus 1 and 2): only while the status is
 * calm and no alert frame, pairing, setup network, menu or question is up, and only after the limit; a level that
 * leaves calm lights it again without a touch; and the touch that wakes a dark screen does nothing else, also when a
 * reading under it fails (a failed reading is not its lift; a controller silent for a second is). Any other finger is
 * treated the same way by the press reading (sg_finger_reading): a failed reading neither lifts it nor starts it again.
 * The loop's step (sg_sleep_*) is run here as app_main.c runs it, a reading every 20 ms through the shared press
 * reading (../../common/lvgl/src/press.c), so what the person did is seen as the inputs the loop would take.
 * Build: from boards/dfrobot-dfr1221,
 *   cc -std=c11 -Wall -Wextra -Werror -I main -I ../common/lvgl/src -I ../../core/include \
 *     -I ../../core/third_party/monocypher tests/sleep_rule_test.c main/sleep_rule.c ../common/lvgl/src/press.c, every
 *     ../../core/src .c and ../../core/third_party/monocypher .c, -lm -o /tmp/sleep_rule_test && /tmp/sleep_rule_test
 */
#include <stdio.h>
#include <string.h>

/* The brief's checks are asserts: never compiled away. */
#undef NDEBUG
#include <assert.h>

#include "press.h"
#include "sleep_rule.h"

static int failures, checks;

#define CHECK(name, cond)                                          \
  do {                                                             \
    checks++;                                                      \
    if (!(cond)) {                                                 \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                  \
    }                                                              \
  } while (0)

#define TURN_MS 20u
#define LIMIT_MS 600000u

/* The loop around the step, as app_main.c has it: the finger's readings, the press reading and its queue, and the
 * facts the turn would find. */
typedef struct {
  sg_sleep sleep;
  sg_press finger;
  sg_touch_silence silence;
  sg_press_queue queue;
  sg_sleep_facts facts;
  uint64_t now;
  unsigned inputs[16]; /* the inputs the loop took, by kind */
  unsigned taken;
  unsigned unconfirmed; /* inputs taken whose end was not seen */
  int ever_dark;
} rig;

static void rig_init(rig *r) {
  memset(r, 0, sizeof *r);
  r->facts.calm = 1;
  r->now = 1000;
  sg_sleep_init(&r->sleep, r->now);
}

/* One turn: a reading of the finger (SG_FINGER_UP, SG_FINGER_DOWN or SG_FINGER_UNKNOWN for one that failed), the
 * input the turn takes, then the step's turn. As read_finger in app_main.c: a failed reading reaches the press
 * reading through sg_finger_reading, and the hold through sg_finger_tick. */
static void step(rig *r, int reading, int32_t x, int32_t y) {
  int woke = 0;
  sg_raw_input in;
  r->now += TURN_MS;
  if (sg_sleep_finger(&r->sleep, reading, r->now, &woke)) {
    in = sg_finger_reading(&r->finger, &r->silence, reading, x, y, r->now);
    if (in.kind != SG_RAW_NONE) sg_press_queue_push(&r->queue, in, r->now);
    in = sg_finger_tick(&r->finger, &r->silence, r->now);
    if (in.kind != SG_RAW_NONE) sg_press_queue_push(&r->queue, in, r->now);
  } else {
    sg_press_drop(&r->finger);
    sg_finger_swallowed(&r->silence, &r->sleep, reading);
    if (woke) sg_press_queue_blanked(&r->queue, r->now);
  }
  in = sg_press_queue_pop(&r->queue);
  if (in.kind != SG_RAW_NONE) {
    r->taken++;
    if (in.unconfirmed) r->unconfirmed++;
    if ((unsigned)in.kind < 16u) r->inputs[in.kind]++;
  }
  sg_sleep_turn(&r->sleep, &r->facts, r->now, LIMIT_MS);
  if (sg_sleep_dark(&r->sleep)) r->ever_dark = 1;
}

static void run(rig *r, uint64_t ms, int down) {
  uint64_t until = r->now + ms;
  while (r->now < until) step(r, down, 100, 100);
}

/* Calm and untouched past the limit: dark. */
static void go_dark(rig *r) {
  run(r, LIMIT_MS + 1000u, 0);
}

static void waking_hold_does_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  CHECK("waking hold: dark before", sg_sleep_dark(&r.sleep));
  run(&r, 6000, 1);
  CHECK("waking hold: lit at once", !sg_sleep_dark(&r.sleep));
  run(&r, 1000, 0);
  CHECK("waking hold: no input at all", r.taken == 0);
  CHECK("waking hold: no setup hold", r.inputs[SG_RAW_HOLD] == 0);
  CHECK("waking hold: no press", r.inputs[SG_RAW_TOUCH] == 0);
  CHECK("waking hold: no long press", r.inputs[SG_RAW_BUTTON_LONG] == 0 && r.inputs[SG_RAW_BUTTON_SHORT] == 0);
  CHECK("waking hold: still lit after", !sg_sleep_dark(&r.sleep));
}

static void waking_tap_does_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, 1);
  run(&r, 200, 0);
  CHECK("waking tap: lit", !sg_sleep_dark(&r.sleep));
  CHECK("waking tap: no input", r.taken == 0);
}

static void waking_swipe_does_nothing(void) {
  rig r;
  int i;
  rig_init(&r);
  go_dark(&r);
  for (i = 0; i < 10; i++) step(&r, 1, 300 - 20 * i, 180);
  run(&r, 200, 0);
  CHECK("waking swipe: no input", r.taken == 0);
}

static void next_touch_acts(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, 1);
  run(&r, 200, 0);
  /* A tap after the waking one has lifted. */
  run(&r, 100, 1);
  run(&r, 100, 0);
  CHECK("next touch: one tap", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
  /* And a hold after it. */
  run(&r, 5200, 1);
  run(&r, 100, 0);
  CHECK("next touch: a hold opens setup", r.inputs[SG_RAW_HOLD] == 1);
}

static void leaving_calm_lights_without_touch(void) {
  const char *names[5] = {"not calm", "alert frame", "pairing", "setup or menu", "question"};
  int which;
  for (which = 0; which < 5; which++) {
    rig r;
    char name[128];
    rig_init(&r);
    go_dark(&r);
    snprintf(name, sizeof name, "leaving calm (%s): dark before", names[which]);
    CHECK(name, sg_sleep_dark(&r.sleep));
    switch (which) {
      case 0: r.facts.calm = 0; break;
      case 1: r.facts.alert_frame = 1; break;
      case 2: r.facts.pairing = 1; break;
      case 3: r.facts.setup_or_menu = 1; break;
      default: r.facts.confirm = 1; break;
    }
    step(&r, 0, 0, 0);
    snprintf(name, sizeof name, "leaving calm (%s): lit the same turn, no touch", names[which]);
    CHECK(name, !sg_sleep_dark(&r.sleep));
    CHECK(name, r.taken == 0);
    /* Back to calm: ten minutes of its own before it is dark again. */
    memset(&r.facts, 0, sizeof r.facts);
    r.facts.calm = 1;
    run(&r, LIMIT_MS - 1000u, 0);
    snprintf(name, sizeof name, "leaving calm (%s): back to calm, not dark before its own ten minutes", names[which]);
    CHECK(name, !sg_sleep_dark(&r.sleep));
    run(&r, 2000, 0);
    snprintf(name, sizeof name, "leaving calm (%s): dark after them", names[which]);
    CHECK(name, sg_sleep_dark(&r.sleep));
  }
}

static void never_dark_unless_calm(void) {
  rig r;
  rig_init(&r);
  r.facts.calm = 0;
  run(&r, 2u * 3600u * 1000u, 0);
  CHECK("not calm: never dark in two idle hours", !r.ever_dark);
  rig_init(&r);
  r.facts.pairing = 1;
  run(&r, 2u * 3600u * 1000u, 0);
  CHECK("calm with the pairing code up: never dark in two idle hours", !r.ever_dark);
}

/* The finger that lit the screen stays down, and one reading under it fails (a bus error): that is not its lift, and
 * the rest of the same touch is still the waking one. Five seconds later nothing has been held. */
static void waking_touch_survives_a_failed_reading(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 300, SG_FINGER_DOWN);
  step(&r, SG_FINGER_UNKNOWN, 100, 100);
  run(&r, 6000, SG_FINGER_DOWN);
  run(&r, 200, SG_FINGER_UP);
  CHECK("a failed reading under the waking finger: no hold", r.inputs[SG_RAW_HOLD] == 0);
  CHECK("a failed reading under the waking finger: no input at all", r.taken == 0);
  /* A few failed readings in a row, still under the second's limit: the same. */
  rig_init(&r);
  go_dark(&r);
  run(&r, 300, SG_FINGER_DOWN);
  run(&r, SG_SLEEP_UNKNOWN_LIFT_MS - 100u, SG_FINGER_UNKNOWN);
  run(&r, 6000, SG_FINGER_DOWN);
  run(&r, 200, SG_FINGER_UP);
  CHECK("failed readings under the waking finger, short of the limit: no input", r.taken == 0);
}

/* The waking finger lifts and the controller goes to sleep without a reading that says so: every reading fails. That
 * silence is its lift once it has lasted SG_SLEEP_UNKNOWN_LIFT_MS. The glass was not seen free, so the next finger
 * read may be the same one (stayed_down_through_a_fault_answers_nothing): it only ends itself, and the touch after it
 * acts. Since rereview 12 of 37 the readings' two histories lose alike: a finger kept down through the fault does not
 * answer a screen that may have changed under it. */
static void silent_controller_ends_the_waking_touch(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  CHECK("silent controller: nothing taken while the waking touch lasted", r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("silent controller: the next finger read ends only itself", r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("silent controller: the touch after it is one tap", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
  /* Rereview 11 of 37: the same with the light as the board has it, off on the dark glass and on after the waking
   * touch. The silence ends the waking touch before any reading worked with the light on: a touch minutes later is not
   * taken as a second waking one (it is the finger the silence ended, read again, which ends only itself), and the
   * touch after it is one tap. */
  rig_init(&r);
  sg_sleep_backlight(&r.sleep, 0);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1);
  run(&r, 100, SG_FINGER_DOWN);
  sg_sleep_backlight(&r.sleep, 0);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  CHECK("silent controller, light on: nothing taken while the waking touch lasted", r.taken == 0);
  r.now += 3u * 60u * 1000u;
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("silent controller, light on: a touch minutes later ends only itself", r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("silent controller, light on: the touch after it is one tap", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
}

/* The other history the controller's readings cannot tell from the one above (CodeRabbit on 37, sleep_rule.c:38 and
 * this test's line 224): the waking finger stays down through a second of bus faults and is read down again. The
 * board's choice (sleep_rule.h, sg_finger_reading; rereview 12 of 37): the silence ended its press, and until a
 * reading finds the glass free the finger read again is that same finger: its lift answers nothing, held it is no
 * hold. Lifted and put down again, it acts. */
static void stayed_down_through_a_fault_answers_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("stayed down: its lift answers nothing", r.taken == 0);
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  run(&r, 5200, SG_FINGER_DOWN);
  CHECK("stayed down: no hold after five more seconds", r.taken == 0);
  run(&r, 100, SG_FINGER_UP);
  run(&r, 5200, SG_FINGER_DOWN);
  CHECK("stayed down: lifted and held again, the setup hold", r.inputs[SG_RAW_HOLD] == 1);
}

/* CodeRabbit on 37 (app_main.c:662): a press a silence ended on the lit screen leaves the glass "not found free"; the
 * screen goes dark before any reading finds it free, and the waking touch's own lift is the first that does. That
 * lift ends it: the next touch is the person's, confirmed. A failed reading under the waking touch ends nothing. */
static void waking_lift_ends_an_old_silence(void) {
  rig r;
  rig_init(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  CHECK("old silence: the press it ended answers nothing (rereview 13: the silence is a fault)", r.taken == 0);
  CHECK("old silence: no reading found the glass free", r.silence.await_up);
  run(&r, LIMIT_MS + 1000u, SG_FINGER_UNKNOWN);
  CHECK("old silence: dark", sg_sleep_dark(&r.sleep));
  run(&r, 100, SG_FINGER_DOWN);
  step(&r, SG_FINGER_UNKNOWN, 0, 0);
  CHECK("old silence: a failed reading under the waking touch ends nothing", r.silence.await_up);
  /* One reading finds it lifted, and the controller sleeps: every reading after fails. */
  step(&r, SG_FINGER_UP, 0, 0);
  run(&r, 2000, SG_FINGER_UNKNOWN);
  CHECK("old silence: the waking lift found the glass free", !r.silence.await_up);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("old silence: the next tap is the person's, confirmed", r.taken == 1 && r.unconfirmed == 0);
}

/* Rereview 8 of 37 (Astra #13): the finger that lit the screen stays down over where "Pair again" will be; the
 * controller goes silent for longer than a second while a status request returns the second 401, and Refused is on
 * the glass. The same finger is read again and lifted, long after the question's guard. Its wake suppression ended
 * on silence, so the glass was never found free: the press is unconfirmed and the real flow erases nothing. A tap
 * after the glass was found free does. */
static uint8_t random_byte(void *ctx) {
  (void)ctx;
  return 7;
}
static void status_401(sg_flow *f, sg_flow_tick *t) {
  sg_flow_result res;
  sg_status_reply reply;
  memset(&res, 0, sizeof res);
  memset(&reply, 0, sizeof reply);
  reply.transport = SG_TRANSPORT_OK;
  reply.http_status = 401;
  res.ok = 1;
  res.status = &reply;
  sg_flow_done(f, SG_JOB_STATUS, &res, t);
}
static sg_job flow_takes(sg_flow *f, sg_flow_tick *t, const sg_raw_input *in, uint64_t now) {
  t->mono_ms = now;
  t->input = in->kind == SG_RAW_NONE ? SG_IN_NONE : SG_IN_PRIMARY; /* none taken: nothing reaches the flow */
  t->input_down_ms = in->down_ms;
  t->input_unconfirmed = in->unconfirmed;
  return sg_flow_step(f, t);
}
static void refused_during_the_outage_commits_nothing(void) {
  static sg_flow flow;
  sg_flow_tick t;
  sg_flow_view v;
  sg_flow_result clock;
  sg_raw_input in;
  rig r;
  int k;
  memset(&t, 0, sizeof t);
  t.now_s = 1000;
  t.wall_unix = 1796120100u;
  t.clock_known = 1;
  t.net_up = 1;
  sg_flow_init(&flow, NULL, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", random_byte, NULL, 0);
  rig_init(&r);
  go_dark(&r);
  t.mono_ms = r.now;
  CHECK("refused in the outage: a status request out", sg_flow_step(&flow, &t) == SG_JOB_STATUS);
  /* The finger lights the screen and stays; the controller goes silent. */
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  /* Meanwhile the hub refuses the device twice: Refused is drawn and on the glass. */
  t.mono_ms = r.now;
  status_401(&flow, &t);
  for (k = 0; k < 4 && sg_flow_step(&flow, &t) != SG_JOB_CLOCK; k++) {
  }
  memset(&clock, 0, sizeof clock);
  clock.ok = 1;
  sg_flow_done(&flow, SG_JOB_CLOCK, &clock, &t);
  CHECK("refused in the outage: asked again", sg_flow_step(&flow, &t) == SG_JOB_STATUS);
  status_401(&flow, &t);
  (void)sg_flow_step(&flow, &t);
  sg_flow_view_get(&flow, &t, &v);
  CHECK("refused in the outage: refused on the glass", v.screen == SG_SCREEN_REFUSED);
  sg_flow_presented(&flow, t.mono_ms);
  /* Still silent past the guard, then the same finger is read down again and lifted. */
  run(&r, 2u * SG_FLOW_COMMIT_GUARD_MS, SG_FINGER_UNKNOWN);
  memset(&r.finger, 0, sizeof r.finger);
  r.taken = r.unconfirmed = 0;
  {
    uint64_t now;
    int woke = 0;
    r.now += TURN_MS;
    (void)sg_sleep_finger(&r.sleep, SG_FINGER_DOWN, r.now, &woke);
    (void)sg_finger_reading(&r.finger, &r.silence, SG_FINGER_DOWN, 40, 300, r.now);
    r.now += 100;
    (void)sg_sleep_finger(&r.sleep, SG_FINGER_UP, r.now, &woke);
    in = sg_finger_reading(&r.finger, &r.silence, SG_FINGER_UP, 40, 300, r.now);
    now = r.now;
    CHECK("refused in the outage: the same finger's lift answers nothing", in.kind == SG_RAW_NONE);
    CHECK("refused in the outage: it does not erase the pairing", flow_takes(&flow, &t, &in, now) == SG_JOB_NONE &&
                                                                       !flow.want_erase_pairing);
    /* The glass was found free by that lift: the next tap is the person's. */
    r.now += 300;
    (void)sg_finger_reading(&r.finger, &r.silence, SG_FINGER_DOWN, 40, 300, r.now);
    r.now += 100;
    in = sg_finger_reading(&r.finger, &r.silence, SG_FINGER_UP, 40, 300, r.now);
    CHECK("refused in the outage: a later tap is confirmed", in.kind == SG_RAW_TOUCH && !in.unconfirmed);
    CHECK("refused in the outage: and pairs again", flow_takes(&flow, &t, &in, r.now) == SG_JOB_ERASE_PAIRING);
  }
}

/* Rereview 8 of 37 (Astra #9): the light comes on only once the panel has taken the wake frame; a frame not taken in
 * time keeps it off and the next turn asks again; dark turns it off at once. */
static void backlight_waits_for_the_frame(void) {
  CHECK("backlight: dark turns it off", sg_backlight_step(0, 1, 0) == SG_BACKLIGHT_OFF);
  CHECK("backlight: dark and off: nothing", sg_backlight_step(1, 1, 1) == SG_BACKLIGHT_KEEP);
  CHECK("backlight: lit, but the frame not taken: stays off", sg_backlight_step(1, 0, 0) == SG_BACKLIGHT_KEEP);
  CHECK("backlight: the next turn, taken: on", sg_backlight_step(1, 0, 1) == SG_BACKLIGHT_ON);
  CHECK("backlight: lit and on: nothing", sg_backlight_step(0, 0, 0) == SG_BACKLIGHT_KEEP);
}

/* Rereview 9 of 37 (Astra #6): an alert lights a dark screen by itself, but the panel does not take the wake frame in
 * time and the light stays off. A finger that comes before the retry succeeds is on a dark glass: it is the waking
 * touch and answers nothing; nothing counts as presented until the light is on. */
static void touch_during_a_failed_wake_answers_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1); /* the loop turned the light off */
  CHECK("failed wake: dark", sg_sleep_dark(&r.sleep));
  r.facts.calm = 0; /* an alert */
  step(&r, SG_FINGER_UP, 0, 0);
  CHECK("failed wake: lit by the decision", !sg_sleep_dark(&r.sleep));
  /* The panel did not take the frame: the light stays off. */
  CHECK("failed wake: the light stays off", sg_backlight_step(1, 0, 0) == SG_BACKLIGHT_KEEP);
  CHECK("failed wake: nothing presented with the light off", !sg_sleep_may_present(&r.sleep));
  /* A new touch before the retry: a tap, eaten whole. */
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_DOWN, 100, 100);
  /* The retry succeeds: the light comes on, and with it the screen is presented. */
  CHECK("failed wake: the retry lights it", sg_backlight_step(1, 0, 1) == SG_BACKLIGHT_ON);
  sg_sleep_backlight(&r.sleep, 0);
  CHECK("failed wake: presented once lit", sg_sleep_may_present(&r.sleep));
  step(&r, SG_FINGER_UP, 0, 0);
  CHECK("failed wake: the touch on the dark glass answered nothing", r.taken == 0);
  /* The next touch, on the lit glass, is a tap. */
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("failed wake: the next touch acts", r.taken == 1);
}

/* Rereview 10 of 37 (Astra #2): the wake retry succeeds, and a finger comes down while the panel takes the frame,
 * before the light is on. The board polls, so it first reads that finger with the light on: still the waking touch,
 * consumed through its lift; the next touch acts. */
static void touch_during_the_successful_wake_wait_answers_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1);
  r.facts.calm = 0; /* an alert lights it by the decision */
  step(&r, SG_FINGER_UP, 0, 0);
  CHECK("wake wait: lit by the decision", !sg_sleep_dark(&r.sleep));
  /* The first panel wait failed; the next turn reads the glass free, then the retry takes the frame: the finger came
   * down during that wait, and the light comes on. */
  step(&r, SG_FINGER_UP, 0, 0);
  sg_sleep_backlight(&r.sleep, 0);
  step(&r, SG_FINGER_DOWN, 100, 100);
  run(&r, 6000, SG_FINGER_DOWN); /* held across the light coming on, past a hold */
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("wake wait: the finger from the dark glass answered nothing", r.taken == 0);
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("wake wait: the next touch acts", r.taken == 1);
  /* A light that was on already: a touch is an ordinary one. */
  rig_init(&r);
  sg_sleep_backlight(&r.sleep, 0);
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("lit all along: a touch acts", r.taken == 1);
}

/* Rereview 12 of 37 (Astra #2): the waking finger stays down through a second of bus faults right after the light
 * came on, and an alert comes in meanwhile. The same finger is read down again and lifts: the glass was never seen
 * free since the silence, so it is the finger the silence ended, and it only ends itself. It does not silence the
 * alert's reminders, nor anything else the screen now shows; held, it is no hold. The next touch acts. */
static void waking_finger_read_again_after_a_fault_answers_nothing(void) {
  rig r;
  rig_init(&r);
  sg_sleep_backlight(&r.sleep, 0);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1);
  run(&r, 100, SG_FINGER_DOWN);
  sg_sleep_backlight(&r.sleep, 0);
  r.facts.calm = 0; /* the alert, during the fault */
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("fault after the light: the same finger read again and lifted answers nothing", r.taken == 0);
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("fault after the light: the next touch acts", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
  /* Held past a hold after the fault: no hold, no tap. */
  rig_init(&r);
  sg_sleep_backlight(&r.sleep, 0);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1);
  run(&r, 100, SG_FINGER_DOWN);
  sg_sleep_backlight(&r.sleep, 0);
  r.facts.calm = 0;
  run(&r, 2u * SG_SLEEP_UNKNOWN_LIFT_MS, SG_FINGER_UNKNOWN);
  run(&r, 6000, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("fault after the light: the same finger held answers nothing", r.taken == 0);
}

static void touch_keeps_it_lit(void) {
  rig r;
  rig_init(&r);
  run(&r, LIMIT_MS - 1000u, 0);
  run(&r, 100, 1);
  run(&r, 100, 0);
  run(&r, LIMIT_MS - 1000u, 0);
  CHECK("a touch starts the ten minutes again", !r.ever_dark);
  CHECK("that touch, on a lit screen, is a tap", r.inputs[SG_RAW_TOUCH] == 1);
}

/* One finger on the glass, and a reading that fails under it: the same press, from the moment it came down. */
static void failed_reading_keeps_the_press(void) {
  sg_press finger;
  sg_touch_silence s;
  sg_raw_input in;
  memset(&finger, 0, sizeof finger);
  memset(&s, 0, sizeof s);
  /* Down on "erase" 200 ms after the question; a bus error at 720; down again at 740; lifted at 900. */
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 10200);
  CHECK("failed reading: down is nothing yet", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 10720);
  CHECK("failed reading: no release of the finger", in.kind == SG_RAW_NONE && finger.down);
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 201, 10740);
  CHECK("failed reading: still nothing", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 10900);
  CHECK("failed reading: the tap began when the finger came down", in.kind == SG_RAW_TOUCH && in.down_ms == 10200);
  CHECK("failed reading: a lift that was seen is confirmed", !in.unconfirmed);
  CHECK("failed reading: its beginning is within the guard of a question shown at 10000", in.down_ms < 10000u + SG_FLOW_COMMIT_GUARD_MS);
  /* A controller silent for a second has let the finger go: the press ends, and (the controller kept awake, the
   * silence a fault, rereview 13 of 37) it answers nothing; the glass is not found free until a reading says so. */
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 20000);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 20100);
  CHECK("silence: not yet a lift", in.kind == SG_RAW_NONE && finger.down);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 21099);
  CHECK("silence: not yet a lift at 999 ms", in.kind == SG_RAW_NONE && finger.down);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 21100);
  CHECK("silence: the press ends after a second, answering nothing", in.kind == SG_RAW_NONE && !finger.down);
  CHECK("silence: the glass not found free", s.await_up);
  /* Failed readings with nothing on the glass are nothing. */
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 30000);
  CHECK("silence: nothing without a finger", in.kind == SG_RAW_NONE);
  /* The time a finger is not heard from is no hold: down at 40000, silent from 44200; at 45000 it would be five
   * seconds down, but it was last heard at 4.2 s. A second into the silence the press ends, answering nothing. */
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 40000);
  CHECK("silence: no hold before it", sg_finger_tick(&finger, &s, 44000).kind == SG_RAW_NONE);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 44200);
  CHECK("silence: no hold while silent", sg_finger_tick(&finger, &s, 45000).kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 45200);
  CHECK("silence: no hold, no touch", in.kind == SG_RAW_NONE && !finger.down);
  CHECK("silence: and nothing after it", sg_finger_tick(&finger, &s, 45300).kind == SG_RAW_NONE);
  /* Heard from again, still down: the same press, and its hold at five seconds. */
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 50000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 54500);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 54800);
  in = sg_finger_tick(&finger, &s, 55000);
  CHECK("heard again: the hold of the same press", in.kind == SG_RAW_HOLD && in.down_ms == 50000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 55100);
  /* The same finger after a silence ended its press: down on "erase" at 70200, silent from 70300 for a second, read
   * down again at 71320 and lifted at 71450. That lift is the first anyone saw, but it ends the press the silence
   * already ended: it answers nothing. The glass found free ends that; the next press is the person's. */
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 70200);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 70300);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 71300);
  CHECK("same finger: the silence ends the press, answering nothing", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 71320);
  CHECK("same finger: read down again, nothing yet", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 71450);
  CHECK("same finger: its lift answers nothing", in.kind == SG_RAW_NONE);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 72000);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 72100);
  CHECK("same finger: the next press after the glass was free is the person's", in.kind == SG_RAW_TOUCH && !in.unconfirmed);
  /* Silence from 4.5 s into a press, the finger found lifted at 5.1 s: lifted somewhere between, a touch or a hold.
   * No hold is made of it, and the touch commits nothing: on "erase" a real hold must not become an erase. */
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 80000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 84500);
  CHECK("silence over the hold: no hold in it", sg_finger_tick(&finger, &s, 85000).kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 85100);
  CHECK("silence over the hold: a touch, not a hold, and unconfirmed", in.kind == SG_RAW_TOUCH && in.down_ms == 80000 && in.unconfirmed);
  /* A silence that ends before the hold: lifted when it began, a touch, confirmed. */
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 90000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 92000);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 92400);
  CHECK("silence short of the hold: a touch to its start, confirmed", in.kind == SG_RAW_TOUCH && in.down_ms == 90000 && !in.unconfirmed);
}


/* Rereview 13 of 37: the controller itself, as the board drives it. A CST816 sleeps by itself once nothing touches it
 * (CHIP_SLEEP_MS here) unless its auto-sleep is off, and then answers no reading until a finger wakes it. The worst
 * case for a lift: the chip sleeps at once, before any reading finds the glass free (chip_lift). The loop keeps it
 * awake while the screen is lit (sg_touch_keeper); built with SG_TEST_NO_KEEPER the rig is the firmware before that,
 * which never wrote the register. A bus fault fails every reading whatever the chip does. */
#define CHIP_SLEEP_MS 2000u
typedef struct {
  rig r;
  sg_touch_keeper keeper;
  int finger;   /* on the glass */
  int no_sleep; /* register 0xFE as the chip holds it */
  int asleep;
  uint64_t idle_since;
  int fault; /* the bus fails every reading */
} chip_rig;

static void chip_init(chip_rig *c) {
  memset(c, 0, sizeof *c);
  rig_init(&c->r);
  c->idle_since = c->r.now;
}

static int chip_reading(chip_rig *c) {
  if (c->finger) {
    c->asleep = 0;
    c->idle_since = c->r.now;
  } else if (!c->no_sleep && !c->asleep && c->r.now - c->idle_since >= CHIP_SLEEP_MS) {
    c->asleep = 1;
  }
  if (c->fault || c->asleep) return SG_FINGER_UNKNOWN;
  return c->finger ? SG_FINGER_DOWN : SG_FINGER_UP;
}

static void chip_lift(chip_rig *c) {
  c->finger = 0;
  if (!c->no_sleep) c->asleep = 1;
}

static void chip_step(chip_rig *c) {
  rig *r = &c->r;
  int woke = 0, reading, pass;
  sg_raw_input in;
  r->now += TURN_MS;
  reading = chip_reading(c);
  pass = sg_sleep_finger(&r->sleep, reading, r->now, &woke);
#ifndef SG_TEST_NO_KEEPER
  {
    int w;
    if (woke) sg_touch_keeper_forget(&c->keeper);
#ifndef SG_TEST_NO_KEEPER_HEARD
    sg_touch_keeper_heard(&c->keeper, !sg_sleep_dark(&r->sleep), reading != SG_FINGER_UNKNOWN, r->now);
#endif
    w = sg_touch_keeper_want(&c->keeper, !sg_sleep_dark(&r->sleep), reading != SG_FINGER_UNKNOWN, r->now);
    if (w >= 0) {
      const int ok = !c->fault && !c->asleep;
      if (ok) c->no_sleep = w;
      sg_touch_keeper_done(&c->keeper, w, ok, r->now);
    }
  }
#endif
  if (pass) {
    in = sg_finger_reading(&r->finger, &r->silence, reading, 100, 100, r->now);
    if (in.kind != SG_RAW_NONE) sg_press_queue_push(&r->queue, in, r->now);
    in = sg_finger_tick(&r->finger, &r->silence, r->now);
    if (in.kind != SG_RAW_NONE) sg_press_queue_push(&r->queue, in, r->now);
  } else {
    sg_press_drop(&r->finger);
    sg_finger_swallowed(&r->silence, &r->sleep, reading);
    if (woke) sg_press_queue_blanked(&r->queue, r->now);
  }
  in = sg_press_queue_pop(&r->queue);
  if (in.kind != SG_RAW_NONE) {
    r->taken++;
    if (in.unconfirmed) r->unconfirmed++;
    if ((unsigned)in.kind < 16u) r->inputs[in.kind]++;
  }
  sg_sleep_turn(&r->sleep, &r->facts, r->now, LIMIT_MS);
}

static void chip_run(chip_rig *c, uint64_t ms) {
  const uint64_t until = c->r.now + ms;
  while (c->r.now < until) chip_step(c);
}

/* Astra's sequence: taps whose lifts no reading sees (the chip asleep at once), then a five-second hold. Kept awake,
 * the chip reports each lift: every tap acts, and the hold opens the setup network. */
static void missed_lifts_then_the_hold_opens_setup(void) {
  static chip_rig c;
  int k;
  chip_init(&c);
  chip_run(&c, 200);
  for (k = 0; k < 3; k++) {
    c.finger = 1;
    chip_run(&c, 100);
    chip_lift(&c);
    chip_run(&c, 1500);
  }
  CHECK("missed lifts: each tap a tap", c.r.inputs[SG_RAW_TOUCH] == 3);
  c.finger = 1;
  chip_run(&c, 5200);
  CHECK("missed lifts: the hold opens the setup network", c.r.inputs[SG_RAW_HOLD] == 1);
}

/* Dark, the chip may sleep; a touch wakes it and lights the screen, it is kept awake from that reading on, its lift is
 * seen, and the next touch acts. */
static void dark_chip_sleeps_and_a_touch_wakes_it(void) {
  static chip_rig c;
  chip_init(&c);
  chip_run(&c, LIMIT_MS + 1000u);
  sg_sleep_backlight(&c.r.sleep, 1);
  chip_run(&c, CHIP_SLEEP_MS + 100u);
  CHECK("dark chip: dark", sg_sleep_dark(&c.r.sleep));
  CHECK("dark chip: allowed to sleep, and asleep", !c.no_sleep && c.asleep);
  c.finger = 1;
  chip_step(&c);
  CHECK("dark chip: the touch lights it", !sg_sleep_dark(&c.r.sleep));
  CHECK("dark chip: kept awake from the waking reading", c.no_sleep);
  sg_sleep_backlight(&c.r.sleep, 0);
  chip_run(&c, 300);
  chip_lift(&c);
  chip_run(&c, 300);
  CHECK("dark chip: the waking touch answered nothing", c.r.taken == 0);
  c.finger = 1;
  chip_run(&c, 100);
  chip_lift(&c);
  chip_run(&c, 100);
  CHECK("dark chip: the next touch acts", c.r.taken == 1 && c.r.inputs[SG_RAW_TOUCH] == 1);
}

/* With the chip awake a silence is a fault. A finger that stays down through it, while an alert comes in, is read
 * again and lifts: it never mutes and never commits; the next touch acts. */
static void finger_held_through_a_fault_answers_nothing(void) {
  static chip_rig c;
  chip_init(&c);
  chip_run(&c, 200);
  c.finger = 1;
  chip_run(&c, 200);
  c.fault = 1;
  c.r.facts.calm = 0; /* the alert, during the fault */
  chip_run(&c, 1500);
  c.fault = 0;
  chip_run(&c, 200);
  chip_lift(&c);
  chip_run(&c, 200);
  CHECK("fault under the finger: nothing taken, nothing muted", c.r.taken == 0);
  c.finger = 1;
  chip_run(&c, 100);
  chip_lift(&c);
  chip_run(&c, 100);
  CHECK("fault under the finger: the next touch acts", c.r.taken == 1 && c.r.inputs[SG_RAW_TOUCH] == 1);
}


/* Rereview 14 of 37 (Astra #1): a finger down through a silence that the reading ending it reaches only as it works.
 * Down at 1000, readings fail from 1100 to 2080, then the same finger read again. A second of silence ended the press
 * whatever that reading says: read down again it is the same finger, read lifted it is its lift, and neither is a tap
 * (on the status screen a tap silences an alert's reminders). Just short of the second, the silence says nothing. */
static void silence_ended_by_a_working_reading(uint64_t silence_ms, int lifted_first, int ended) {
  sg_press finger;
  sg_touch_silence s;
  sg_raw_input in, lift;
  uint64_t t;
  char name[96];
  memset(&finger, 0, sizeof finger);
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 1000);
  /* The failed readings stop short of the second (the last at 2080): the reading that reaches it is the one that works. */
  for (t = 1100; t + 20u <= 1100u + SG_SLEEP_UNKNOWN_LIFT_MS && t < 1100 + silence_ms; t += 20)
    (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, t);
  t = 1100 + silence_ms;
  if (lifted_first) {
    lift = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t);
    in.kind = SG_RAW_NONE;
  } else {
    in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, t);
    in.kind = in.kind == SG_RAW_NONE ? sg_finger_tick(&finger, &s, t).kind : in.kind;
    lift = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t + 20);
  }
  snprintf(name, sizeof name, "silence of %u ms ended by a %s: %s", (unsigned)silence_ms, lifted_first ? "lift" : "finger down",
           ended ? "nothing taken" : "the same press");
  if (ended) {
    CHECK(name, in.kind == SG_RAW_NONE && lift.kind == SG_RAW_NONE);
  } else {
    CHECK(name, in.kind == SG_RAW_NONE && lift.kind == SG_RAW_TOUCH && lift.down_ms == 1000);
  }
  snprintf(name, sizeof name, "silence of %u ms: the lift found the glass free", (unsigned)silence_ms);
  CHECK(name, !s.await_up && !finger.down);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, t + 300);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t + 400);
  snprintf(name, sizeof name, "silence of %u ms: the next tap is the person's", (unsigned)silence_ms);
  CHECK(name, in.kind == SG_RAW_TOUCH && !in.unconfirmed && in.down_ms == t + 300);
}

static void silence_reached_by_the_reading_that_ends_it(void) {
  silence_ended_by_a_working_reading(SG_SLEEP_UNKNOWN_LIFT_MS, 0, 1);
  silence_ended_by_a_working_reading(SG_SLEEP_UNKNOWN_LIFT_MS + 10u, 0, 1);
  silence_ended_by_a_working_reading(SG_SLEEP_UNKNOWN_LIFT_MS, 1, 1);
  silence_ended_by_a_working_reading(SG_SLEEP_UNKNOWN_LIFT_MS + 10u, 1, 1);
  silence_ended_by_a_working_reading(SG_SLEEP_UNKNOWN_LIFT_MS - 1u, 0, 0);
}

/* The same through the board's loop: the finger down on the calm status screen, the bus failing for exactly the
 * second while an alert comes in, then the finger read down again and lifted. Nothing is taken, so nothing mutes. */
static void fault_of_exactly_a_second_answers_nothing(void) {
  static chip_rig c;
  chip_init(&c);
  chip_run(&c, 200);
  c.finger = 1;
  chip_run(&c, 100);
  c.fault = 1;
  c.r.facts.calm = 0; /* the alert, during the fault */
  chip_run(&c, SG_SLEEP_UNKNOWN_LIFT_MS);
  c.fault = 0;
  chip_step(&c);
  chip_lift(&c);
  chip_run(&c, 200);
  CHECK("fault of a second: nothing taken, nothing muted", c.r.taken == 0);
  c.finger = 1;
  chip_run(&c, 100);
  chip_lift(&c);
  chip_run(&c, 100);
  CHECK("fault of a second: the next touch acts", c.r.taken == 1 && c.r.inputs[SG_RAW_TOUCH] == 1);
}

/* Rereview 14 of 37 (Astra #2): the controller resets just after the keeper read the setting back, loses it, and
 * sleeps under a lifted finger. A lit controller silent that long has its setting forgotten, so the next touch that
 * wakes it writes it again at once, not ten seconds on: that touch's lift is seen (it ends the press the silence
 * ended, and answers nothing), and the taps and the five-second hold after it act. */
static void controller_reset_is_rewritten_at_the_next_answer(void) {
  static chip_rig c;
  int k;
  chip_init(&c);
  chip_run(&c, 200);
  CHECK("reset: kept awake before it", c.no_sleep && c.keeper.known);
  c.no_sleep = 0; /* the controller resets: the setting is gone */
  for (k = 0; k < 4; k++) {
    c.finger = 1;
    chip_run(&c, 100);
    chip_lift(&c);
    chip_run(&c, 1500);
  }
  CHECK("reset: written again", c.no_sleep);
  CHECK("reset: the press the silence ended and its finger read again answer nothing, the rest act",
        c.r.inputs[SG_RAW_TOUCH] == 2 && c.r.unconfirmed == 0);
  c.finger = 1;
  chip_run(&c, 5200);
  CHECK("reset: the hold opens the setup network", c.r.inputs[SG_RAW_HOLD] == 1);
}

#ifndef SG_TEST_NO_KEEPER
/* The keeper alone: what it writes, when, and what a failure leaves. */
static void keeper_writes_and_checks(void) {
  sg_touch_keeper k;
  memset(&k, 0, sizeof k);
  CHECK("keeper: nothing to a controller that does not answer", sg_touch_keeper_want(&k, 1, 0, 1000) == -1);
  CHECK("keeper: lit, auto-sleep off", sg_touch_keeper_want(&k, 1, 1, 1000) == 1);
  sg_touch_keeper_done(&k, 1, 0, 1000);
  CHECK("keeper: a failed write is counted", k.failures == 1 && !k.known);
  CHECK("keeper: and tried again", sg_touch_keeper_want(&k, 1, 1, 1020) == 1);
  sg_touch_keeper_done(&k, 1, 1, 1020);
  CHECK("keeper: read back, nothing more", k.failures == 0 && sg_touch_keeper_want(&k, 1, 1, 1040) == -1);
  CHECK("keeper: checked again while lit", sg_touch_keeper_want(&k, 1, 1, 1020 + SG_TOUCH_AWAKE_RECHECK_MS) == 1);
  CHECK("keeper: dark, auto-sleep on", sg_touch_keeper_want(&k, 0, 1, 1060) == 0);
  sg_touch_keeper_done(&k, 0, 1, 1060);
  CHECK("keeper: dark and set, nothing more", sg_touch_keeper_want(&k, 0, 1, 1060 + 3u * SG_TOUCH_AWAKE_RECHECK_MS) == -1);
  sg_touch_keeper_done(&k, 1, 1, 2000);
  sg_touch_keeper_forget(&k);
  CHECK("keeper: written again on a wake", sg_touch_keeper_want(&k, 1, 1, 2020) == 1);
#ifndef SG_TEST_NO_KEEPER_HEARD
  sg_touch_keeper_done(&k, 1, 1, 3000);
  sg_touch_keeper_heard(&k, 1, 0, 3020);
  sg_touch_keeper_heard(&k, 1, 0, 3020 + SG_TOUCH_KEEPER_SILENT_MS - 1u);
  CHECK("keeper: a short silence keeps what was read back", k.known);
  sg_touch_keeper_heard(&k, 1, 1, 3200);
  sg_touch_keeper_heard(&k, 1, 0, 3220);
  sg_touch_keeper_heard(&k, 1, 0, 3220 + SG_TOUCH_KEEPER_SILENT_MS - 1u);
  CHECK("keeper: an answer starts the silence again", k.known);
  sg_touch_keeper_heard(&k, 1, 0, 3220 + SG_TOUCH_KEEPER_SILENT_MS);
  CHECK("keeper: a lit silence forgets it", !k.known && sg_touch_keeper_want(&k, 1, 1, 3400) == 1);
  sg_touch_keeper_done(&k, 0, 1, 4000);
  sg_touch_keeper_heard(&k, 0, 0, 4020);
  sg_touch_keeper_heard(&k, 0, 0, 9000);
  CHECK("keeper: dark, the controller sleeps: nothing forgotten", k.known && sg_touch_keeper_want(&k, 0, 1, 9020) == -1);
#endif
}
#endif

int main(void) {
  sg_sleep_facts calm = {1, 0, 0, 0, 0};
  assert(sg_sleep_due(&calm, 600000, 600000));
  assert(!sg_sleep_due(&calm, 599999, 600000));
  sg_sleep_facts f = calm; f.calm = 0;          assert(!sg_sleep_due(&f, 9000000, 600000)); /* Review Focus 2 */
  f = calm; f.alert_frame = 1;                  assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.pairing = 1;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.setup_or_menu = 1;                assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.confirm = 1;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  assert(sg_sleep_wake_eats_touch(1));          /* Review Focus 1 */
  assert(!sg_sleep_wake_eats_touch(0));
  /* Not a fact the rule knows of: anything but 0 counts as true, so a fact set to 2 keeps the screen lit too. */
  f = calm; f.confirm = 2;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  /* No facts at all is not calm. */
  assert(!sg_sleep_due(NULL, 9000000, 600000));

  /* The loop's step. */
  waking_hold_does_nothing();
  waking_tap_does_nothing();
  waking_swipe_does_nothing();
  next_touch_acts();
  leaving_calm_lights_without_touch();
  never_dark_unless_calm();
  touch_keeps_it_lit();
  waking_touch_survives_a_failed_reading();
  silent_controller_ends_the_waking_touch();
  stayed_down_through_a_fault_answers_nothing();
  waking_lift_ends_an_old_silence();
  refused_during_the_outage_commits_nothing();
  backlight_waits_for_the_frame();
  touch_during_a_failed_wake_answers_nothing();
  touch_during_the_successful_wake_wait_answers_nothing();
  waking_finger_read_again_after_a_fault_answers_nothing();
  failed_reading_keeps_the_press();
  missed_lifts_then_the_hold_opens_setup();
  dark_chip_sleeps_and_a_touch_wakes_it();
  finger_held_through_a_fault_answers_nothing();
  silence_reached_by_the_reading_that_ends_it();
  fault_of_exactly_a_second_answers_nothing();
  controller_reset_is_rewritten_at_the_next_answer();
#ifndef SG_TEST_NO_KEEPER
  keeper_writes_and_checks();
#endif
  printf("sleep_rule_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
