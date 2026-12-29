/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of when the screen goes dark (../main/sleep_rule.c, plan Review Focus 1 and 2): only while the status is
 * calm and no alert frame, pairing, setup network, menu or question is up, and only after the limit; a level that
 * leaves calm lights it again without a touch; and the touch that wakes a dark screen does nothing else, also when a
 * reading under it fails (a failed reading ends it, but not as a lift: the finger answers nothing until a reading
 * finds the glass free). Any other finger is
 * treated the same way by the press reading (sg_finger_reading): a failed reading neither lifts it nor starts it again.
 * The loop's step (sg_sleep_*) is run here as app_main.c runs it, a reading every 20 ms through the shared press
 * reading (../../common/lvgl/src/press.c), so what the person did is seen as the inputs the loop would take.
 * Build and run, from boards/dfrobot-dfr1221:
 *   cc -std=c11 -Wall -Wextra -Werror -I main -I ../common/lvgl/src -I ../../core/include \
 *     -I ../../core/third_party/monocypher tests/sleep_rule_test.c main/sleep_rule.c ../common/lvgl/src/press.c \
 *     $(find ../../core/src ../../core/third_party/monocypher -name '*.c') -lm -o /tmp/sleep_rule_test \
 *     && /tmp/sleep_rule_test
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
/* A fault on the touch controller's bus: since rereview 15 of 37 one unanswered reading is enough to end a press
 * (a press the controller did not answer for, even once, does nothing), so the sequences below use exactly one. */
#define FAULT_MS TURN_MS
/* The keeper's note of an unanswered reading; built against c9add3e (SG_TEST_OLD_KEEPER_HEARD) it took the time. */
#ifdef SG_TEST_OLD_KEEPER_HEARD
#define KEEPER_HEARD(k, lit, worked, now) sg_touch_keeper_heard((k), (lit), (worked), (now))
#else
#define KEEPER_HEARD(k, lit, worked, now) sg_touch_keeper_heard((k), (lit), (worked))
#endif
#define LIMIT_MS 600000u

/* The loop around the step, as app_main.c has it: the finger's readings, the press reading and its queue, and the
 * facts the turn would find. */
typedef struct {
  sg_sleep sleep;
  sg_press finger;
  sg_touch_silence silence;
  sg_press_queue queue;
  sg_sleep_facts facts;
  sg_device_settings settings; /* as the flow would hold them; the checks of old ran with a 600 s period */
  uint64_t now;
  unsigned inputs[16]; /* the inputs the loop took, by kind */
  unsigned taken;
  unsigned unconfirmed; /* inputs taken whose end was not seen */
  int ever_dark;
  sg_raw_input last; /* the last input the loop took */
} rig;

static void rig_init(rig *r) {
  memset(r, 0, sizeof *r);
  r->facts.calm = 1;
  r->settings.screen_off_s = LIMIT_MS / 1000u;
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
    r->last = in;
    if (in.unconfirmed) r->unconfirmed++;
    if ((unsigned)in.kind < 16u) r->inputs[in.kind]++;
  }
  sg_sleep_turn(&r->sleep, &r->facts, &r->settings, r->now);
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

/* The finger that lit the screen stays down, and one reading under it fails (a bus error). It ends the waking touch,
 * not as a lift: the finger read again answers nothing, held it is no hold, and only once a reading finds the glass
 * free does the next touch act. */
static void waking_finger_through_a_failed_reading_answers_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 300, SG_FINGER_DOWN);
  step(&r, SG_FINGER_UNKNOWN, 100, 100);
  run(&r, 6000, SG_FINGER_DOWN);
  run(&r, 200, SG_FINGER_UP);
  CHECK("a failed reading under the waking finger: no hold", r.inputs[SG_RAW_HOLD] == 0);
  CHECK("a failed reading under the waking finger: no input at all", r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("a failed reading under the waking finger: the next touch acts", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
}

/* The waking finger lifts and the controller goes to sleep without a reading that says so: every reading fails. The
 * first that fails ends the waking touch, not as a lift. The glass was not seen free, so the next finger
 * read may be the same one (stayed_down_through_a_fault_answers_nothing): it only ends itself, and the touch after it
 * acts. Since rereview 12 of 37 the readings' two histories lose alike: a finger kept down through the fault does not
 * answer a screen that may have changed under it. */
static void silent_controller_ends_the_waking_touch(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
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
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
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
 * this test's line 224): the waking finger stays down through a bus fault and is read down again. The
 * board's choice (sleep_rule.h, sg_finger_reading; rereview 12 of 37): the silence ended its press, and until a
 * reading finds the glass free the finger read again is that same finger: its lift answers nothing, held it is no
 * hold. Lifted and put down again, it acts. */
static void stayed_down_through_a_fault_answers_nothing(void) {
  rig r;
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("stayed down: its lift answers nothing", r.taken == 0);
  rig_init(&r);
  go_dark(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
  run(&r, 5200, SG_FINGER_DOWN);
  CHECK("stayed down: no hold after five more seconds", r.taken == 0);
  run(&r, 100, SG_FINGER_UP);
  run(&r, 5200, SG_FINGER_DOWN);
  CHECK("stayed down: lifted and held again, the setup hold", r.inputs[SG_RAW_HOLD] == 1);
}

/* CodeRabbit on 37 (app_main.c:662): a press a silence ended on the lit screen leaves the glass "not found free"; the
 * screen goes dark before any reading finds it free, and the waking touch's own lift is the first that does. That
 * lift ends it: the next touch is the person's, confirmed. A failed reading under the waking touch leaves the glass
 * not found free. */
static void waking_lift_ends_an_old_silence(void) {
  rig r;
  rig_init(&r);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
  CHECK("old silence: the press it ended answers nothing (rereview 13: the silence is a fault)", r.taken == 0);
  CHECK("old silence: no reading found the glass free", r.silence.await_up);
  run(&r, LIMIT_MS + 1000u, SG_FINGER_UNKNOWN);
  CHECK("old silence: dark", sg_sleep_dark(&r.sleep));
  run(&r, 100, SG_FINGER_DOWN);
  step(&r, SG_FINGER_UNKNOWN, 0, 0);
  CHECK("old silence: a failed reading under the waking touch leaves the glass not found free", r.silence.await_up);
  /* One reading finds it lifted, and the controller sleeps: every reading after fails. */
  step(&r, SG_FINGER_UP, 0, 0);
  run(&r, 2000, SG_FINGER_UNKNOWN);
  CHECK("old silence: the waking lift found the glass free", !r.silence.await_up);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("old silence: the next tap is the person's, confirmed", r.taken == 1 && r.unconfirmed == 0);
}

/* Rereview 8 of 37 (Astra #13): the finger that lit the screen stays down over where "Pair again" will be; the
 * controller goes silent while a status request returns the second 401, and Refused is on
 * the glass. The same finger is read again and lifted, long after the question's guard. Its wake suppression ended
 * on an unanswered reading, so the glass was never found free: the press answers nothing and the real flow erases
 * nothing. A tap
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
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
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


#ifndef SG_TEST_NO_OPENED
/* Re-review 17 of 37 (Astra #1): touch cannot be opened at boot; meanwhile a finger comes down, the hub refuses the
 * device and "Pair again" is drawn under it. Touch opens with the finger still down, held past five seconds, then
 * lifted. That finger was never seen to come down: nothing is taken (no erase of the pairing, no hold, and on a
 * critical alert no silencing). The next press, after the glass was found free, is the person's. */
static void finger_held_across_touch_opening_answers_nothing(void) {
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
  t.mono_ms = r.now;
  CHECK("opened under a finger: a status request out", sg_flow_step(&flow, &t) == SG_JOB_STATUS);
  /* Touch not open: every turn reads nothing (read_finger(false)). */
  run(&r, 500, SG_FINGER_UNKNOWN);
  t.mono_ms = r.now;
  status_401(&flow, &t);
  for (k = 0; k < 4 && sg_flow_step(&flow, &t) != SG_JOB_CLOCK; k++) {
  }
  memset(&clock, 0, sizeof clock);
  clock.ok = 1;
  sg_flow_done(&flow, SG_JOB_CLOCK, &clock, &t);
  CHECK("opened under a finger: asked again", sg_flow_step(&flow, &t) == SG_JOB_STATUS);
  status_401(&flow, &t);
  (void)sg_flow_step(&flow, &t);
  sg_flow_view_get(&flow, &t, &v);
  CHECK("opened under a finger: Pair again on the glass", v.screen == SG_SCREEN_REFUSED);
  sg_flow_presented(&flow, t.mono_ms);
  run(&r, 2u * SG_FLOW_COMMIT_GUARD_MS, SG_FINGER_UNKNOWN);
  /* Touch opens; the finger is on "Pair again" and lifted a second later: whatever the loop took goes to the flow. */
  sg_touch_opened(&r.silence, &r.finger);
  r.taken = 0;
  memset(&r.last, 0, sizeof r.last);
  {
    uint64_t at;
    for (at = r.now + 1000; r.now < at;) step(&r, SG_FINGER_DOWN, 40, 300);
    step(&r, SG_FINGER_UP, 40, 300);
    run(&r, 40, SG_FINGER_UP);
  }
  CHECK("opened under a finger: its lift is no tap", r.taken == 0);
  CHECK("opened under a finger: the pairing stays",
        (r.taken == 0 || flow_takes(&flow, &t, &r.last, r.now) != SG_JOB_ERASE_PAIRING) && !flow.want_erase_pairing);
  /* Held past a hold: no hold either. */
  sg_touch_opened(&r.silence, &r.finger);
  r.taken = 0;
  run(&r, 5200, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened under a finger: held, nothing taken", r.taken == 0 && r.inputs[SG_RAW_HOLD] == 0);
  /* The glass was found free: the next press is the person's and pairs again. */
  r.now += 300;
  (void)sg_finger_reading(&r.finger, &r.silence, SG_FINGER_DOWN, 40, 300, r.now);
  r.now += 100;
  in = sg_finger_reading(&r.finger, &r.silence, SG_FINGER_UP, 40, 300, r.now);
  CHECK("opened under a finger: the next press is taken", in.kind == SG_RAW_TOUCH);
  CHECK("opened under a finger: and pairs again", flow_takes(&flow, &t, &in, r.now) == SG_JOB_ERASE_PAIRING);

  /* The same on a critical alert: the finger held across the opening and lifted silences nothing. */
  rig_init(&r);
  r.facts.calm = 0;
  run(&r, 2000, SG_FINGER_UNKNOWN);
  sg_touch_opened(&r.silence, &r.finger);
  run(&r, 300, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened under a finger, alert: nothing taken", r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened under a finger, alert: the next touch acts", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);

  /* Nothing on the glass when it opens: the first reading finds it free, and the first touch acts. */
  rig_init(&r);
  sg_touch_opened(&r.silence, &r.finger);
  step(&r, SG_FINGER_UP, 0, 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened with the glass free: the first touch acts", r.taken == 1);

  /* Opened while dark: the finger is the waking touch, as before, and the touch after it acts. */
  rig_init(&r);
  go_dark(&r);
  sg_touch_opened(&r.silence, &r.finger);
  run(&r, 300, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened while dark: lit, nothing taken", !sg_sleep_dark(&r.sleep) && r.taken == 0);
  run(&r, 100, SG_FINGER_DOWN);
  run(&r, 100, SG_FINGER_UP);
  CHECK("opened while dark: the next touch acts", r.taken == 1);
}
#endif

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

/* Rereview 12 of 37 (Astra #2): the waking finger stays down through bus faults right after the light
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
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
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
  run(&r, FAULT_MS, SG_FINGER_UNKNOWN);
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

/* Rereview 15 of 37: a press the controller did not answer for, even once, does nothing. One reading that fails under
 * a finger ends its press with no input; the finger read again is that same one (no tap, no swipe, no hold) until a
 * reading finds the glass free, and the press after that is the person's. No time decides any of it. */
static void unanswered_reading_ends_the_press(void) {
  sg_press finger;
  sg_touch_silence s;
  sg_raw_input in;
  memset(&finger, 0, sizeof finger);
  memset(&s, 0, sizeof s);
  /* Down on "erase", a bus error at 10720, read down again at 10740 and lifted at 10900: nothing. */
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 10200);
  CHECK("unanswered: down is nothing yet", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 10720);
  CHECK("unanswered: the press ends with no input", in.kind == SG_RAW_NONE && !finger.down && s.await_up);
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 201, 10740);
  CHECK("unanswered: read down again, nothing", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 10900);
  CHECK("unanswered: its lift answers nothing", in.kind == SG_RAW_NONE);
  CHECK("unanswered: the lift found the glass free", !s.await_up);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 200, 11000);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 11100);
  CHECK("unanswered: the next press is the person's", in.kind == SG_RAW_TOUCH && in.down_ms == 11000 && !in.unconfirmed);
  /* Failed readings with nothing on the glass are nothing, and leave nothing behind. */
  in = sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 30000);
  CHECK("unanswered: nothing without a finger", in.kind == SG_RAW_NONE && !s.await_up);
  /* Held: a failure at 4.5 s, read down again, past five seconds: no hold. Lifted and held again: the hold. */
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 50000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 54500);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 54520);
  CHECK("unanswered: no hold of the press it ended", sg_finger_tick(&finger, &s, 55000).kind == SG_RAW_NONE);
  CHECK("unanswered: nor of the same finger held on", sg_finger_tick(&finger, &s, 60000).kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 60100);
  CHECK("unanswered: lifted, nothing", in.kind == SG_RAW_NONE && !s.await_up);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 61000);
  in = sg_finger_tick(&finger, &s, 66000);
  CHECK("unanswered: held again, the hold", in.kind == SG_RAW_HOLD && in.down_ms == 61000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 66100);
  /* A swipe whose lift was not heard, then the opposite swipe: two presses, not one tap from where the first began. */
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 70000);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 100, 70100);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, 70120);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 250, 100, 70300);
  in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 70400);
  CHECK("unanswered: the swipe back, nothing", in.kind == SG_RAW_NONE);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, 70420);
  CHECK("unanswered: two swipes are no tap", in.kind == SG_RAW_NONE);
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
  int32_t x; /* where the finger is */
} chip_rig;

static void chip_init(chip_rig *c) {
  memset(c, 0, sizeof *c);
  rig_init(&c->r);
  c->idle_since = c->r.now;
  c->x = 100;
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
    KEEPER_HEARD(&c->keeper, !sg_sleep_dark(&r->sleep), reading != SG_FINGER_UNKNOWN, r->now);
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
    in = sg_finger_reading(&r->finger, &r->silence, reading, c->x, 100, r->now);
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
  sg_sleep_turn(&r->sleep, &r->facts, &r->settings, r->now);
}

/* A swipe on the chip: down at `from`, moved to `to` over 100 ms. */
static void chip_swipe(chip_rig *c, int32_t from, int32_t to) {
  int k;
  c->finger = 1;
  for (k = 0; k <= 5; k++) {
    c->x = from + (to - from) * k / 5;
    chip_step(c);
  }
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


/* Rereview 14 of 37 (Astra #1), as the rule now has it: a finger down through any silence, however long, ended by a
 * reading that works, finger down again or lifted: nothing is taken (on the status screen a tap silences an alert's
 * reminders), the lift finds the glass free, and the next tap is the person's. No threshold: 20 ms, 999, 1000 and
 * 1010 ms of silence alike. */
static void silence_ended_by_a_working_reading(uint64_t silence_ms, int lifted_first) {
  sg_press finger;
  sg_touch_silence s;
  sg_raw_input in, lift;
  uint64_t t;
  char name[96];
  memset(&finger, 0, sizeof finger);
  memset(&s, 0, sizeof s);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, 1000);
  for (t = 1100; t < 1100 + silence_ms; t += 20) (void)sg_finger_reading(&finger, &s, SG_FINGER_UNKNOWN, 0, 0, t);
  t = 1100 + silence_ms;
  if (lifted_first) {
    lift = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t);
    in.kind = SG_RAW_NONE;
  } else {
    in = sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, t);
    in.kind = in.kind == SG_RAW_NONE ? sg_finger_tick(&finger, &s, t).kind : in.kind;
    lift = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t + 20);
  }
  snprintf(name, sizeof name, "silence of %u ms ended by a %s: nothing taken", (unsigned)silence_ms, lifted_first ? "lift" : "finger down");
  CHECK(name, in.kind == SG_RAW_NONE && lift.kind == SG_RAW_NONE);
  snprintf(name, sizeof name, "silence of %u ms: the lift found the glass free", (unsigned)silence_ms);
  CHECK(name, !s.await_up && !finger.down);
  (void)sg_finger_reading(&finger, &s, SG_FINGER_DOWN, 100, 100, t + 300);
  in = sg_finger_reading(&finger, &s, SG_FINGER_UP, 0, 0, t + 400);
  snprintf(name, sizeof name, "silence of %u ms: the next tap is the person's", (unsigned)silence_ms);
  CHECK(name, in.kind == SG_RAW_TOUCH && !in.unconfirmed && in.down_ms == t + 300);
}

static void silence_reached_by_the_reading_that_ends_it(void) {
  static const uint64_t lengths[] = {20, 999, 1000, 1010};
  unsigned k;
  for (k = 0; k < sizeof lengths / sizeof lengths[0]; k++) {
    silence_ended_by_a_working_reading(lengths[k], 0);
    silence_ended_by_a_working_reading(lengths[k], 1);
  }
}

/* The same through the board's loop: the finger down on the calm status screen, one reading failing while an alert
 * comes in, then the finger read down again and lifted. Nothing is taken, so nothing mutes. */
static void one_failed_reading_under_the_finger_answers_nothing(void) {
  static chip_rig c;
  chip_init(&c);
  chip_run(&c, 200);
  c.finger = 1;
  chip_run(&c, 100);
  c.fault = 1;
  c.r.facts.calm = 0; /* the alert, during the fault */
  chip_run(&c, FAULT_MS);
  c.fault = 0;
  chip_step(&c);
  chip_lift(&c);
  chip_run(&c, 200);
  CHECK("one failed reading: nothing taken, nothing muted", c.r.taken == 0);
  c.finger = 1;
  chip_run(&c, 100);
  chip_lift(&c);
  chip_run(&c, 100);
  CHECK("one failed reading: the next touch acts", c.r.taken == 1 && c.r.inputs[SG_RAW_TOUCH] == 1);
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

/* Rereview 15 of 37 (Astra #1): the controller resets and loses 0xFE on the lit screen. A swipe from 100 to 250, its
 * lift unheard (the chip asleep at once), 200 ms of silence while an alert comes in (or with "erase" on the glass),
 * then the swipe back from 250 to 100, its lift heard. The press from where the first swipe began must not end where
 * the second ends as a tap: that tap would silence the alert, or press "erase". The first unanswered reading ended
 * the first press; the second is that same finger until a reading finds the glass free: nothing is taken. */
static void opposite_swipes_around_a_missed_lift(int on_erase) {
  static chip_rig c;
  const char *where = on_erase ? "on erase" : "on the alert";
  char name[96];
  chip_init(&c);
  chip_run(&c, 200);
  c.no_sleep = 0; /* the reset */
  chip_swipe(&c, 100, 250);
  chip_lift(&c);
  if (on_erase) c.r.facts.confirm = 1;
  else c.r.facts.calm = 0;
  chip_run(&c, 200);
  chip_swipe(&c, 250, 100);
  chip_lift(&c);
  chip_run(&c, 200);
  snprintf(name, sizeof name, "opposite swipes %s: nothing taken (no mute, no erase)", where);
  CHECK(name, c.r.taken == 0 && c.r.inputs[SG_RAW_TOUCH] == 0);
  c.finger = 1;
  chip_run(&c, 100);
  chip_lift(&c);
  chip_run(&c, 100);
  snprintf(name, sizeof name, "opposite swipes %s: the next touch acts", where);
  CHECK(name, c.r.taken == 1 && c.r.inputs[SG_RAW_TOUCH] == 1);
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
  {
    /* One unanswered reading while lit forgets what was read back, whenever the next answer comes (Astra: 99, 100 and
     * 110 ms of silence alike); an answered one forgets nothing; dark, the controller may sleep. */
    static const uint64_t gaps[] = {20, 99, 100, 110};
    unsigned g;
    char name[96];
    for (g = 0; g < sizeof gaps / sizeof gaps[0]; g++) {
      sg_touch_keeper_done(&k, 1, 1, 3000);
      KEEPER_HEARD(&k, 1, 1, 3000);
      KEEPER_HEARD(&k, 1, 0, 3020);
      KEEPER_HEARD(&k, 1, 1, 3020 + gaps[g]);
      snprintf(name, sizeof name, "keeper: answered after %u ms of lit silence: written again", (unsigned)gaps[g]);
      CHECK(name, !k.known && sg_touch_keeper_want(&k, 1, 1, 3020 + gaps[g]) == 1);
    }
    sg_touch_keeper_done(&k, 1, 1, 3500);
    KEEPER_HEARD(&k, 1, 1, 3520);
    CHECK("keeper: an answered reading forgets nothing", k.known && sg_touch_keeper_want(&k, 1, 1, 3520) == -1);
    sg_touch_keeper_done(&k, 0, 1, 4000);
    KEEPER_HEARD(&k, 0, 0, 4020);
    KEEPER_HEARD(&k, 0, 0, 9000);
    CHECK("keeper: dark, the controller sleeps: nothing forgotten", k.known && sg_touch_keeper_want(&k, 0, 1, 9020) == -1);
  }
#endif
}
#endif


#ifndef SG_TEST_NO_STARTER
/* Re-review 16 of 37: a start of the touch controller that fails at boot is tried again, every
 * SG_TOUCH_START_RETRY_MS, until it works; only the first failure of a run is logged, and the start that ends it. */
static void touch_start_is_tried_again(void) {
  sg_touch_starter st;
  int k;
  memset(&st, 0, sizeof st);
  CHECK("start: due at boot", sg_touch_starter_due(&st, 1000));
  CHECK("start: the first failure is logged", sg_touch_starter_done(&st, 0, 1000) == SG_TOUCH_START_FAILING);
  CHECK("start: not open, readings stay off", !st.open);
  CHECK("start: not tried again at once", !sg_touch_starter_due(&st, 1000 + SG_TOUCH_START_RETRY_MS - 1u));
  CHECK("start: tried again after the wait", sg_touch_starter_due(&st, 1000 + SG_TOUCH_START_RETRY_MS));
  for (k = 0; k < 5; k++)
    CHECK("start: a failure that is not the first is quiet",
          sg_touch_starter_done(&st, 0, 1000 + (uint64_t)(k + 1) * SG_TOUCH_START_RETRY_MS) == SG_TOUCH_START_QUIET);
  CHECK("start: failures counted", st.failures == 6u);
  CHECK("start: it works, opened", sg_touch_starter_done(&st, 1, 20000) == SG_TOUCH_START_OPENED && st.open && st.failures == 0u);
  CHECK("start: open, never tried again", !sg_touch_starter_due(&st, 99999999));
}
#endif

/* ---- the settings (spec/device.md 7.8, 8.5): when the screen is dark is the core's rule, given the board's calm ---- */

/* screenOff 0 is never: a calm, untouched screen stays lit for hours, outside the quiet time. */
static void never_stays_lit(void) {
  rig r;
  rig_init(&r);
  r.settings.screen_off_s = 0;
  run(&r, 3u * 3600u * 1000u, 0);
  CHECK("never: three calm, untouched hours, never dark", !r.ever_dark);
}

/* A 300 s period: lit through it, dark just after; a tap counts it again from when the finger came down. */
static void period_of_300_seconds(void) {
  rig r;
  rig_init(&r);
  r.settings.screen_off_s = 300;
  run(&r, 299000u, 0);
  CHECK("300 s: lit before the period", !sg_sleep_dark(&r.sleep));
  run(&r, 2000u, 0);
  CHECK("300 s: dark after it", sg_sleep_dark(&r.sleep));
  run(&r, 100, 1);
  run(&r, 200, 0);
  CHECK("300 s: the waking tap lights it and does nothing else", !sg_sleep_dark(&r.sleep) && r.taken == 0);
  run(&r, 298000u, 0);
  CHECK("300 s: lit through the period after the waking touch", !sg_sleep_dark(&r.sleep));
  run(&r, 2000u, 0);
  CHECK("300 s: dark again after it", sg_sleep_dark(&r.sleep));
}

/* The quiet time: dark at once when there was no input since the start; lit by a touch, dark again 30 s after that
 * touch began, not 30 s after the turn that lit it went by again and again. */
static void quiet_time_darkens_after_30_seconds(void) {
  rig r;
  rig_init(&r);
  r.settings.quiet = 1;
  step(&r, 0, 0, 0);
  CHECK("quiet: no input since the start, dark at once", sg_sleep_dark(&r.sleep));
  step(&r, 1, 100, 100);
  CHECK("quiet: a touch lights it", !sg_sleep_dark(&r.sleep));
  run(&r, 100, 1);
  run(&r, 200, 0);
  CHECK("quiet: still lit after the waking touch lifted", !sg_sleep_dark(&r.sleep));
  CHECK("quiet: the waking touch did nothing", r.taken == 0);
  /* A tap on the lit screen, then nothing. */
  run(&r, 1000, 0);
  run(&r, 100, 1);
  run(&r, 100, 0);
  CHECK("quiet: the next tap acts", r.inputs[SG_RAW_TOUCH] == 1);
  run(&r, 29600u, 0);
  CHECK("quiet: lit within 30 s of the last input", !sg_sleep_dark(&r.sleep));
  run(&r, 400u, 0);
  CHECK("quiet: dark 30 s after the last input began", sg_sleep_dark(&r.sleep));
}

/* The quiet time ends with screenOff 0: the screen lights, without a touch, in the turn that learns it. */
static void leaving_quiet_with_never_lights(void) {
  rig r;
  rig_init(&r);
  r.settings.quiet = 1;
  r.settings.screen_off_s = 0;
  run(&r, 60000u, 0);
  CHECK("leaving quiet: dark in the quiet time", sg_sleep_dark(&r.sleep));
  r.settings.quiet = 0;
  step(&r, 0, 0, 0);
  CHECK("leaving quiet: lit the same turn, no touch", !sg_sleep_dark(&r.sleep) && r.taken == 0);
  r.ever_dark = 0;
  run(&r, 2u * 3600u * 1000u, 0);
  CHECK("leaving quiet: never dark again with screenOff 0", !r.ever_dark);
}

/* A change of settings starts no count again: 600 s, after 400 s changed to 300 s: dark at once, since 300 s have
 * passed; and 300 s changed to 600 s after 200 s: dark 600 s after the screen became calm, not 600 s after the change. */
static void settings_change_does_not_restart_the_count(void) {
  rig r;
  rig_init(&r);
  run(&r, 400000u, 0);
  CHECK("change: lit at 400 s of 600", !sg_sleep_dark(&r.sleep));
  r.settings.screen_off_s = 300;
  step(&r, 0, 0, 0);
  CHECK("change: 300 s chosen after 400 s, dark at once", sg_sleep_dark(&r.sleep));

  rig_init(&r);
  r.settings.screen_off_s = 300;
  run(&r, 200000u, 0);
  r.settings.screen_off_s = 600;
  run(&r, 398000u, 0);
  CHECK("change: 600 s chosen after 200 s, lit before 600 s from calm", !sg_sleep_dark(&r.sleep));
  run(&r, 3000u, 0);
  CHECK("change: dark 600 s from calm, not from the change", sg_sleep_dark(&r.sleep));

  /* And the quiet time coming and going leaves the period's count where it was. */
  rig_init(&r);
  run(&r, 500000u, 0);
  r.settings.quiet = 1;
  step(&r, 0, 0, 0);
  CHECK("change: quiet with no input, dark", sg_sleep_dark(&r.sleep));
  r.settings.quiet = 0;
  step(&r, 0, 0, 0);
  CHECK("change: quiet over at 500 s of 600, lit", !sg_sleep_dark(&r.sleep));
  run(&r, 102000u, 0);
  CHECK("change: dark at 600 s from calm, the quiet time restarted nothing", sg_sleep_dark(&r.sleep));
}

/* No settings at all (NULL: the defaults) never darken a calm screen; the old fixed ten minutes are gone. */
static void defaults_never_darken(void) {
  rig r;
  int k;
  rig_init(&r);
  for (k = 0; k < 2 * 3600 * 50; k++) {
    r.now += TURN_MS;
    sg_sleep_turn(&r.sleep, &r.facts, NULL, r.now);
    if (sg_sleep_dark(&r.sleep)) r.ever_dark = 1;
  }
  CHECK("defaults: two calm, untouched hours, never dark", !r.ever_dark);
}

/* A finger held down past the quiet time's 30 s (on a calm screen a five-second hold opens the setup network, so this is
 * a finger whose press was spent: a setup note that ran out under it, an old silence). Its time is when it began: the
 * screen darkens under it, and the same finger still down lights nothing (no blink every 30 s) and answers nothing; it
 * stays dark until the finger lifts and a new touch comes. */
static void held_finger_does_not_light_a_dark_screen(void) {
  rig r;
  unsigned taken;
  rig_init(&r);
  r.settings.quiet = 1;
  step(&r, 0, 0, 0);
  CHECK("held: dark in the quiet time", sg_sleep_dark(&r.sleep));
  run(&r, 100, 1);
  run(&r, 200, 0);
  CHECK("held: a touch lights it", !sg_sleep_dark(&r.sleep));
  /* A new press, held: it is an input when it came down; its five seconds are a hold, as on any lit screen. */
  run(&r, 31000u, 1);
  CHECK("held: dark 30 s after the press began, the finger still down", sg_sleep_dark(&r.sleep));
  r.ever_dark = 0;
  taken = r.taken;
  run(&r, 95000u, 1);
  CHECK("held: the same finger lights nothing, for minutes", sg_sleep_dark(&r.sleep) && !sg_sleep_finger(&r.sleep, SG_FINGER_DOWN, r.now, NULL));
  CHECK("held: and answers nothing while dark", r.taken == taken);
  run(&r, 200, 0);
  CHECK("held: its lift lights nothing either", sg_sleep_dark(&r.sleep) && r.taken == taken);
  run(&r, 100, 1);
  CHECK("held: a new touch lights it", !sg_sleep_dark(&r.sleep));
  run(&r, 200, 0);
  CHECK("held: and that waking touch did nothing", r.taken == taken);
}

/* An unanswered reading under a held finger is no lift: the finger read after it is the same one and no new input, so
 * the quiet time's 30 s still count from when it came down, not from the reading after the fault. */
static void unanswered_reading_starts_no_count_again(void) {
  rig r;
  rig_init(&r);
  r.settings.quiet = 1;
  step(&r, 0, 0, 0);
  run(&r, 100, 1);
  run(&r, 200, 0);
  run(&r, 29000u, 1);
  step(&r, SG_FINGER_UNKNOWN, 0, 0);
  CHECK("fault under the finger: still lit at 29 s", !sg_sleep_dark(&r.sleep));
  run(&r, 2000u, 1);
  CHECK("fault under the finger: dark 30 s after it came down", sg_sleep_dark(&r.sleep));
}

/* Gemini review of #48: a calm screen dark in the quiet time lights at its end without a touch, and the controller,
 * asleep since nothing touched it, answers no reading for hours. The first touch on that lit screen is an ordinary
 * one, not the waking touch of the panel wait. */
static void first_touch_long_after_a_wake_without_one_acts(void) {
  rig r;
  rig_init(&r);
  sg_sleep_backlight(&r.sleep, 0);
  go_dark(&r);
  sg_sleep_backlight(&r.sleep, 1);
  r.facts.calm = 0; /* lit by the decision, no finger */
  step(&r, SG_FINGER_UNKNOWN, 0, 0);
  sg_sleep_backlight(&r.sleep, 0);
  CHECK("wake without a touch: lit", !sg_sleep_dark(&r.sleep));
  run(&r, 2u * 60u * 60u * 1000u, SG_FINGER_UNKNOWN); /* the controller sleeps on */
  step(&r, SG_FINGER_DOWN, 100, 100);
  step(&r, SG_FINGER_UP, 100, 100);
  CHECK("wake without a touch: a touch hours later is one tap", r.taken == 1 && r.inputs[SG_RAW_TOUCH] == 1);
}

int main(void) {
  first_touch_long_after_a_wake_without_one_acts();
  sg_sleep_facts calm = {1, 0, 0, 0, 0};
  assert(sg_sleep_calm(&calm));
  sg_sleep_facts f = calm; f.calm = 0;          assert(!sg_sleep_calm(&f)); /* Review Focus 2 */
  f = calm; f.alert_frame = 1;                  assert(!sg_sleep_calm(&f));
  f = calm; f.pairing = 1;                      assert(!sg_sleep_calm(&f));
  f = calm; f.setup_or_menu = 1;                assert(!sg_sleep_calm(&f));
  f = calm; f.confirm = 1;                      assert(!sg_sleep_calm(&f));
  assert(sg_sleep_wake_eats_touch(1));          /* Review Focus 1 */
  assert(!sg_sleep_wake_eats_touch(0));
  /* Not a fact the rule knows of: anything but 0 counts as true, so a fact set to 2 keeps the screen lit too. */
  f = calm; f.confirm = 2;                      assert(!sg_sleep_calm(&f));
  /* No facts at all is not calm. */
  assert(!sg_sleep_calm(NULL));

  /* The loop's step. */
  waking_hold_does_nothing();
  waking_tap_does_nothing();
  waking_swipe_does_nothing();
  next_touch_acts();
  leaving_calm_lights_without_touch();
  never_dark_unless_calm();
  touch_keeps_it_lit();
  waking_finger_through_a_failed_reading_answers_nothing();
  silent_controller_ends_the_waking_touch();
  stayed_down_through_a_fault_answers_nothing();
  waking_lift_ends_an_old_silence();
  refused_during_the_outage_commits_nothing();
#ifndef SG_TEST_NO_OPENED
  finger_held_across_touch_opening_answers_nothing();
#endif
  backlight_waits_for_the_frame();
  touch_during_a_failed_wake_answers_nothing();
  touch_during_the_successful_wake_wait_answers_nothing();
  waking_finger_read_again_after_a_fault_answers_nothing();
  unanswered_reading_ends_the_press();
  missed_lifts_then_the_hold_opens_setup();
  dark_chip_sleeps_and_a_touch_wakes_it();
  finger_held_through_a_fault_answers_nothing();
  silence_reached_by_the_reading_that_ends_it();
  one_failed_reading_under_the_finger_answers_nothing();
  controller_reset_is_rewritten_at_the_next_answer();
  opposite_swipes_around_a_missed_lift(0);
  opposite_swipes_around_a_missed_lift(1);
#ifndef SG_TEST_NO_STARTER
  touch_start_is_tried_again();
#endif
#ifndef SG_TEST_NO_KEEPER
  keeper_writes_and_checks();
#endif
  never_stays_lit();
  period_of_300_seconds();
  quiet_time_darkens_after_30_seconds();
  leaving_quiet_with_never_lights();
  settings_change_does_not_restart_the_count();
  defaults_never_darken();
  held_finger_does_not_light_a_dark_screen();
  unanswered_reading_starts_no_count_again();
  printf("sleep_rule_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
