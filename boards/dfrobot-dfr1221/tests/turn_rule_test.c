/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of what the loop's turn decides (../main/turn_rule.c), run as app_main.c runs it, a turn every 20 ms, with
 * the setup session as setup_net.c publishes it:
 *   - a setup session whose task could not be made is said once and not tried again on every turn, and the note can
 *     be taken away (final review 37, finding 4);
 *   - closing it keeps the screen covered (the flow stands still) until the task has closed its network, and a close
 *     the task refused (a network already being tried) shows that network being tried (finding 3);
 *   - the reset chosen on the setup screen is asked of the flow once, after the task ended (finding 2);
 *   - a session that ended on a fault stops the turn (finding 10);
 *   - a finger that came down before a question appeared answers nothing on it (finding 1), through the shared press
 *     reading (../../common/lvgl/src/press.c);
 *   - the setup network taking the screen ends a reset question that stood: "Cancel" leads back to the device's own
 *     screen, never to "erase" (second re-review), on the real flow (../../core).
 * Build: from boards/dfrobot-dfr1221,
 *   cc -std=c11 -Wall -Wextra -Werror -I main -I ../esp-common/sg_esp -I ../esp-common/sg_esp/tests/stubs \
 *     -I ../common/lvgl/src -I ../../core/include -I ../../core/third_party/monocypher tests/turn_rule_test.c \
 *     main/turn_rule.c main/worker_lane.c ../common/lvgl/src/press.c, every ../../core/src .c and ../../core/third_party/monocypher .c, -lm \
 *     -o /tmp/turn_rule_test && /tmp/turn_rule_test
 */
#include <stdio.h>
#include <string.h>

#include "press.h"
#include "turn_rule.h"
#include "worker_lane.h"

static int failures, checks;

#define CHECK(name, cond)                                                \
  do {                                                                   \
    checks++;                                                            \
    if (!(cond)) {                                                       \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                        \
    }                                                                    \
  } while (0)

#define TURN_MS 20u

/* The loop around the gate, as app_main.c has it: the session as the task publishes it, what the turn did. */
typedef struct {
  sg_setup_gate gate;
  sg_setup_net_state st;
  uint64_t now;
  bool start_ok;      /* what sg_setup_net_start says when it is called */
  bool lock_fails;    /* sg_setup_net_start fails before it starts a session (no lock) */
  bool close_refused; /* sg_setup_net_close refuses (a network is being tried) */
  unsigned starts, closes, resets, faults, flow_steps;
  bool on;
  bool worker_busy;  /* a request to the hub is out: the start waits */
  bool worker_running; /* a call is still running, given up on or not */
  bool shown;        /* the setup screen was on the glass the turn before (app.setup_shown) */
  bool tap;          /* a tap is taken this turn, not on an item */
  unsigned flow_taps; /* taps the turn gave the flow */
  sg_flow flow;      /* the real flow, behind the setup screen */
  sg_flow_tick t;
} rig;

static uint8_t random_byte(void *ctx) {
  (void)ctx;
  return 7;
}

static void rig_init(rig *r, bool have_saved) {
  memset(r, 0, sizeof *r);
  r->now = 1000;
  r->start_ok = true;
  sg_setup_gate_init(&r->gate, have_saved, r->now);
  /* A paired device whose company is confirmed. */
  sg_flow_init(&r->flow, NULL, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", random_byte, NULL, 0);
  r->t.now_s = 1000;
  r->t.wall_unix = 1796120100u;
  r->t.clock_known = 1;
  r->t.net_up = 1;
}

/* What the flow puts on the glass now. */
static sg_screen flow_screen(rig *r) {
  sg_flow_view v;
  r->t.mono_ms = r->now;
  sg_flow_view_get(&r->flow, &r->t, &v);
  return v.screen;
}

/* sg_setup_net_start, as setup_net.c does it: a new session that is opening, or one that ends at once as UNAVAILABLE
 * when its task cannot be made; nothing at all when there is no lock. */
static bool fake_start(rig *r) {
  r->starts++;
  if (r->lock_fails) return false;
  if (r->st.running) return false;
  r->st.session++;
  r->st.running = true;
  r->st.phase = SG_SETUP_NET_OPENING;
  if (!r->start_ok) {
    r->st.running = false;
    r->st.phase = SG_SETUP_NET_UNAVAILABLE;
    return false;
  }
  return true;
}

/* One turn: read, start, the touch on item `item` (-1: none), cover, the flow step, the reset. As turn() in
 * app_main.c. */
static void turn(rig *r, int item) {
  int said;
  bool seen;
  r->now += TURN_MS;
  said = sg_setup_gate_read(&r->gate, &r->st, false, r->now);
  if (said == SG_SETUP_READ_FAULT) {
    r->faults++;
    return; /* the turn stops before the flow */
  }
  if (sg_setup_gate_may_start(&r->gate, &r->st, r->worker_busy, r->worker_running, r->now)) {
    bool ok = fake_start(r);
    sg_setup_gate_started(&r->gate, ok, &r->st, r->now);
  }
  r->on = sg_setup_gate_on(&r->gate, &r->st);
  seen = r->on;
  if (r->on && item >= 0 && sg_setup_gate_choose(&r->gate, &r->st, item) == SG_SETUP_DO_CLOSE_SESSION) {
    r->closes++;
    if (r->close_refused) sg_setup_gate_refused(&r->gate);
  }
  r->on = sg_setup_gate_on(&r->gate, &r->st);
  if (r->tap) {
    /* As turn() routes it: the setup screen's while it had the screen, the turn before or now; else the flow's. */
    if (!sg_turn_input_is_setups(r->shown, seen)) r->flow_taps++;
    r->tap = false;
  }
  sg_turn_setup_took_screen(&r->flow, r->shown, seen);
  if (!r->on && sg_setup_gate_take_reset(&r->gate, &r->st)) {
    r->resets++;
    sg_flow_ask_reset(&r->flow);
  }
  r->shown = r->on;
  if (!r->on) r->flow_steps++;
}

static void turns(rig *r, unsigned n) {
  unsigned i;
  for (i = 0; i < n; i++) turn(r, -1);
}

static void open_session(rig *r) {
  rig_init(r, false);
  turn(r, -1); /* asked for at start: started */
  r->st.phase = SG_SETUP_NET_OPEN;
  turn(r, -1);
}

/* The task ended: as end() in setup_net.c. */
static void task_ends(rig *r, sg_setup_net_phase outcome) {
  r->st.phase = outcome;
  r->st.running = false;
}

/* ---- finding 4: the task cannot be made ---- */

static void start_failure_said_once(void) {
  rig r;
  unsigned before;
  rig_init(&r, false);
  r.start_ok = false;
  turn(&r, -1);
  CHECK("start fails: tried once", r.starts == 1);
  CHECK("start fails: the setup screen stands with the outcome", r.on && r.gate.note_until_ms != 0);
  CHECK("start fails: the note says it could not be opened", r.gate.note_phase == SG_SETUP_NET_UNAVAILABLE);
  CHECK("start fails: the note can be taken away", sg_setup_gate_offer(&r.gate, &r.st) == SG_SETUP_OFFER_DISMISS);
  before = r.flow_steps;
  turns(&r, (SG_SETUP_NOTE_MS - 100u) / TURN_MS);
  CHECK("start fails: not tried again on every turn", r.starts == 1);
  CHECK("start fails: the flow stands while the note is said", r.flow_steps == before);
  turns(&r, 200u / TURN_MS);
  CHECK("start fails: the note ends by itself", !r.on && r.gate.note_until_ms == 0);
  turns(&r, 60000u / TURN_MS);
  CHECK("start fails: a minute later, still not tried again", r.starts == 1);
  CHECK("start fails: the flow runs again", r.flow_steps > before);
  /* Asked for again: tried again, once. */
  sg_setup_gate_hold(&r.gate, &r.st, r.now);
  turns(&r, 10);
  CHECK("start fails: a new hold tries once more", r.starts == 2);
}

static void start_failure_dismissed(void) {
  rig r;
  rig_init(&r, false);
  r.start_ok = false;
  turn(&r, -1);
  turn(&r, 0);
  CHECK("start fails, note taken away: off the screen at once", !r.on);
  turns(&r, 50);
  CHECK("start fails, note taken away: not tried again", r.starts == 1);
}

static void start_failure_without_a_session(void) {
  rig r;
  rig_init(&r, false);
  r.lock_fails = true;
  turn(&r, -1);
  CHECK("no lock: said as could not be opened", r.on && r.gate.note_phase == SG_SETUP_NET_UNAVAILABLE);
  turns(&r, 500);
  CHECK("no lock: tried once", r.starts == 1);
  CHECK("no lock: off the screen after the note", !r.on);
}

/* ---- finding 3: closing keeps the screen until the task ended ---- */

static void close_waits_for_the_task(void) {
  rig r;
  unsigned steps;
  open_session(&r);
  CHECK("open: cancel and reset offered", sg_setup_gate_offer(&r.gate, &r.st) == SG_SETUP_OFFER_CANCEL_RESET);
  steps = r.flow_steps;
  turn(&r, SG_SETUP_ITEM_CANCEL);
  CHECK("cancel: the session is told", r.closes == 1);
  CHECK("cancel: still covered while the task closes its network", r.on);
  CHECK("cancel: the screen says it is closing", sg_setup_gate_closing(&r.gate, &r.st));
  CHECK("cancel: nothing to touch while it closes", sg_setup_gate_offer(&r.gate, &r.st) == SG_SETUP_OFFER_NONE);
  /* The task still in its 1.5 s after a form, then shutting the servers down: well over a second. */
  turns(&r, 2000u / TURN_MS);
  CHECK("cancel: covered for as long as the task runs", r.on && r.flow_steps == steps);
  r.st.phase = SG_SETUP_NET_CLOSED; /* the task's last moment: closed, going back to the saved network */
  turns(&r, 3);
  CHECK("cancel: covered until the task has ended, closing said", r.on && sg_setup_gate_closing(&r.gate, &r.st) && r.flow_steps == steps);
  task_ends(&r, SG_SETUP_NET_CLOSED);
  turn(&r, -1);
  CHECK("cancel: off the screen once the task ended", !r.on && r.flow_steps == steps + 1);
  CHECK("cancel: no note", r.gate.note_until_ms == 0);
  /* The setup network could not be opened after all (the scan was under way): the person closed it, nothing to say. */
  open_session(&r);
  r.st.phase = SG_SETUP_NET_OPENING;
  turn(&r, SG_SETUP_ITEM_CANCEL);
  task_ends(&r, SG_SETUP_NET_UNAVAILABLE);
  turn(&r, -1);
  CHECK("cancel while opening, then it could not open: nothing said", !r.on && r.gate.note_until_ms == 0);
}

static void close_refused_shows_trying(void) {
  rig r;
  open_session(&r);
  r.close_refused = true;
  r.st.phase = SG_SETUP_NET_TRYING; /* the task said TRYING first, under its lock */
  turn(&r, SG_SETUP_ITEM_CANCEL);
  CHECK("refused close: nothing offered while trying, so nothing asked", r.closes == 0);
  /* The touch landed on the OPEN screen in the same turn the task said TRYING: as the loop sees it, OPEN. */
  open_session(&r);
  r.close_refused = true;
  turn(&r, SG_SETUP_ITEM_CANCEL);
  CHECK("refused close: the session was asked", r.closes == 1);
  r.st.phase = SG_SETUP_NET_TRYING;
  turn(&r, -1);
  CHECK("refused close: not closing, the network is being tried", r.on && !sg_setup_gate_closing(&r.gate, &r.st));
  CHECK("refused close: no reset left behind", !r.gate.reset_after);
}

/* ---- finding 2: the reset from the setup screen ---- */

static void reset_after_the_task(void) {
  rig r;
  unsigned i;
  open_session(&r);
  turn(&r, SG_SETUP_ITEM_RESET);
  CHECK("reset: the session is closed first", r.closes == 1);
  turns(&r, 50);
  CHECK("reset: not asked while the task runs", r.resets == 0 && r.on);
  /* The rule itself, not only the loop's order: asked directly while the task runs, it gives nothing and keeps it. */
  CHECK("reset: the rule refuses while the task runs", sg_setup_gate_take_reset(&r.gate, &r.st) == 0 && r.gate.reset_after);
  task_ends(&r, SG_SETUP_NET_CLOSED);
  turn(&r, -1);
  CHECK("reset: asked once the task ended", r.resets == 1 && !r.on);
  for (i = 0; i < 50; i++) turn(&r, -1);
  CHECK("reset: asked once", r.resets == 1);
  /* Chosen before the session started: nothing to close, asked at once. */
  rig_init(&r, true);
  sg_setup_gate_hold(&r.gate, &r.st, r.now);
  r.gate.wanted_ms = r.now;
  CHECK("reset before start: offered", sg_setup_gate_offer(&r.gate, &r.st) == SG_SETUP_OFFER_CANCEL_RESET);
  r.gate.wanted = true;
  {
    /* The turn as the loop has it, with the start held back by a request to the hub. */
    r.now += TURN_MS;
    (void)sg_setup_gate_read(&r.gate, &r.st, true, r.now);
    CHECK("reset before start: nothing to close", sg_setup_gate_choose(&r.gate, &r.st, SG_SETUP_ITEM_RESET) == SG_SETUP_DO_NOTHING);
    CHECK("reset before start: off the screen", !sg_setup_gate_on(&r.gate, &r.st));
    CHECK("reset before start: asked", sg_setup_gate_take_reset(&r.gate, &r.st) == 1);
    CHECK("reset before start: once", sg_setup_gate_take_reset(&r.gate, &r.st) == 0);
  }
  /* Cancel is not reset. */
  open_session(&r);
  turn(&r, SG_SETUP_ITEM_CANCEL);
  task_ends(&r, SG_SETUP_NET_CLOSED);
  turns(&r, 5);
  CHECK("cancel asks no reset", r.resets == 0);
}

/* ---- finding 10: a fault stops the turn ---- */

static void fault_stops_the_turn(void) {
  rig r;
  unsigned steps;
  open_session(&r);
  r.st.phase = SG_SETUP_NET_TRYING;
  turn(&r, -1);
  steps = r.flow_steps;
  task_ends(&r, SG_SETUP_NET_FAULT);
  turn(&r, -1);
  CHECK("fault: said", r.faults == 1);
  CHECK("fault: no flow step in that turn", r.flow_steps == steps);
}

/* ---- the start's wait for a saved network ---- */

static void saved_network_wait(void) {
  rig r;
  rig_init(&r, true);
  turns(&r, (SG_SETUP_SAVED_WAIT_MS - 1000u) / TURN_MS);
  CHECK("saved network: not opened while it is waited for", r.starts == 0);
  turns(&r, 2000u / TURN_MS);
  CHECK("saved network: opened once it did not come up", r.starts == 1);
}

/* ---- finding 1: a question takes no finger that came down before it ---- */

static void question_takes_no_earlier_finger(void) {
  sg_press finger;
  sg_raw_input in;
  int voided;
  CHECK("question: the company question is new after reading", sg_question_is_new(SG_SCREEN_CONNECTING, "", SG_SCREEN_CONFIRM, "Acme"));
  CHECK("question: a new name is a new question", sg_question_is_new(SG_SCREEN_CONFIRM, "Acme", SG_SCREEN_CONFIRM, "Acme Ltd"));
  CHECK("question: the reset question is new", sg_question_is_new(SG_SCREEN_STATUS, "", SG_SCREEN_RESET_CONFIRM, NULL));
  CHECK("question: the same question is not new", !sg_question_is_new(SG_SCREEN_CONFIRM, "Acme", SG_SCREEN_CONFIRM, "Acme"));
  CHECK("question: the status is no question", !sg_question_is_new(SG_SCREEN_CONFIRM, "Acme", SG_SCREEN_STATUS, "Acme"));
  /* The finger comes down on "connecting"; the turn that puts up the question runs at 1300 (it has read the finger
   * already); the finger lifts over "correct" at 1400. Down at 1000, and down in the same millisecond as that turn (a
   * reading and the turn's tick can share one): a comparison of times lets the second through. */
  {
    static const uint64_t down_at[2] = {1000, 1300};
    unsigned k;
    for (k = 0; k < 2; k++) {
      for (voided = 0; voided < 2; voided++) {
        memset(&finger, 0, sizeof finger);
        (void)sg_press_touch(&finger, 1, 120, 300, down_at[k]);
        if (voided && sg_question_is_new(SG_SCREEN_CONNECTING, "", SG_SCREEN_CONFIRM, "Acme")) sg_turn_spend_finger(&finger);
        in = sg_press_touch(&finger, 0, 120, 300, 1400);
        if (voided) CHECK(k ? "question: a finger down in the turn's own millisecond answers nothing" : "question: the finger from before answers nothing",
                          in.kind == SG_RAW_NONE);
        else CHECK("question: without the rule the same finger would answer (the check can fail)", in.kind == SG_RAW_TOUCH);
      }
    }
  }
  /* Leaving the setup screens (after "Reset", the reset question comes up the same turn): the same. */
  memset(&finger, 0, sizeof finger);
  (void)sg_press_touch(&finger, 1, 200, 300, 2000);
  sg_turn_spend_finger(&finger); /* the uncovering turn at 2000 */
  in = sg_press_touch(&finger, 0, 200, 300, 2100);
  CHECK("uncover: a finger down in the turn's own millisecond answers nothing", in.kind == SG_RAW_NONE);
  (void)sg_press_touch(&finger, 1, 200, 300, 2000);
  sg_turn_spend_finger(&finger);
  in = sg_press_tick(&finger, 2000 + SG_PRESS_HOLD_MS + 10);
  CHECK("uncover: nor its hold", in.kind == SG_RAW_NONE);
  /* A finger that comes down on the question, in a later turn, does answer. */
  memset(&finger, 0, sizeof finger);
  sg_turn_spend_finger(&finger);
  (void)sg_press_touch(&finger, 1, 120, 300, 1350);
  in = sg_press_touch(&finger, 0, 120, 300, 1450);
  CHECK("question: a finger that came down on it answers", in.kind == SG_RAW_TOUCH);
}

/* ---- second re-review: the reset question, the hold, "Cancel" ---- */

/* The reset question stands; a hold asks for the setup network (app_main.c: the gate's hold); the setup screen's
 * `item` is touched, before the session started (a request to the hub holds the start back) or on the open session.
 * What the flow shows once the setup network is off the screen. */
static sg_screen after_setup(int item, bool before_start) {
  rig r;
  unsigned i;
  rig_init(&r, true);
  turn(&r, -1);
  sg_flow_ask_reset(&r.flow);
  CHECK("reset question: on the glass before the hold", flow_screen(&r) == SG_SCREEN_RESET_CONFIRM);
  r.worker_busy = before_start;
  sg_setup_gate_hold(&r.gate, &r.st, r.now);
  if (before_start) {
    turn(&r, item);
    CHECK("before start: nothing was started", r.starts == 0 && r.closes == 0);
  } else {
    turn(&r, -1);
    r.st.phase = SG_SETUP_NET_OPEN;
    turn(&r, -1);
    turn(&r, item);
    CHECK("open session: closed", r.closes == 1);
    task_ends(&r, SG_SETUP_NET_CLOSED);
  }
  for (i = 0; i < 5; i++) turn(&r, -1);
  CHECK("setup: off the screen", !r.on);
  return flow_screen(&r);
}

static void setup_ends_the_reset_question(void) {
  unsigned k;
  for (k = 0; k < 2; k++) {
    CHECK(k ? "cancel on the open session: back to the device's screen, not to erase" : "cancel before start: back to the device's screen, not to erase",
          after_setup(SG_SETUP_ITEM_CANCEL, k == 0) != SG_SCREEN_RESET_CONFIRM);
    CHECK(k ? "reset on the open session: the question is asked" : "reset before start: the question is asked",
          after_setup(SG_SETUP_ITEM_RESET, k == 0) == SG_SCREEN_RESET_CONFIRM);
  }
  /* The rule itself: only the turn the setup network comes up. */
  {
    rig r;
    rig_init(&r, true);
    sg_flow_ask_reset(&r.flow);
    sg_turn_setup_took_screen(&r.flow, true, true);
    CHECK("rule: setup already on the glass ends nothing", flow_screen(&r) == SG_SCREEN_RESET_CONFIRM);
    sg_turn_setup_took_screen(&r.flow, false, false);
    CHECK("rule: no setup ends nothing", flow_screen(&r) == SG_SCREEN_RESET_CONFIRM);
    sg_turn_setup_took_screen(&r.flow, false, true);
    CHECK("rule: setup coming up ends it", flow_screen(&r) != SG_SCREEN_RESET_CONFIRM);
  }
}

/* CodeRabbit on 37 (app_main.c:536): a tap on a setup note in the turn the note runs out was on the note, not on the
 * status screen behind it: the flow does not take it (it would silence reminders). The next tap is the flow's. */
static void expiring_note_keeps_its_tap(void) {
  rig r;
  rig_init(&r, false);
  r.start_ok = false;
  turn(&r, -1);
  CHECK("note: said", r.on && r.gate.note_until_ms != 0);
  while (r.now + TURN_MS < r.gate.note_until_ms) turn(&r, -1);
  CHECK("note: still on the glass the turn before it runs out", r.on);
  r.tap = true;
  turn(&r, -1);
  CHECK("note: gone this turn", !r.on);
  CHECK("note: the tap on it is not the flow's", r.flow_taps == 0);
  r.tap = true;
  turn(&r, -1);
  CHECK("note: the next tap is the flow's", r.flow_taps == 1);
  /* A tap on a note that still stands is the setup screen's. */
  rig_init(&r, false);
  r.start_ok = false;
  turn(&r, -1);
  r.tap = true;
  turn(&r, -1);
  CHECK("note: a tap while it stands is not the flow's", r.flow_taps == 0 && r.on);
}

/* CodeRabbit on 37 (app_main.c:666): a dark screen that lights again starts the views from the status view, not from
 * the hub view that stood when it went dark (spec/device.md 10). */
static void lit_again_starts_from_the_status(void) {
  static const char *const hubs[2] = {"hub-a", "hub-b"};
  const sg_rotation_live live = {NULL, 0, hubs, 2};
  sg_rotation rot;
  uint64_t t = 1000;
  sg_rotation_init(&rot);
  CHECK("lit again: the turn starts at the status", strcmp(sg_rotation_showing(&rot, SG_LEVEL_CALM, 1, t, 0, &live), SG_VIEW_STATUS_ID) == 0);
  t += 10000;
  CHECK("lit again: then the hub view", strcmp(sg_rotation_showing(&rot, SG_LEVEL_CALM, 1, t, 0, &live), "hub-a") == 0);
  /* Dark now, nothing drawn; lit again a minute later. */
  t += 60000;
  sg_turn_lit_again(&rot, t);
  CHECK("lit again: the status first", strcmp(sg_rotation_showing(&rot, SG_LEVEL_CALM, 1, t + 20, 0, &live), SG_VIEW_STATUS_ID) == 0);
  CHECK("lit again: for its whole time", strcmp(sg_rotation_showing(&rot, SG_LEVEL_CALM, 1, t + 8000, 0, &live), SG_VIEW_STATUS_ID) == 0);
  CHECK("lit again: then the turn goes on", strcmp(sg_rotation_showing(&rot, SG_LEVEL_CALM, 1, t + 9100, 0, &live), "hub-a") == 0);
}


/* ---- re-review 17 of 37 (Sourcery #4/#5): a hub request that never ends holds nothing up ---- */

/* The hub lane as worker.c submits it. Built with SG_TEST_OLD_HUB_LANE (against 1d45b37's worker_lane.c) it is the
 * unbounded lane of before. */
#ifdef SG_TEST_OLD_HUB_LANE
#define HUB_BOUND 0u
#else
#define HUB_BOUND SG_HUB_LANE_BOUND_MS
#endif

/* The worker's part of a turn: the hub lane looked at, and a request given up on told to the flow as failed (as
 * sg_worker_take and sg_worker_result do). Returns 1 on the turn it gave up. */
static int hub_turn(rig *r, sg_lane *hub) {
  int gave_up = sg_lane_take(hub, r->now) == SG_LANE_GAVE_UP;
  if (gave_up) {
    sg_flow_result failed;
    memset(&failed, 0, sizeof failed);
    r->t.mono_ms = r->now;
    sg_flow_done(&r->flow, SG_JOB_STATUS, &failed, &r->t);
  }
  r->worker_busy = sg_lane_waiting(hub) != 0;
  r->worker_running = sg_lane_running(hub) != 0;
  return gave_up;
}

static void stuck_hub_request_holds_nothing_up(void) {
  rig r;
  sg_lane hub;
  uint64_t asked;
  unsigned gave_up = 0;
  sg_job job;
  /* The setup network, held for while a status request is stuck (a hub that trickles its answer). */
  rig_init(&r, true);
  sg_lane_init(&hub);
  r.t.mono_ms = r.now;
  CHECK("stuck hub: a status request out", sg_flow_step(&r.flow, &r.t) == SG_JOB_STATUS);
  CHECK("stuck hub: submitted", sg_lane_submit(&hub, r.now, HUB_BOUND) != 0 || HUB_BOUND == 0);
  if (HUB_BOUND == 0) (void)sg_lane_submit(&hub, r.now, 0);
  sg_setup_gate_hold(&r.gate, &r.st, r.now);
  asked = r.now;
  while (r.now < asked + 3600u * 1000u && r.starts == 0) {
    gave_up += (unsigned)hub_turn(&r, &hub);
    turn(&r, -1);
  }
  CHECK("stuck hub: given up once", gave_up == 1);
  CHECK("stuck hub: the setup network opens", r.starts == 1);
  CHECK("stuck hub: within the bound and the late-call wait",
        r.now <= asked + SG_HUB_LANE_BOUND_MS + SG_SETUP_LATE_CALL_WAIT_MS + 2u * TURN_MS);
  /* The late call returns: dropped, and the lane takes the next request. */
  CHECK("stuck hub: a late answer is dropped", sg_lane_finish(&hub, hub.ticket, r.now) == 0);
  CHECK("stuck hub: nothing handed over for it", sg_lane_take(&hub, r.now) == SG_LANE_NOTHING);
  CHECK("stuck hub: the lane takes a new request", sg_lane_submit(&hub, r.now, HUB_BOUND) != 0);

  /* The reset question, answered "erase" while the status request is stuck: the erase goes out once the request is
   * given up on. */
  rig_init(&r, true);
  sg_lane_init(&hub);
  r.t.mono_ms = r.now;
  CHECK("stuck hub, reset: a status request out", sg_flow_step(&r.flow, &r.t) == SG_JOB_STATUS);
  if (sg_lane_submit(&hub, r.now, HUB_BOUND) == 0) (void)sg_lane_submit(&hub, r.now, 0);
  sg_flow_ask_reset(&r.flow);
  CHECK("stuck hub, reset: the question is up", flow_screen(&r) == SG_SCREEN_RESET_CONFIRM);
  sg_flow_presented(&r.flow, r.now);
  r.now += 2u * SG_FLOW_COMMIT_GUARD_MS;
  r.t.mono_ms = r.now;
  r.t.input = SG_IN_SECONDARY;
  r.t.input_down_ms = r.now - 100u;
  job = sg_flow_step(&r.flow, &r.t);
  r.t.input = SG_IN_NONE;
  CHECK("stuck hub, reset: erase chosen, nothing out yet", job == SG_JOB_NONE);
  asked = r.now;
  while (r.now < asked + 3600u * 1000u && job != SG_JOB_WIPE_ALL) {
    r.now += TURN_MS;
    (void)hub_turn(&r, &hub);
    r.t.mono_ms = r.now;
    job = sg_flow_step(&r.flow, &r.t);
  }
  CHECK("stuck hub, reset: the erase goes out", job == SG_JOB_WIPE_ALL);
  CHECK("stuck hub, reset: once the request is given up on", r.now <= asked + SG_HUB_LANE_BOUND_MS + 2u * TURN_MS);
}

int main(void) {
  stuck_hub_request_holds_nothing_up();
  start_failure_said_once();
  start_failure_dismissed();
  start_failure_without_a_session();
  close_waits_for_the_task();
  close_refused_shows_trying();
  reset_after_the_task();
  fault_stops_the_turn();
  saved_network_wait();
  question_takes_no_earlier_finger();
  setup_ends_the_reset_question();
  expiring_note_keeps_its_tap();
  lit_again_starts_from_the_status();
  printf("turn_rule_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
