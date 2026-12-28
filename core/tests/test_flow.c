/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

#define ID "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9"
#define OTHER_ID "11111111-2222-4333-8444-555555555555"
#define PENDING_BODY "{\"status\":\"pending\",\"expiresAt\":\"2026-12-01T10:15:00.000Z\"}"
#define ENROLLED_BODY "{\"status\":\"enrolled\",\"deviceId\":\"" ID "\"}"
#define EXPIRES 1796120100u /* 2026-12-01T10:15:00Z */

#define HEAD "{\"v\":1,\"company\":{\"name\":\"Acme\"},\"headline\":{"
#define TAIL ",\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0},\"fresh\":true,\"showNames\":true," \
             "\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":15}"
#define TAIL_NO_NAMES ",\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0},\"fresh\":true,\"showNames\":false," \
                      "\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":15}"
#define CALM HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL
#define CALM_NO_NAMES HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"000000000000000a\",\"items\":[]}" TAIL_NO_NAMES
#define CRITICAL_NO_NAMES HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":1,\"revision\":\"000000000000000b\",\"items\":[{\"kind\":\"vps\",\"name\":null,\"since\":\"2026-12-01T09:12:00.000Z\"}]}" TAIL_NO_NAMES
#define PENDING HEAD "\"level\":\"decision_pending\",\"label\":\"decisions_pending\",\"count\":1,\"revision\":\"0000000000000004\",\"items\":[]}" TAIL
#define STALE HEAD "\"level\":\"unknown\",\"label\":\"monitoring_stale\",\"count\":0,\"revision\":\"0000000000000005\",\"items\":[]}" TAIL
#define ITEM "{\"kind\":\"vps\",\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"}"
#define CRIT HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c2\",\"items\":[" ITEM "]}" TAIL
#define OTHER_CALM "{\"v\":1,\"company\":{\"name\":\"Other Ltd\"},\"headline\":{" "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL
#define CRIT_NONE HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c3\",\"items\":[]}" TAIL
#define CRIT_TWO HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c4\",\"items\":[" ITEM "," ITEM "]}" TAIL
#define CRIT_THREE HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":3,\"revision\":\"00000000000000c5\",\"items\":[" ITEM "]}" TAIL
#define V2 "{\"v\":2,\"company\":{\"name\":\"Acme\"}}"

static uint32_t rng_state = 1;
static uint32_t rnd(void) {
  rng_state = rng_state * 1664525u + 1013904223u;
  return rng_state >> 8;
}
static uint8_t random_byte(void *ctx) {
  (void)ctx;
  return (uint8_t)rnd();
}
static uint8_t broken_random(void *ctx) {
  (void)ctx;
  return 0xff; /* never a character of the alphabet */
}

/* A board in a box: a clock, a network, and what it was last asked to do. */
typedef struct {
  sg_flow f;
  sg_flow_tick t;
} rig;

static void rig_init(rig *r, const char *code, const char *device_id, const char *confirmed, int hold_resets) {
  memset(r, 0, sizeof *r);
  r->t.now_s = 1000;
  r->t.wall_unix = EXPIRES - 600;
  r->t.clock_known = 1;
  r->t.net_up = 1;
  sg_flow_init(&r->f, code, device_id, confirmed, random_byte, NULL, hold_resets);
}
static sg_flow_view view(rig *r);
/* A turn of a board's loop: step, then draw. */
static sg_job step(rig *r) {
  sg_job job;
  r->t.input = SG_IN_NONE;
  job = sg_flow_step(&r->f, &r->t);
  view(r);
  return job;
}
/* A person looks before pressing: a press comes after the guard of a committing button (SG_FLOW_COMMIT_GUARD_MS).
 * Only the clock of what blinks and turns moves; the presses that come too soon are tried in their own test. */
static void look(rig *r) { r->t.mono_ms += SG_FLOW_COMMIT_GUARD_MS; }
static sg_job press(rig *r, sg_input input) {
  sg_job job;
  look(r);
  r->t.input = input;
  job = sg_flow_step(&r->f, &r->t);
  r->t.input = SG_IN_NONE;
  view(r);
  return job;
}
/* The input arrives before the board drew again. */
static sg_job press_undrawn(rig *r, sg_input input) {
  sg_job job;
  look(r);
  r->t.input = input;
  job = sg_flow_step(&r->f, &r->t);
  r->t.input = SG_IN_NONE;
  return job;
}
static void pass(rig *r, uint64_t seconds) {
  r->t.now_s += seconds;
  r->t.mono_ms += seconds * 1000u;
  r->t.wall_unix += seconds;
}
static void done_ok(rig *r, sg_job job, int ok) {
  sg_flow_result res = {0};
  res.ok = ok;
  sg_flow_done(&r->f, job, &res, &r->t);
}
static void enroll_answer(rig *r, int status, const char *body) {
  sg_flow_result res = {0};
  sg_enroll_reply reply = {0};
  reply.transport = SG_TRANSPORT_OK;
  reply.http_status = status;
  reply.body = body;
  reply.body_len = body ? strlen(body) : 0;
  res.ok = 1;
  res.enroll = &reply;
  sg_flow_done(&r->f, SG_JOB_ENROLL, &res, &r->t);
}
static void status_answer(rig *r, int status, const char *body) {
  sg_flow_result res = {0};
  sg_status_reply reply = {0};
  reply.transport = SG_TRANSPORT_OK;
  reply.http_status = status;
  reply.body = body;
  reply.body_len = body ? strlen(body) : 0;
  res.ok = 1;
  res.status = &reply;
  sg_flow_done(&r->f, SG_JOB_STATUS, &res, &r->t);
}
static void status_lost(rig *r) {
  sg_flow_result res = {0};
  sg_status_reply reply = {0};
  reply.transport = SG_TRANSPORT_NETWORK;
  res.ok = 1;
  res.status = &reply;
  sg_flow_done(&r->f, SG_JOB_STATUS, &res, &r->t);
}
/* What the flow would return, without telling it that it was drawn. */
static void sg_flow_view_peek(const sg_flow *f, const sg_flow_tick *t, sg_flow_view *out) {
  sg_flow copy = *f;
  sg_flow_view_get(&copy, t, out);
  if (out->company) out->company = f->status.body.company;
  if (out->status) out->status = &f->status.body;
  if (out->code) out->code = f->enroll.code;
}
/* A board draws what the flow handed out and puts it on the glass at once. */
static sg_flow_view view(rig *r) {
  sg_flow_view v;
  sg_flow_view_get(&r->f, &r->t, &v);
  sg_flow_presented(&r->f, r->t.mono_ms);
  return v;
}
/* Steps until the flow asks for `want`, letting time pass; fails after `limit` seconds. */
static int until_job(rig *r, sg_job want, unsigned limit) {
  unsigned i;
  for (i = 0; i < limit; i++) {
    sg_job job = step(r);
    if (job == want) return 1;
    if (job != SG_JOB_NONE) return 0;
    pass(r, 1);
  }
  return 0;
}
/* A paired, confirmed device that has just read `body`. */
static void rig_reading(rig *r, const char *body) {
  rig_init(r, NULL, ID, ID, 1);
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 200, body);
  step(r);
}
/* A paired device whose company is not confirmed yet, with the name on its screen. */
static void rig_asking(rig *r) {
  rig_init(r, NULL, ID, NULL, 1);
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 200, CRIT);
  step(r);
}

/* ---- pairing ---- */

static void test_unpaired_without_network(void) {
  rig r;
  sg_flow_view v;
  rig_init(&r, NULL, NULL, NULL, 1);
  r.t.net_up = 0;
  CHECK_INT(step(&r), SG_JOB_NONE);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_NO_NETWORK);
  CHECK(v.code == NULL);
  CHECK_INT(v.has_primary, 0);
}

static void test_code_is_stored_first(void) {
  rig r;
  sg_flow_view v;
  rig_init(&r, NULL, NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_CODE);
  CHECK_INT((int)strlen(sg_flow_code(&r.f)), SG_CODE_LEN);
  /* Not on the screen, and not sent, before it is stored. */
  v = view(&r);
  CHECK(v.code == NULL || v.code[0] == 0);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  done_ok(&r, SG_JOB_STORE_CODE, 1);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_READY);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_PAIRING);
  CHECK_INT((int)strlen(v.code), SG_CODE_LEN);
  CHECK_STR(v.code, sg_flow_code(&r.f));
}

static void test_code_that_cannot_be_stored_halts(void) {
  rig r;
  sg_flow_view v;
  rig_init(&r, NULL, NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_CODE);
  done_ok(&r, SG_JOB_STORE_CODE, 0);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_HALT);
  CHECK_INT(v.reason, SG_REASON_STORAGE);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_ERROR);
  pass(&r, 400);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_HOLD), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
}

static void test_broken_generator_halts(void) {
  rig r;
  rig_init(&r, NULL, NULL, NULL, 1);
  sg_flow_init(&r.f, NULL, NULL, NULL, broken_random, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(view(&r).reason, SG_REASON_RNG);
}

static void test_pairing_view_counts_down(void) {
  rig r;
  sg_flow_view v;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_PAIRING);
  CHECK_INT(v.reason, SG_REASON_PAIR_WAITING);
  CHECK_INT(v.remaining_s, -1);
  enroll_answer(&r, 202, PENDING_BODY);
  v = view(&r);
  CHECK_INT(v.reason, SG_REASON_NONE);
  CHECK_INT(v.remaining_s, 600);
  pass(&r, 5);
  CHECK_INT(view(&r).remaining_s, 595);
  r.t.clock_known = 0;
  CHECK_INT(view(&r).remaining_s, -1);
  r.t.clock_known = 1;
  pass(&r, 5000);
  CHECK_INT(view(&r).remaining_s, 0);
  CHECK(view(&r).status == NULL);
  CHECK(view(&r).company == NULL);
}

static void test_paired_stores_device_id_then_erases_code(void) {
  rig r;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 200, ENROLLED_BODY);
  /* Not a paired device until the id is stored: no status request, no sound. */
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  /* Whatever confirmation storage still holds goes before the new id is stored. */
  CHECK_INT(step(&r), SG_JOB_ERASE_CONFIRMED);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_DEVICE_ID);
  CHECK_STR(sg_flow_device_id(&r.f), ID);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONNECTING);
  done_ok(&r, SG_JOB_STORE_DEVICE_ID, 1);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_PAIRED);
  CHECK_INT(step(&r), SG_JOB_ERASE_CODE);
  /* A code that could not be erased is spent anyway: the device goes on. */
  done_ok(&r, SG_JOB_ERASE_CODE, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
}

static void test_device_id_that_cannot_be_stored_halts(void) {
  rig r;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 200, ENROLLED_BODY);
  CHECK_INT(step(&r), SG_JOB_ERASE_CONFIRMED);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_DEVICE_ID);
  done_ok(&r, SG_JOB_STORE_DEVICE_ID, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_old_confirmation_that_cannot_be_erased_halts(void) {
  rig r;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 200, ENROLLED_BODY);
  CHECK_INT(step(&r), SG_JOB_ERASE_CONFIRMED);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 0);
  /* The new id is not stored beside a confirmation that may still be there. */
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_one_job_at_a_time(void) {
  rig r;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  pass(&r, 30);
  CHECK_INT(step(&r), SG_JOB_NONE);
  /* An answer for something that was not asked is not this flow's. */
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 1);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_PAIRING);
  CHECK_INT(step(&r), SG_JOB_NONE);
  enroll_answer(&r, 202, PENDING_BODY);
  pass(&r, SG_ENROLL_POLL_S);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  /* A result with nothing in it is a request that did not get through. */
  done_ok(&r, SG_JOB_ENROLL, 0);
  CHECK_INT(view(&r).reason, SG_REASON_UNREACHABLE);
}

static void test_clock_wait_backs_off(void) {
  rig r;
  uint64_t asked;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  r.t.clock_known = 0;
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 0);
  CHECK_INT(view(&r).reason, SG_REASON_NO_CLOCK);
  asked = r.t.now_s;
  CHECK(until_job(&r, SG_JOB_CLOCK, 400));
  CHECK_INT(r.t.now_s - asked, 15);
  done_ok(&r, SG_JOB_CLOCK, 0);
  asked = r.t.now_s;
  CHECK(until_job(&r, SG_JOB_CLOCK, 400));
  CHECK_INT(r.t.now_s - asked, 30);
  {
    int i;
    for (i = 0; i < 8; i++) {
      done_ok(&r, SG_JOB_CLOCK, 0);
      asked = r.t.now_s;
      CHECK(until_job(&r, SG_JOB_CLOCK, 400));
    }
  }
  CHECK_INT(r.t.now_s - asked, 300);
  r.t.clock_known = 1;
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
}

/* ---- status ---- */

static void test_paired_device_has_no_network_screen(void) {
  rig r;
  rig_init(&r, NULL, ID, ID, 1);
  r.t.net_up = 0;
  /* The core keeps what it has for a minute; a dropped network is its to judge. */
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONNECTING);
  status_lost(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK_INT(view(&r).reason, SG_REASON_NO_NETWORK);
  r.t.net_up = 1;
  CHECK_INT(view(&r).reason, SG_REASON_UNREACHABLE);
}

static void test_unconfirmed_shows_only_the_name(void) {
  rig r;
  sg_flow_view v;
  rig_asking(&r);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_CONFIRM);
  CHECK_STR(v.company, "Acme");
  CHECK(v.status == NULL);
  CHECK_INT(v.has_primary, 1);
  CHECK_INT(v.has_secondary, 1);
  CHECK_INT(v.flash_on, 0);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  pass(&r, 30);
  CHECK_INT(press(&r, SG_IN_TAP), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
}

static void test_confirm_is_stored_before_it_counts(void) {
  rig r;
  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  CHECK_STR(sg_flow_device_id(&r.f), ID);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK(view(&r).status == NULL);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 1);
  /* Nothing read before the confirmation is shown: the status is asked for again. */
  CHECK_INT(view(&r).screen, SG_SCREEN_CONNECTING);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK(view(&r).status != NULL);
  CHECK(view(&r).company == NULL);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_CRITICAL);

  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(view(&r).reason, SG_REASON_STORAGE);
}

static void test_confirm_needs_the_name_on_the_screen(void) {
  rig r;
  /* The first view of the name is not a confirmation of it: the press came before the screen. */
  rig_init(&r, NULL, ID, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(press_undrawn(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
}

static void test_confirmation_stored_after_the_name_went(void) {
  rig r;
  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  pass(&r, 90);
  /* The person confirmed the name they saw, and storage now says so: the device is confirmed. */
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 1);
  CHECK(view(&r).company == NULL);
  CHECK(until_job(&r, SG_JOB_STATUS, 400));
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

static void test_confirmation_for_another_device_is_asked_again(void) {
  rig r;
  rig_init(&r, NULL, ID, OTHER_ID, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  rig_init(&r, NULL, ID, "not-an-id", 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
}

static void test_status_goes_stale_while_a_request_is_out(void) {
  rig r;
  rig_reading(&r, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, SG_STATUS_STALE_S - 16);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  pass(&r, 1);
  /* The view does not wait for a step to notice. */
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK(view(&r).status == NULL);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK_INT(view(&r).reason, SG_REASON_UNREACHABLE);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

static void test_nothing_of_the_company_is_kept_once_stale(void) {
  rig r;
  size_t i;
  int clean = 1;
  rig_reading(&r, CRIT);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 60);
  /* The request is still out; the step alone drops what is held. */
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(r.f.status.have, 0);
  for (i = 0; i < sizeof r.f.status.body; i++) if (((const unsigned char *)&r.f.status.body)[i]) clean = 0;
  CHECK(clean);
}

static void test_a_press_before_the_screen_is_not_an_answer(void) {
  rig r;
  /* "Refused" arrives; a press that was meant for the status screen must not ask to pair again. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(press_undrawn(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK_STR(sg_flow_device_id(&r.f), ID);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
}

static void test_stale_confirmation_in_storage_is_not_carried_to_a_new_pairing(void) {
  rig r;
  /* A power cut left a confirmation without a pairing; the hub then hands out the same id. */
  rig_init(&r, "ACDEFGHJ", NULL, ID, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 200, ENROLLED_BODY);
  CHECK_INT(step(&r), SG_JOB_ERASE_CONFIRMED);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_DEVICE_ID);
  done_ok(&r, SG_JOB_STORE_DEVICE_ID, 1);
  CHECK_INT(step(&r), SG_JOB_ERASE_CODE);
  done_ok(&r, SG_JOB_ERASE_CODE, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK(view(&r).status == NULL);
}

static void test_correct_is_about_the_name_that_was_shown(void) {
  rig r;
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, OTHER_CALM);
  /* The name changed under the finger: this press confirms nothing. */
  CHECK_INT(press_undrawn(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_STR(view(&r).company, "Other Ltd");
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
}

static void test_name_goes_stale_too(void) {
  rig r;
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 60);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK(view(&r).company == NULL);
  CHECK_INT(view(&r).has_secondary, 0);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_lost(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
}

static void test_offline_reasons(void) {
  rig r;
  rig_init(&r, NULL, ID, ID, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 404, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK_INT(view(&r).reason, SG_REASON_NOT_OPEN);
  CHECK(until_job(&r, SG_JOB_STATUS, 400));
  status_answer(&r, 503, NULL);
  CHECK_INT(view(&r).reason, SG_REASON_BUSY);
  CHECK(until_job(&r, SG_JOB_STATUS, 400));
  status_answer(&r, 500, NULL);
  CHECK_INT(view(&r).reason, SG_REASON_UNEXPECTED);
  CHECK(until_job(&r, SG_JOB_STATUS, 400));
  {
    sg_flow_result res = {0};
    sg_status_reply reply = {0};
    reply.transport = SG_TRANSPORT_TLS;
    res.ok = 1;
    res.status = &reply;
    sg_flow_done(&r.f, SG_JOB_STATUS, &res, &r.t);
  }
  CHECK_INT(view(&r).reason, SG_REASON_TLS);
  r.t.clock_known = 0;
  step(&r);
  CHECK_INT(view(&r).reason, SG_REASON_NO_CLOCK);
}

static void test_first_401_waits_for_the_clock(void) {
  rig r;
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK(view(&r).status == NULL);
  CHECK_INT(view(&r).has_primary, 1);
  CHECK_INT(view(&r).has_secondary, 0);
}

static void test_update_needed(void) {
  rig r;
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, V2);
  CHECK_INT(view(&r).screen, SG_SCREEN_UPDATE_NEEDED);
  CHECK(view(&r).status == NULL);
  CHECK_INT(view(&r).has_primary, 0);
}

/* ---- inputs ---- */

static void test_not_my_company_asks_before_erasing(void) {
  rig r;
  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK(view(&r).company == NULL);
  CHECK_INT(view(&r).has_primary, 1);
  CHECK_INT(view(&r).has_secondary, 1);
  /* The same button again cancels: two presses in one place erase nothing. */
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_TAP), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  CHECK_INT(view(&r).screen, SG_SCREEN_STARTING);
  pass(&r, 100);
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_cancel_takes_back_an_erase_that_is_still_waiting(void) {
  rig r;
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  press(&r, SG_IN_PRIMARY);
  /* A request is out, so "erase" waits its turn; "cancel" comes before the turn does. */
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  status_answer(&r, 200, CRIT);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
}

static void test_a_waiting_confirmation_is_dropped_when_its_screen_goes(void) {
  rig r;
  /* "Correct", then "not my company" before it was stored. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  status_answer(&r, 200, CRIT);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK_INT(step(&r), SG_JOB_NONE);

  /* "Correct", and the answer that was on its way brings another name. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_answer(&r, 200, OTHER_CALM);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_STR(view(&r).company, "Other Ltd");

  /* "Correct", and the name went stale before it could be stored. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  pass(&r, 60);
  status_lost(&r);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
}

/* Storage as a board keeps it, doing the jobs as the header says. */
typedef struct { char code[SG_CODE_LEN + 1], id[37], confirmed[37]; } disk;
static void do_storage_job(rig *r, disk *d, sg_job job) {
  switch (job) {
    case SG_JOB_STORE_CODE: strcpy(d->code, sg_flow_code(&r->f)); break;
    case SG_JOB_ERASE_CODE: d->code[0] = 0; break;
    case SG_JOB_ERASE_CONFIRMED: d->confirmed[0] = 0; break;
    case SG_JOB_STORE_DEVICE_ID: strcpy(d->id, sg_flow_device_id(&r->f)); break;
    case SG_JOB_STORE_CONFIRMED: strcpy(d->confirmed, sg_flow_device_id(&r->f)); break;
    case SG_JOB_ERASE_PAIRING: d->confirmed[0] = 0; d->id[0] = 0; break;
    default: return;
  }
  done_ok(r, job, 1);
}
static void boot(rig *r, const disk *d) {
  rig_init(r, d->code[0] ? d->code : NULL, d->id[0] ? d->id : NULL, d->confirmed[0] ? d->confirmed : NULL, 1);
}

static void test_a_confirmation_left_in_storage_does_not_survive_a_new_pairing_and_a_restart(void) {
  rig r;
  disk d;
  unsigned i;
  /* A power cut during "pair again" left a confirmation without a pairing; the hub hands out the same id. */
  memset(&d, 0, sizeof d);
  strcpy(d.confirmed, ID);
  boot(&r, &d);
  for (i = 0; i < 40 && !d.id[0]; i++) {
    sg_job job = step(&r);
    if (job == SG_JOB_ENROLL) enroll_answer(&r, 200, ENROLLED_BODY);
    else do_storage_job(&r, &d, job);
  }
  CHECK_STR(d.id, ID);
  CHECK_STR(d.confirmed, "");
  /* The power goes before anyone answered the question. */
  boot(&r, &d);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK(view(&r).status == NULL);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
}

static void test_a_hold_takes_back_what_was_waiting(void) {
  rig r;
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_answer(&r, 200, CRIT);
  /* "Correct" was waiting; the hold opens the reset question in its place. */
  CHECK_INT(press_undrawn(&r, SG_IN_HOLD), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
}

static void test_shown_until_for_a_board_that_waits(void) {
  rig r;
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  step(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 0);
  rig_reading(&r, CALM);
  CHECK_INT(sg_flow_shown_until(&r.f), 1000 + SG_STATUS_STALE_S);
  press(&r, SG_IN_HOLD);
  /* Nothing of the company is on the reset question. */
  CHECK_INT(sg_flow_shown_until(&r.f), 0);
  rig_asking(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 1000 + SG_STATUS_STALE_S);
}

static void test_a_result_without_a_result(void) {
  rig r;
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  sg_flow_done(&r.f, SG_JOB_STATUS, NULL, &r.t);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_items_turn_within_their_count(void) {
  rig r;
  rig_reading(&r, CRIT);
  r.t.mono_ms = 4000u * 7u;
  CHECK_INT(view(&r).item_index, 0); /* one item */
}

static void test_nothing_is_kept_behind_a_stop(void) {
  rig r;
  size_t i;
  int clean = 1;
  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 0);
  for (i = 0; i < sizeof r.f.status; i++) if (((const unsigned char *)&r.f.status)[i]) clean = 0;
  for (i = 0; i < sizeof r.f.shown_company; i++) if (r.f.shown_company[i]) clean = 0;
  CHECK(clean);
}

static void test_a_waiting_correct_never_confirms_another_name(void) {
  rig r;
  /* The board draws the new name before it steps again: the press was still about the old one. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_answer(&r, 200, OTHER_CALM);
  CHECK_STR(view(&r).company, "Other Ltd");
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  /* The same name coming back is the name that was confirmed. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_answer(&r, 200, CALM);
  CHECK_STR(view(&r).company, "Acme");
  CHECK_INT(step(&r), SG_JOB_STORE_CONFIRMED);
}

static void test_a_correct_whose_screen_went_and_came_back_is_not_done(void) {
  rig r;
  /* A board that cannot step while a request is out: "correct" is pressed, the name goes stale and is taken off
   * the glass, and the answer that was on its way brings the same name back. The press was for a screen that is
   * gone. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  r.t.input = SG_IN_SECONDARY;
  CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
  r.t.input = SG_IN_NONE;
  pass(&r, 60);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  status_answer(&r, 200, CRIT);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
}

static void test_no_name_is_left_behind_a_finished_flow(void) {
  rig r;
  size_t i;
  int hit = 0;
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  press(&r, SG_IN_HOLD);
  /* "Erase" waits behind the request; the request comes back, the erase goes out. */
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  status_answer(&r, 200, CRIT);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  /* While it is out: cancel, and "correct" on the name. */
  press(&r, SG_IN_PRIMARY);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  press(&r, SG_IN_SECONDARY);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  for (i = 0; i + 4 <= sizeof r.f; i++) if (memcmp((const char *)&r.f + i, "Acme", 4) == 0) hit = 1;
  CHECK(!hit);
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_shown_until_is_about_what_was_drawn(void) {
  rig r;
  rig_asking(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 1);
  /* Not drawn again yet: the name is still on the glass, and still has its deadline. */
  CHECK_INT(sg_flow_shown_until(&r.f), 1000 + SG_STATUS_STALE_S);
  view(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 0);
}

static void test_wipe_that_failed_halts(void) {
  rig r;
  rig_asking(&r);
  press(&r, SG_IN_PRIMARY);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(view(&r).reason, SG_REASON_STORAGE);
}

static void test_hold_opens_reset_only_when_the_board_says_so(void) {
  rig r;
  rig_reading(&r, CALM);
  CHECK_INT(press(&r, SG_IN_HOLD), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK(view(&r).status == NULL);
  /* A second hold is not "erase". */
  CHECK_INT(press(&r, SG_IN_HOLD), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);

  rig_init(&r, NULL, NULL, NULL, 1);
  r.t.net_up = 0;
  press(&r, SG_IN_HOLD);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);

  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  press(&r, SG_IN_HOLD);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

static void test_a_board_with_its_own_menu_asks_for_the_reset_question(void) {
  rig r;
  /* The hold is the board's; the question, and its answer, are still here. */
  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  press(&r, SG_IN_HOLD);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  sg_flow_ask_reset(&r.f);
  view(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  /* Asking is not answering: with the question asked and not yet drawn, a press erases nothing. */
  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  step(&r);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(press_undrawn(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  /* Nothing on a device that has stopped. */
  rig_init(&r, NULL, NULL, NULL, 0);
  CHECK_INT(step(&r), SG_JOB_STORE_CODE);
  done_ok(&r, SG_JOB_STORE_CODE, 0);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
}

/* A board's setup network took the screen while the reset question stood: leaving setup goes back to the device's own
 * screen, not to "erase", and an erase that was chosen and waits behind a request is not done. */
static void test_setup_drops_the_reset_question(void) {
  rig r;
  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  step(&r);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  sg_flow_drop_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* "Erase" pressed while a status read is out: it waits. The setup network comes, and it is not done after. */
  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  step(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  sg_flow_drop_reset(&r.f);
  status_answer(&r, 200, CALM);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* A board's own screen or menu in front of it (sg_flow_cover) ends it the same way, a waiting erase included. */
  rig_init(&r, NULL, ID, ID, 0);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  step(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  sg_flow_cover(&r.f, 1);
  status_answer(&r, 200, CALM);
  CHECK_INT(step(&r), SG_JOB_NONE);
  sg_flow_cover(&r.f, 0);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* Asked again by the person, it is the question again, with its answer. */
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
}

/* A critical alert closes the reset question on a confirmed device (spec/device.md 8.2), when it is beyond what the
 * status screen showed as the question opened; an "erase" waiting behind the read goes with it. */
static void reset_open_with_erase_waiting(rig *r, const char *first) {
  rig_reading(r, first);
  pass(r, 15);
  CHECK_INT(step(r), SG_JOB_STATUS);
  sg_flow_ask_reset(&r->f);
  CHECK_INT(view(r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(r, SG_IN_SECONDARY), SG_JOB_NONE); /* "erase", waiting behind the read */
}
static void test_a_critical_alert_closes_the_reset_question(void) {
  rig r;
  /* Calm when it opened, critical now: closed, the waiting erase dropped, the alert on the screen. */
  reset_open_with_erase_waiting(&r, CALM);
  status_answer(&r, 200, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_CRITICAL);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK(view(&r).status && view(&r).status->level == SG_LEVEL_CRITICAL);
  CHECK(!r.f.want_wipe);
  /* Critical when it opened, more of it now: closed too. */
  reset_open_with_erase_waiting(&r, CRIT);
  status_answer(&r, 200, CRIT_THREE);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* Critical when it opened, the same count now: the alert was already on the screen, the question stays and the
   * erase still waits for its turn. */
  reset_open_with_erase_waiting(&r, CRIT);
  status_answer(&r, 200, CRIT_TWO);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  /* Fewer is not more either. */
  reset_open_with_erase_waiting(&r, CRIT_THREE);
  status_answer(&r, 200, CRIT);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  /* Before the company is confirmed no level is shown: nothing closes the question. */
  rig_asking(&r); /* the name of a critical company is on the screen */
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE); /* "not my company?" */
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_THREE);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
}

/* A press with its own beginning, on the screen drawn last: `down_after` ms after that screen was new, and the step a
 * little later (a tap is lifted after it came down). */
static sg_job press_begun(rig *r, sg_input input, uint64_t down_after) {
  sg_job job;
  r->t.input_down_ms = r->f.shown_at_ms + down_after;
  r->t.mono_ms = r->t.input_down_ms + 120u;
  r->t.input = input;
  job = sg_flow_step(&r->f, &r->t);
  r->t.input = SG_IN_NONE;
  r->t.input_down_ms = 0;
  view(r);
  return job;
}

/* The question opened from a board's own screen (a menu, setup): what the status screen showed is what stood before
 * the cover, not a read the person never saw behind it. And a finger that went down on the question and lifts after a
 * critical alert closed it answers nothing, not even as a tap that silences reminders. */
static void test_a_critical_alert_behind_a_cover_still_closes_the_reset_question(void) {
  rig r;
  uint64_t down;
  rig_reading(&r, CALM);
  sg_flow_cover(&r.f, 1);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  step(&r);
  sg_flow_ask_reset(&r.f);
  sg_flow_cover(&r.f, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO); /* the same count as the read behind the menu */
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* Seen before the cover, the same count does not close it. */
  rig_reading(&r, CRIT);
  sg_flow_cover(&r.f, 1);
  step(&r);
  sg_flow_ask_reset(&r.f);
  sg_flow_cover(&r.f, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  /* A finger down on the question; the alert closes it; the finger lifts on the status screen. */
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  /* Down a second before the read is due: a tap, not a hold, when it lifts. */
  pass(&r, 14);
  look(&r);
  down = r.t.mono_ms;
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  look(&r);
  r.t.input_down_ms = down;
  r.t.input = SG_IN_TAP;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK(!r.f.status.muted);
  /* A tap that began on the status screen silences them, as ever. */
  CHECK_INT(press_begun(&r, SG_IN_TAP, 50), SG_JOB_NONE);
  CHECK(r.f.status.muted);
}

/* Only a body read just now closes the reset question: a failed read keeps the last body, which said nothing new.
 * Here the critical read came behind a cover, so the question opened over the calm screen the person saw. */
static void reset_over_a_critical_read_behind_a_cover(rig *r) {
  rig_reading(r, CALM);
  sg_flow_cover(&r->f, 1);
  pass(r, 15);
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 200, CRIT);
  step(r);
  sg_flow_ask_reset(&r->f);
  sg_flow_cover(&r->f, 0);
  CHECK_INT(view(r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(r, 15);
  CHECK_INT(step(r), SG_JOB_STATUS);
  CHECK_INT(press(r, SG_IN_SECONDARY), SG_JOB_NONE); /* "erase", waiting behind the read */
}
static void test_a_failed_read_does_not_close_the_reset_question(void) {
  rig r;
  /* The hub answers 503: the critical body read before stays on hand, the question stands, the erase goes. */
  reset_over_a_critical_read_behind_a_cover(&r);
  status_answer(&r, 503, NULL);
  CHECK(r.f.status.have && r.f.status.body.level == SG_LEVEL_CRITICAL);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  /* The network fails: the same. */
  reset_over_a_critical_read_behind_a_cover(&r);
  status_lost(&r);
  CHECK(r.f.status.have && r.f.status.body.level == SG_LEVEL_CRITICAL);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  /* A body read again, the same alert: it closes. */
  reset_over_a_critical_read_behind_a_cover(&r);
  status_answer(&r, 200, CRIT_TWO);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

/* A screen drawn but not on the glass yet takes no input: a tap that lands between the draw and the frame being
 * presented does not silence an alert the person has not seen (spec/device.md 8.1). */
static void test_a_tap_before_the_screen_is_presented_answers_nothing(void) {
  rig r;
  sg_flow_view v;
  rig_reading(&r, CRIT);
  sg_flow_cover(&r.f, 1);
  step(&r);
  sg_flow_cover(&r.f, 0);
  r.t.input = SG_IN_NONE;
  sg_flow_step(&r.f, &r.t);
  sg_flow_view_get(&r.f, &r.t, &v); /* drawn; the board has not presented it */
  CHECK_INT(v.screen, SG_SCREEN_STATUS);
  CHECK(r.f.presenting);
  look(&r);
  r.t.input_down_ms = r.t.mono_ms - 100u; /* after the draw */
  CHECK(r.t.input_down_ms > r.f.shown_at_ms);
  CHECK(!sg_flow_input_began_on_shown(&r.f, r.t.input_down_ms));
  r.t.input = SG_IN_TAP;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK(!r.f.status.muted);
  /* On the glass now: a tap begun after that silences them. */
  sg_flow_presented(&r.f, r.t.mono_ms);
  CHECK_INT(press_begun(&r, SG_IN_TAP, 50), SG_JOB_NONE);
  CHECK(r.f.status.muted);
}

/* A hold that began on the reset question does not open it again once a critical alert closed it, and a board that
 * routes the hold past the flow is told so (sg_flow_input_began_on_shown). One begun on the status screen does. */
static void test_a_hold_begun_on_a_closed_reset_question_answers_nothing(void) {
  rig r;
  uint64_t down;
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 14);
  look(&r);
  down = r.t.mono_ms;
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  pass(&r, 4); /* five seconds on the glass */
  CHECK(!sg_flow_input_began_on_shown(&r.f, down));
  r.t.input_down_ms = down;
  r.t.input = SG_IN_HOLD;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* Begun on the status screen. */
  look(&r);
  down = r.t.mono_ms;
  CHECK(sg_flow_input_began_on_shown(&r.f, down));
  pass(&r, 5);
  r.t.input_down_ms = down;
  r.t.input = SG_IN_HOLD;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
}

/* A hold that ends in the very turn a critical read closed the reset question, before anything new was drawn, answers
 * nothing: the status screen is new to the person (spec/device.md 8.1, 8.2). */
static void test_a_hold_in_the_turn_the_alert_closes_the_question_answers_nothing(void) {
  rig r;
  uint64_t down;
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  look(&r);
  down = r.t.mono_ms;
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT); /* closes the question; nothing drawn since */
  CHECK(!r.f.asking_reset);
  CHECK(!sg_flow_input_began_on_shown(&r.f, down));
  r.t.input_down_ms = down;
  r.t.input = SG_IN_HOLD;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

/* What the reset question remembers of the status screen is what reached the glass: a critical frame handed out but
 * not presented yet is not something the person saw (spec/device.md 8.2). */
static void test_the_reset_question_remembers_what_was_on_the_glass(void) {
  rig r;
  sg_flow_view v;
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  sg_flow_view_get(&r.f, &r.t, &v); /* the critical frame, drawn, not on the glass */
  CHECK_INT(v.screen, SG_SCREEN_STATUS);
  CHECK(r.f.presenting);            /* a critical alert on the status screen is a new screen */
  CHECK(!r.f.shown_critical);
  sg_flow_ask_reset(&r.f);          /* the board's menu, opened before the frame reached the glass */
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO); /* the same count: the person has not seen it yet, so it closes the question */
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* Presented, the critical frame is what the person saw: the same count no longer closes it. */
  CHECK(r.f.shown_critical);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
}

/* A frame that never reached the glass and was replaced by a cover or the reset question is not what the person saw;
 * drawing the same frame again while it waits is not new again; and a tap or hold ending in the turn a new critical
 * alert is read, before it is drawn, answers nothing (spec/device.md 8.1, 8.2). */
static void test_only_what_reached_the_glass_counts(void) {
  rig r;
  sg_flow_view v;
  uint64_t first;
  /* Replaced by a cover before it was presented: presenting the cover keeps the calm the person saw. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  sg_flow_view_get(&r.f, &r.t, &v);
  sg_flow_cover(&r.f, 1);
  CHECK(!r.f.shown_critical);
  view(&r);
  CHECK(!r.f.shown_critical);
  /* Replaced by the reset question: the same. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  sg_flow_view_get(&r.f, &r.t, &v);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK(!r.f.shown_critical);
  /* The same critical frame drawn twice before it is presented: its guard counts from the first draw. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  sg_flow_view_get(&r.f, &r.t, &v);
  first = r.f.shown_at_ms;
  r.t.mono_ms += 200u;
  sg_flow_view_get(&r.f, &r.t, &v);
  CHECK(r.f.shown_at_ms == first);
  CHECK(r.f.presenting);
  /* A tap begun on calm, ending in the turn the critical read came, before it was drawn: nothing is silenced. */
  rig_reading(&r, CALM);
  pass(&r, 14);
  look(&r);
  r.t.input_down_ms = r.t.mono_ms;
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK(!sg_flow_input_began_on_shown(&r.f, r.t.input_down_ms));
  r.t.input = SG_IN_TAP;
  sg_flow_step(&r.f, &r.t);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK(!r.f.status.muted);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(press_begun(&r, SG_IN_TAP, 50), SG_JOB_NONE);
  CHECK(r.f.status.muted);
}

/* "Cancel" on a reset question that stays is taken in the very turn a critical alert that grew is read: the question on
 * the glass is the same one, and the "erase" chosen on it before must not go through instead (spec/device.md 8.2). */
static void test_cancel_is_taken_in_the_turn_an_alert_grows_behind_the_question(void) {
  rig r;
  uint64_t down;
  rig_reading(&r, CRIT_THREE);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO); /* fewer: the question stays */
  CHECK_INT(step(&r), SG_JOB_NONE);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE); /* "erase", waiting behind the read */
  CHECK(r.f.want_wipe);
  look(&r);
  down = r.t.mono_ms;
  r.t.mono_ms += 120u;
  status_answer(&r, 200, CRIT_THREE); /* more than the last read, no more than the person saw: it stays */
  CHECK(r.f.asking_reset);
  r.t.input_down_ms = down;
  r.t.input = SG_IN_PRIMARY; /* "cancel", before anything is drawn again */
  CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK(!r.f.want_wipe);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

/* An "erase" waiting behind a job is always taken back by "cancel", even when the board has just said that the frame on
 * the glass is new again (a late page flip on Linux): refusing it would let the erase through. */
static void test_cancel_always_takes_a_waiting_erase_back(void) {
  rig r;
  reset_open_with_erase_waiting(&r, CALM);
  CHECK(r.f.want_wipe);
  look(&r);
  r.t.input_down_ms = r.t.mono_ms - 100u;
  r.f.anew = 1; /* as set by the flow itself; sg_flow_shown_anew drops the "erase" on its own (the next test) */
  status_answer(&r, 200, CALM);
  r.t.input = SG_IN_PRIMARY;
  CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
  r.t.input = SG_IN_NONE;
  r.t.input_down_ms = 0;
  CHECK(!r.f.want_wipe);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

/* What waits behind a job is dropped when the board says the screen is new again: the input that would have taken it
 * back is held back by that same new screen, so it must not be done without a fresh choice. */
static void test_a_screen_new_again_drops_what_was_waiting(void) {
  rig r;
  /* An "erase", and no input at all afterwards. */
  reset_open_with_erase_waiting(&r, CALM);
  CHECK(r.f.want_wipe);
  sg_flow_shown_anew(&r.f);
  CHECK(!r.f.want_wipe);
  status_answer(&r, 200, CALM);
  CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  /* A "correct" and a "pair again" as well, with the name that was pressed on. */
  r.f.want_store_confirmed = r.f.want_erase_pairing = 1;
  r.f.pressed_company[0] = 'x';
  sg_flow_shown_anew(&r.f);
  CHECK(!r.f.want_store_confirmed && !r.f.want_erase_pairing && !r.f.pressed_company[0]);
}

/* Fewer critical items are not a new screen: a hold that began before them is taken, and what the reset question
 * compares with goes down with them at once, though the board is asked to present nothing. */
static void test_a_smaller_alert_does_not_take_a_hold_away(void) {
  rig r;
  sg_flow_view v;
  uint64_t down;
  rig_reading(&r, CRIT_THREE);
  pass(&r, 14);
  look(&r);
  down = r.t.mono_ms;
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_TWO);
  sg_flow_view_get(&r.f, &r.t, &v);
  CHECK(!r.f.presenting);
  CHECK(sg_flow_input_began_on_shown(&r.f, down));
  CHECK_INT(r.f.shown_count, 2);
  /* Three again behind the question: more than the person last saw, so it closes. */
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_THREE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

/* spec/device.md 8.1: a committing button takes no press that began within SG_FLOW_COMMIT_GUARD_MS of its question
 * being new on the glass; a button that commits nothing is not held back. */
static void test_committing_buttons_wait_for_a_look(void) {
  rig r;
  const uint64_t soon = SG_FLOW_COMMIT_GUARD_MS - 1u, late = SG_FLOW_COMMIT_GUARD_MS;
  /* Erase. */
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press_begun(&r, SG_IN_SECONDARY, soon), SG_JOB_NONE);
  CHECK_INT(r.f.want_wipe, 0);
  CHECK_INT(press_begun(&r, SG_IN_SECONDARY, late), SG_JOB_WIPE_ALL);
  /* Cancel is at once. */
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  view(&r);
  CHECK_INT(press_begun(&r, SG_IN_PRIMARY, 0), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  /* A press that began in the guard and was lifted long after it is still too soon: the beginning counts. */
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  view(&r);
  r.t.input_down_ms = r.f.shown_at_ms + soon;
  r.t.mono_ms = r.f.shown_at_ms + 4000u;
  CHECK_INT(press_undrawn(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  r.t.input_down_ms = 0;
  CHECK_INT(r.f.want_wipe, 0);
  /* Not known when it began: the step's own time, which is never earlier. */
  rig_reading(&r, CALM);
  sg_flow_ask_reset(&r.f);
  view(&r);
  r.t.input = SG_IN_SECONDARY;
  CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
  r.t.input = SG_IN_NONE;
  CHECK_INT(r.f.want_wipe, 0);
  /* Correct, and "not my company" at once. */
  rig_asking(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK_INT(press_begun(&r, SG_IN_SECONDARY, soon), SG_JOB_NONE);
  CHECK_INT(r.f.want_store_confirmed, 0);
  CHECK_INT(press_begun(&r, SG_IN_SECONDARY, late), SG_JOB_STORE_CONFIRMED);
  rig_asking(&r);
  view(&r);
  CHECK_INT(press_begun(&r, SG_IN_PRIMARY, 0), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  /* Pair again. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK_INT(press_begun(&r, SG_IN_PRIMARY, soon), SG_JOB_NONE);
  CHECK_INT(press_begun(&r, SG_IN_PRIMARY, late), SG_JOB_ERASE_PAIRING);
  /* The question back on the glass after the board's own screen stood in front of it is new again: by the cover, and
   * by sg_flow_shown_anew. */
  {
    int how;
    for (how = 0; how < 2; how++) {
      uint64_t first;
      rig_reading(&r, CALM);
      sg_flow_ask_reset(&r.f);
      view(&r);
      first = r.f.shown_at_ms;
      r.t.mono_ms += 5000u;
      if (how) {
        sg_flow_shown_anew(&r.f);
      } else {
        sg_flow_cover(&r.f, 1);
        view(&r);
        sg_flow_cover(&r.f, 0);
      }
      view(&r);
      CHECK(r.f.shown_at_ms > first);
      CHECK_INT(press_begun(&r, SG_IN_SECONDARY, soon), SG_JOB_NONE);
      CHECK_INT(r.f.want_wipe, 0);
    }
  }
  CHECK(sg_commit_too_soon(1000, 1699));
  CHECK(!sg_commit_too_soon(1000, 1700));
  CHECK(sg_commit_too_soon(1000, 999));
}

static void test_status_keeps_being_read_behind_the_reset_question(void) {
  rig r;
  rig_reading(&r, CALM);
  press(&r, SG_IN_HOLD);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  /* A read that is not a critical alert leaves the question standing (one that is closes it: the test after). */
  status_answer(&r, 200, PENDING);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  press(&r, SG_IN_PRIMARY);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK(view(&r).status && view(&r).status->level == SG_LEVEL_DECISION_PENDING);
}

static void test_cancel_after_refusal_shows_refused(void) {
  rig r;
  rig_asking(&r);
  press(&r, SG_IN_PRIMARY);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK(view(&r).company == NULL);
  /* That press cancelled; it did not also ask to pair again. */
  CHECK_INT(step(&r), SG_JOB_NONE);
}

static void test_refused_pairs_again_by_hand(void) {
  rig r;
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  step(&r);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_TAP), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  done_ok(&r, SG_JOB_ERASE_PAIRING, 1);
  CHECK_STR(sg_flow_device_id(&r.f), "");
  CHECK_INT(step(&r), SG_JOB_STORE_CODE);
  done_ok(&r, SG_JOB_STORE_CODE, 1);
  CHECK_INT(view(&r).screen, SG_SCREEN_PAIRING);
  /* The old confirmation does not carry over to the same id, should the hub hand it out again. */
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 200, ENROLLED_BODY);
  CHECK_INT(step(&r), SG_JOB_ERASE_CONFIRMED);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_DEVICE_ID);
  done_ok(&r, SG_JOB_STORE_DEVICE_ID, 1);
  CHECK_INT(step(&r), SG_JOB_ERASE_CODE);
  done_ok(&r, SG_JOB_ERASE_CODE, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
}

static void test_cover_drops_a_waiting_pair_again_and_correct(void) {
  rig r;
  /* "Pair again" pressed on Refused while a status read is out: it waits for the read. Setup comes in front of the
   * screen, the read fails (Refused stays underneath), setup goes: the press was for a screen that was covered, and
   * nothing is erased without a new press. */
  rig_reading(&r, CALM);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 401, NULL);
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK_INT(until_job(&r, SG_JOB_STATUS, 4000), 1);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK(r.f.want_erase_pairing);
  sg_flow_cover(&r.f, 1);
  status_lost(&r);
  sg_flow_cover(&r.f, 0);
  {
    int i, erased = 0;
    for (i = 0; i < 20; i++) {
      if (step(&r) == SG_JOB_ERASE_PAIRING) erased = 1;
      pass(&r, 1);
    }
    CHECK(!erased);
  }
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  /* Pressed again on the screen back on the glass, it is done. */
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);

  /* "Correct" the same way: pressed while a read is out, covered, the read fails, uncovered: not stored. */
  rig_asking(&r);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK(r.f.want_store_confirmed);
  sg_flow_cover(&r.f, 1);
  status_lost(&r);
  sg_flow_cover(&r.f, 0);
  CHECK(!r.f.want_store_confirmed);
  CHECK(step(&r) != SG_JOB_STORE_CONFIRMED);
}

static void test_erase_pairing_that_failed_halts(void) {
  rig r;
  rig_reading(&r, CALM);
  pass(&r, 15);
  step(&r);
  status_answer(&r, 401, NULL);
  step(&r);
  done_ok(&r, SG_JOB_CLOCK, 1);
  step(&r);
  status_answer(&r, 401, NULL);
  step(&r);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
  done_ok(&r, SG_JOB_ERASE_PAIRING, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
}

static void test_tones_flash_and_turns(void) {
  rig r;
  rig_reading(&r, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_CRITICAL);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  /* Counted for the rotation: one with a new alert and one as it grows, none for the same or fewer. */
  CHECK_INT(view(&r).alerts, 1);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT_THREE);
  CHECK_INT(view(&r).alerts, 2);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK_INT(view(&r).alerts, 2);

  rig_reading(&r, CRIT);
  /* The frame of a fresh alert: on and off every 400 ms, for 10 seconds. */
  r.t.mono_ms = 0;
  CHECK_INT(view(&r).flash_on, 1);
  r.t.mono_ms = 400;
  CHECK_INT(view(&r).flash_on, 0);
  r.t.mono_ms = 800;
  CHECK_INT(view(&r).flash_on, 1);
  CHECK_INT(view(&r).item_index, 0);
  r.t.mono_ms = 8000;
  r.t.now_s += 9;
  CHECK_INT(view(&r).flash_on, 1);
  r.t.now_s += 1;
  CHECK_INT(view(&r).flash_on, 0);

  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, PENDING);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_RECOVERED);
  CHECK_INT(view(&r).flash_on, 0);

  /* The frame goes with the alert, not only with its 10 seconds. */
  rig_reading(&r, CRIT);
  r.t.mono_ms = 0;
  CHECK_INT(view(&r).flash_on, 1);
  pass(&r, 5);
  r.t.mono_ms = 0;
  CHECK_INT(view(&r).flash_on, 1);
  /* An answer due at 15 s is not due yet; a 429 earlier in the walk is not needed: ask by hand. */
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(view(&r).flash_on, 0);

  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, STALE);
  /* Unknown is not good news. */
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
}

/* Keeps a critical headline fresh for `seconds`; returns the tones heard. */
static unsigned critical_for(rig *r, unsigned seconds) {
  unsigned heard = 0, i;
  for (i = 0; i < seconds; i++) {
    sg_job job = step(r);
    if (job == SG_JOB_STATUS) status_answer(r, 200, CRIT);
    heard |= sg_flow_take_tones(&r->f);
    pass(r, 1);
  }
  return heard;
}

static void test_reminder_and_mute(void) {
  rig r;
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  CHECK_INT(critical_for(&r, SG_STATUS_REMINDER_S - 5), 0);
  CHECK_INT(critical_for(&r, 10), SG_FLOW_TONE_REMINDER);
  CHECK_INT(press(&r, SG_IN_TAP), SG_JOB_NONE);
  CHECK_INT(critical_for(&r, SG_STATUS_REMINDER_S * 2), 0);

  /* A tap silences only what is on the screen: not from behind the reset question. */
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  press(&r, SG_IN_HOLD);
  press(&r, SG_IN_TAP);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  press(&r, SG_IN_PRIMARY);
  CHECK_INT(critical_for(&r, SG_STATUS_REMINDER_S + 5), SG_FLOW_TONE_REMINDER);
}

static void refuse(rig *r) {
  pass(r, 15);
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 401, NULL);
  CHECK_INT(step(r), SG_JOB_CLOCK);
  done_ok(r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 401, NULL);
  step(r);
}

static void test_erased_means_nothing_is_left(void) {
  rig r;
  size_t i;
  int hit = 0;
  rig_reading(&r, CALM);
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  CHECK_STR(sg_flow_device_id(&r.f), "");
  for (i = 0; i + 4 <= sizeof r.f; i++) if (memcmp((const char *)&r.f + i, "Acme", 4) == 0 || memcmp((const char *)&r.f + i, "0f1e", 4) == 0) hit = 1;
  CHECK(!hit);
  r.t.net_up = 0;
  CHECK_INT(view(&r).screen, SG_SCREEN_STARTING);

  /* Erased while a pairing code is held: the code goes too. */
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  r.t.net_up = 0;
  step(&r);
  CHECK_STR(sg_flow_code(&r.f), "ACDEFGHJ");
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  CHECK_STR(sg_flow_code(&r.f), "");
  hit = 0;
  for (i = 0; i + 4 <= sizeof r.f; i++) if (memcmp((const char *)&r.f + i, "ACDE", 4) == 0) hit = 1;
  CHECK(!hit);

  /* "Pair again" keeps nothing of the old company either. */
  rig_reading(&r, CALM);
  refuse(&r);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
  done_ok(&r, SG_JOB_ERASE_PAIRING, 1);
  hit = 0;
  for (i = 0; i + 4 <= sizeof r.f; i++) if (memcmp((const char *)&r.f + i, "Acme", 4) == 0 || memcmp((const char *)&r.f + i, "0f1e", 4) == 0) hit = 1;
  CHECK(!hit);
}

static void test_only_a_tap_silences(void) {
  rig r;
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  press(&r, SG_IN_PRIMARY);
  press(&r, SG_IN_SECONDARY);
  CHECK_INT(critical_for(&r, SG_STATUS_REMINDER_S + 5), SG_FLOW_TONE_REMINDER);
}

static void test_clock_wait_on_a_paired_device(void) {
  rig r;
  uint64_t asked;
  rig_init(&r, NULL, ID, ID, 1);
  r.t.clock_known = 0;
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 0);
  asked = r.t.now_s;
  CHECK(until_job(&r, SG_JOB_CLOCK, 400));
  CHECK_INT(r.t.now_s - asked, 15);
  done_ok(&r, SG_JOB_CLOCK, 0);
  asked = r.t.now_s;
  CHECK(until_job(&r, SG_JOB_CLOCK, 400));
  CHECK_INT(r.t.now_s - asked, 30);
  r.t.clock_known = 1;
  done_ok(&r, SG_JOB_CLOCK, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  /* After a success the waits start over: the next failure waits 15 seconds, not 60. */
  r.t.clock_known = 0;
  CHECK_INT(step(&r), SG_JOB_CLOCK);
  done_ok(&r, SG_JOB_CLOCK, 0);
  asked = r.t.now_s;
  CHECK(until_job(&r, SG_JOB_CLOCK, 400));
  CHECK_INT(r.t.now_s - asked, 15);
}

static void test_a_failed_job_is_not_read(void) {
  rig r;
  sg_flow_result res = {0};
  sg_status_reply reply = {0};
  rig_init(&r, NULL, ID, ID, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  reply.http_status = 200;
  reply.body = CALM;
  reply.body_len = strlen(CALM);
  res.ok = 0;
  res.status = &reply;
  sg_flow_done(&r.f, SG_JOB_STATUS, &res, &r.t);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
}

static void test_item_turns(void) {
  rig r;
  rig_reading(&r, CRIT_NONE);
  r.t.mono_ms = 4000;
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(view(&r).item_index, 0);
  rig_reading(&r, CRIT_TWO);
  r.t.mono_ms = 0;
  CHECK_INT(view(&r).item_index, 0);
  r.t.mono_ms = 4000;
  r.t.now_s += 4;
  CHECK_INT(view(&r).item_index, 1);
  r.t.mono_ms = 8000;
  CHECK_INT(view(&r).item_index, 0);
}

static void test_pair_again_waiting_is_dropped_when_the_hub_answers(void) {
  rig r;
  rig_reading(&r, CALM);
  refuse(&r);
  pass(&r, 400);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  status_answer(&r, 200, CALM);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_STR(sg_flow_device_id(&r.f), ID);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
}

static void test_screens_between_the_steps(void) {
  rig r;
  /* No code yet: nothing to show but "starting". */
  rig_init(&r, NULL, NULL, NULL, 1);
  CHECK_INT(view(&r).screen, SG_SCREEN_STARTING);
  /* A new code after the hub refused the old one. */
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_ENROLL);
  enroll_answer(&r, 409, "{\"error\":\"new_code_required\"}");
  CHECK_INT(step(&r), SG_JOB_ERASE_CODE);
  done_ok(&r, SG_JOB_ERASE_CODE, 1);
  CHECK_INT(step(&r), SG_JOB_STORE_CODE);
  /* Just paired: "reading", not "cannot be read". */
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  step(&r);
  enroll_answer(&r, 200, ENROLLED_BODY);
  step(&r);
  done_ok(&r, SG_JOB_ERASE_CONFIRMED, 1);
  step(&r);
  done_ok(&r, SG_JOB_STORE_DEVICE_ID, 1);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONNECTING);
  /* No generator at all is a broken generator. */
  sg_flow_init(&r.f, NULL, NULL, NULL, NULL, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(view(&r).reason, SG_REASON_RNG);
  /* A far-away expiry does not wrap. */
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  step(&r);
  enroll_answer(&r, 202, PENDING_BODY);
  r.t.wall_unix = 0;
  CHECK_INT(view(&r).remaining_s, EXPIRES);
  r.f.enroll.expires_unix = 0xffffffffffull;
  CHECK_INT(view(&r).remaining_s, 0x7fffffff);
}

static void test_buttons_per_screen(void) {
  rig r;
  rig_reading(&r, CALM);
  CHECK_INT(view(&r).has_primary, 0);
  CHECK_INT(view(&r).has_secondary, 0);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  rig_init(&r, "ACDEFGHJ", NULL, NULL, 1);
  step(&r);
  CHECK_INT(view(&r).has_primary, 0);
  CHECK_INT(view(&r).has_secondary, 0);
}

/*
 * A long random walk: random inputs, answers, storage results and jumps in time. After every call the rules that
 * must hold for any board are checked on what a board would draw and do.
 */
/* A rig on the reset question, the company question or "refused", standing for long; and the press that commits on it. */
static sg_input rig_on_question(rig *r, int which) {
  if (which == 0) {
    rig_reading(r, CALM);
    sg_flow_ask_reset(&r->f);
  } else if (which == 1) {
    rig_asking(r);
  } else {
    rig_reading(r, CALM);
    pass(r, 15);
    CHECK_INT(step(r), SG_JOB_STATUS);
    status_answer(r, 401, NULL);
    CHECK_INT(step(r), SG_JOB_CLOCK);
    done_ok(r, SG_JOB_CLOCK, 1);
    CHECK_INT(step(r), SG_JOB_STATUS);
    status_answer(r, 401, NULL);
  }
  CHECK_INT(view(r).screen, which == 0 ? SG_SCREEN_RESET_CONFIRM : which == 1 ? SG_SCREEN_CONFIRM : SG_SCREEN_REFUSED);
  pass(r, 10);
  view(r);
  return which == 2 ? SG_IN_PRIMARY : SG_IN_SECONDARY;
}
static sg_job job_of(int which) { return which == 0 ? SG_JOB_WIPE_ALL : which == 1 ? SG_JOB_STORE_CONFIRMED : SG_JOB_ERASE_PAIRING; }
/* A committing press taken in a step, a well-looked one (begun long after everything): 1 when it asked for its job,
 * now or for later (a request that is out keeps it waiting). */
static int commits_now(rig *r, sg_input input, sg_job commit_job) {
  sg_job job;
  r->t.mono_ms += 5000u;
  r->t.input_down_ms = r->t.mono_ms - 100u;
  r->t.input = input;
  job = sg_flow_step(&r->f, &r->t);
  r->t.input = SG_IN_NONE;
  r->t.input_down_ms = 0;
  return job == commit_job || r->f.want_wipe || r->f.want_store_confirmed || r->f.want_erase_pairing;
}

/* The status stands again in place of a view: new, and presented with the very frame that shows it. */
static void test_status_returned_is_presented_with_its_frame(void) {
  rig r;
  sg_flow_view v;
  uint64_t back, glass;
  rig_on_question(&r, 2); /* any screen will do: what is new is the glass, not the flow's screen */
  r.t.mono_ms += 5000u;
  back = r.t.mono_ms;
  sg_flow_view_get(&r.f, &r.t, &v);
  CHECK(!r.f.presenting);
  sg_flow_status_returned(&r.f, back);
  CHECK(!sg_flow_input_began_on_shown(&r.f, back + 1u)); /* not on the glass yet */
  glass = back + 40u;
  sg_flow_presented(&r.f, glass);
  CHECK(!sg_flow_input_began_on_shown(&r.f, back - 1u)); /* it began on the view */
  CHECK(!sg_flow_input_began_on_shown(&r.f, glass - 1u));
  CHECK(sg_flow_input_began_on_shown(&r.f, glass));
  /* The next frame of the same screen is not new again: a swipe begun at once is taken. */
  r.t.mono_ms = glass + 20u;
  sg_flow_view_get(&r.f, &r.t, &v);
  CHECK(!r.f.presenting);
  CHECK_INT(r.f.shown_at_ms, glass);
  CHECK(sg_flow_input_began_on_shown(&r.f, glass + 1u));
}

/* spec/device.md 8.1: the guard runs from the moment the question is on the glass. A board steps the flow before it
 * draws; the step right after the screen came back new (the glass lit again, the board's own screen gone) is before
 * any drawing, and a frame takes its time to reach the glass. */
static void test_guard_counts_from_the_glass(void) {
  rig r;
  int which, how;
  for (which = 0; which < 3; which++) {
    for (how = 0; how < 3; how++) {
      sg_input commit = rig_on_question(&r, which);
      if (how == 0) {
        /* The glass was dark and is lit again: the next step comes before the next frame. */
        sg_flow_shown_anew(&r.f);
      } else if (how == 1) {
        /* The board's own screen stood in front, and is gone this turn: uncovered, stepped, drawn after. Covering
         * drops the reset question itself (8.2); it is asked again, behind the board's screen. */
        sg_flow_cover(&r.f, 1);
        view(&r);
        pass(&r, 5);
        if (which == 0) sg_flow_ask_reset(&r.f);
        view(&r);
        sg_flow_cover(&r.f, 0);
      } else {
        /* Drawn, but not on the glass yet. */
        sg_flow_shown_anew(&r.f);
        sg_flow_view drawn;
        sg_flow_view_get(&r.f, &r.t, &drawn);
      }
      CHECK(!commits_now(&r, commit, job_of(which)));
      /* Then drawn and presented: from that moment, the guard. */
      {
        sg_flow_view v;
        uint64_t drawn_at = r.t.mono_ms, glass;
        sg_flow_view_get(&r.f, &r.t, &v);
        glass = drawn_at + 500u; /* a slow frame */
        sg_flow_presented(&r.f, glass);
        CHECK_INT(r.f.shown_at_ms, glass);
        r.t.input_down_ms = glass + SG_FLOW_COMMIT_GUARD_MS - 1u;
        r.t.mono_ms = r.t.input_down_ms + 80u;
        r.t.input = commit;
        CHECK_INT(sg_flow_step(&r.f, &r.t), SG_JOB_NONE);
        r.t.input = SG_IN_NONE;
        CHECK(!r.f.want_wipe && !r.f.want_store_confirmed && !r.f.want_erase_pairing);
        r.t.input_down_ms = glass + SG_FLOW_COMMIT_GUARD_MS;
        r.t.mono_ms = r.t.input_down_ms + 80u;
        r.t.input = commit;
        {
          /* Asked for now, or kept for when the request that is out comes back. */
          sg_job job = sg_flow_step(&r.f, &r.t);
          CHECK(job == job_of(which) || r.f.want_wipe || r.f.want_store_confirmed || r.f.want_erase_pairing);
        }
        r.t.input = SG_IN_NONE;
        r.t.input_down_ms = 0;
      }
    }
  }
  /* A press whose end the board did not see (a touch controller silent under the finger) commits nothing, however
   * long after the guard it began; it still answers a button that commits nothing. */
  for (which = 0; which < 3; which++) {
    sg_input commit = rig_on_question(&r, which);
    r.t.input_down_ms = r.f.shown_at_ms + 5000u;
    r.t.mono_ms = r.t.input_down_ms + 1000u;
    r.t.input_unconfirmed = 1;
    r.t.input = commit;
    CHECK(sg_flow_step(&r.f, &r.t) != job_of(which));
    CHECK(!r.f.want_wipe && !r.f.want_store_confirmed && !r.f.want_erase_pairing);
    if (which != 2) {
      /* Cancel, "Not my company?": at once. */
      sg_screen before = view(&r).screen;
      r.t.input = SG_IN_PRIMARY;
      (void)sg_flow_step(&r.f, &r.t);
      CHECK(view(&r).screen != before);
    }
    r.t.input = SG_IN_NONE;
    r.t.input_unconfirmed = 0;
    r.t.input_down_ms = 0;
    /* The same press seen to end commits. */
    commit = rig_on_question(&r, which);
    r.t.input_down_ms = r.f.shown_at_ms + 5000u;
    r.t.mono_ms = r.t.input_down_ms + 1000u;
    r.t.input = commit;
    {
      sg_job job = sg_flow_step(&r.f, &r.t);
      CHECK(job == job_of(which) || r.f.want_wipe || r.f.want_store_confirmed || r.f.want_erase_pairing);
    }
    r.t.input = SG_IN_NONE;
    r.t.input_down_ms = 0;
  }
  /* Presented again with nothing new: the guard does not move. */
  (void)rig_on_question(&r, 0);
  {
    uint64_t at = r.f.shown_at_ms;
    sg_flow_presented(&r.f, at + 9000u);
    CHECK_INT(r.f.shown_at_ms, at);
  }
}

static void test_random_campaign(void) {
  static const char *const bodies[] = {CALM, PENDING, STALE, CRIT, OTHER_CALM, V2, "{", ""};
  static const int codes[] = {200, 200, 200, 200, 401, 404, 429, 503, 500};
  rig r;
  unsigned long i;
  unsigned violations = 0, walks = 0, statuses = 0, confirms = 0, wipes = 0, halts = 0;
  sg_job out = SG_JOB_NONE;
  int confirmed_once = 0, had_want_wipe = 0, soon = 0;
  uint64_t last_read_at = 0;
  rng_state = 20261202u;
  rig_init(&r, NULL, NULL, NULL, 1);
  for (i = 0; i < 200000ul; i++) {
    sg_flow_view before, v;
    if (rnd() % 5u) before = view(&r);
    else sg_flow_view_peek(&r.f, &r.t, &before);
    sg_input input = SG_IN_NONE;
    sg_job job = SG_JOB_NONE;
    unsigned tones, roll = rnd() % 100u;
    if (before.screen == SG_SCREEN_HALT || (before.screen == SG_SCREEN_STARTING && r.f.finished)) {
      /* Nothing leaves these; check that, then start another walk. */
      unsigned k;
      for (k = 0; k < 20; k++) {
        pass(&r, rnd() % 400u);
        if (press(&r, (sg_input)(rnd() % 5u)) != SG_JOB_NONE) violations++;
        if (view(&r).screen != before.screen) violations++;
      }
      if (before.screen == SG_SCREEN_HALT) halts++;
      {
        /* One at a time: the order in which a compiler evaluates arguments is its own, and the walk must be the
         * same walk everywhere. */
        const char *code = rnd() % 2u ? "ACDEFGHJ" : NULL;
        const char *device = rnd() % 2u ? ID : NULL;
        const char *confirmed = rnd() % 3u ? NULL : ID;
        int hold = (int)(rnd() % 2u);
        rig_init(&r, code, device, confirmed, hold);
      }
      r.t.now_s = 1000 + rnd() % 100000u;
      out = SG_JOB_NONE;
      confirmed_once = r.f.confirmed_id[0] != 0 && r.f.enroll.device_id[0] != 0;
      last_read_at = 0;
      walks++;
      continue;
    }
    if (roll < 55) {
      if (rnd() % 4u == 0) input = (sg_input)(rnd() % 5u);
      had_want_wipe = r.f.want_wipe;
      /* Most presses come after a look; some come too soon for a committing button, and commit nothing. */
      if (input != SG_IN_NONE) r.t.mono_ms += rnd() % 8u ? SG_FLOW_COMMIT_GUARD_MS : rnd() % SG_FLOW_COMMIT_GUARD_MS;
      soon = r.f.anew || r.f.presenting || sg_commit_too_soon(r.f.shown_at_ms, r.t.mono_ms);
      r.t.input = input;
      job = sg_flow_step(&r.f, &r.t);
      r.t.input = SG_IN_NONE;
      if (job != SG_JOB_NONE) {
        if (out != SG_JOB_NONE) violations++; /* (e) one job at a time */
        out = job;
        /* (d) erased only by the secondary button of the reset question */
        if (job == SG_JOB_WIPE_ALL) {
          wipes++;
          if (r.f.asking_reset == 0) violations++;
        }
      }
      if (input == SG_IN_SECONDARY && before.screen == SG_SCREEN_RESET_CONFIRM && job != SG_JOB_WIPE_ALL && out != SG_JOB_WIPE_ALL &&
          !r.f.want_wipe && !soon) violations++;
      /* (g) a committing button takes no press that began within the guard */
      if (soon && input == SG_IN_SECONDARY && before.screen == SG_SCREEN_RESET_CONFIRM && (job == SG_JOB_WIPE_ALL || (r.f.want_wipe && !had_want_wipe)))
        violations++;
      if (input != SG_IN_SECONDARY && r.f.want_wipe && !had_want_wipe) violations++;
    } else if (roll < 85 && out != SG_JOB_NONE) {
      sg_flow_result res = {0};
      sg_enroll_reply er = {0};
      sg_status_reply sr = {0};
      res.ok = rnd() % 50u != 0;
      if (out == SG_JOB_ENROLL) {
        unsigned pick = rnd() % 6u;
        er.http_status = pick == 0 ? 200 : pick == 1 ? 202 : pick == 2 ? 409 : pick == 3 ? 401 : 503;
        er.body = pick == 0 ? ENROLLED_BODY : pick == 1 ? PENDING_BODY : NULL;
        er.body_len = er.body ? strlen(er.body) : 0;
        if (pick == 5) er.transport = SG_TRANSPORT_NETWORK;
        res.enroll = rnd() % 20u ? &er : NULL;
        res.ok = 1;
      } else if (out == SG_JOB_STATUS) {
        sr.http_status = codes[rnd() % (sizeof codes / sizeof codes[0])];
        sr.body = bodies[rnd() % (sizeof bodies / sizeof bodies[0])];
        sr.body_len = strlen(sr.body);
        if (rnd() % 10u == 0) sr.transport = rnd() % 2u ? SG_TRANSPORT_NETWORK : SG_TRANSPORT_TLS;
        res.status = rnd() % 20u ? &sr : NULL;
        res.ok = 1;
      }
      if (rnd() % 30u == 0) {
        sg_job stray = (sg_job)(1u + rnd() % 10u);
        if (stray != out) sg_flow_done(&r.f, stray, &res, &r.t); /* a result nobody asked for */
      } else {
        if (out == SG_JOB_STORE_CONFIRMED && res.ok) { confirmed_once = 1; confirms++; }
        if ((out == SG_JOB_ERASE_PAIRING || out == SG_JOB_ERASE_CONFIRMED) && res.ok) confirmed_once = 0;
        sg_flow_done(&r.f, out, &res, &r.t);
        if (out == SG_JOB_STATUS && r.f.status_ready && r.f.status.have && r.f.status.last_ok_at == r.t.now_s) last_read_at = r.t.now_s;
        out = SG_JOB_NONE;
      }
      if (r.f.out != out) { if (r.f.out == SG_JOB_NONE) out = SG_JOB_NONE; else violations++; }
    } else {
      pass(&r, rnd() % 10u ? rnd() % 20u : rnd() % 700u);
      if (rnd() % 40u == 0) r.t.net_up = !r.t.net_up;
      if (rnd() % 60u == 0) r.t.clock_known = !r.t.clock_known;
    }
    if (rnd() % 5u) v = view(&r);
    else sg_flow_view_peek(&r.f, &r.t, &v);
    tones = sg_flow_take_tones(&r.f);
    /* (a) the status only on the status screen, and only of a confirmed company */
    if ((v.status != NULL) != (v.screen == SG_SCREEN_STATUS)) violations++;
    if (v.status && !confirmed_once) violations++;
    /* (b) the name only on the question about it */
    if ((v.company != NULL) != (v.screen == SG_SCREEN_CONFIRM)) violations++;
    if (v.company && confirmed_once) violations++;
    /* (c) no sound of the company's state before it is confirmed */
    if (!confirmed_once && (tones & (SG_FLOW_TONE_CRITICAL | SG_FLOW_TONE_RECOVERED | SG_FLOW_TONE_REMINDER))) violations++;
    /* (g) nothing older than a minute */
    if ((v.status || v.company) && r.t.now_s - last_read_at >= SG_STATUS_STALE_S) violations++;
    if (v.flash_on && v.screen != SG_SCREEN_STATUS) violations++;
    if (v.code && v.screen != SG_SCREEN_PAIRING) violations++;
    if (v.screen == SG_SCREEN_STATUS) statuses++;
  }
  CHECK_INT(violations, 0);
  /* The walk went where the rules are. */
  CHECK(walks > 50);
  CHECK(statuses > 1000);
  CHECK(confirms > 20);
  CHECK(wipes > 20);
  CHECK(halts > 5);
}

/* ---- hub views ---- */

#define TAIL_P(pace) ",\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0},\"fresh\":true,\"showNames\":true," \
                     "\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":" #pace "}"
#define CALM_P(pace) HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL_P(pace)
#define HV_HEAD(pace) "{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":" #pace ",\"views\":["
#define HV_A "{\"id\":\"hub-a\",\"eyebrow\":\"A\",\"line\":\"First\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}"
#define HV_B "{\"id\":\"hub-b\",\"eyebrow\":\"B\",\"line\":\"Second\",\"shape\":{\"kind\":\"ring\",\"fill\":5},\"tone\":\"attention\"}"
#define HV30 HV_HEAD(30) HV_A "]}"
#define HV60 HV_HEAD(60) HV_A "," HV_B "]}"
#define HV300 HV_HEAD(300) HV_B "]}"
#define HV_NEWER "{\"v\":2,\"views\":[]}"
#define HV_BAD "{\"v\":1,\"views\":[]}"

/* The board's memory for hub views: static, as a board keeps it. */
static sg_hubviews hub_store;
/* How the hub answers the status request in these tests. */
static const char *status_body = CALM;
static int status_code = 200;

/* A paired, confirmed device that reads hub views in English; nothing asked yet. */
static void rig_views(rig *r, const char *body) {
  rig_init(r, NULL, ID, ID, 1);
  /* Whatever the memory held before, the flow holds nothing in it. */
  memset(&hub_store, 0x5a, sizeof hub_store);
  CHECK_INT(sg_flow_views(&r->f, &hub_store, "en"), 0);
  status_body = body;
  status_code = 200;
}
static void views_answer(rig *r, int status, const char *body) {
  sg_flow_result res = {0};
  sg_hubviews_reply reply = {0};
  reply.http_status = status;
  reply.body = body;
  reply.body_len = body ? strlen(body) : 0;
  res.ok = 1;
  res.views = &reply;
  sg_flow_done(&r->f, SG_JOB_VIEWS, &res, &r->t);
}
/* The hub views on the screen now. */
static unsigned hubs_shown(rig *r) {
  sg_flow_view v = view(r);
  if (v.screen != SG_SCREEN_STATUS) {
    CHECK(v.hub_views == NULL && v.hub_count == 0);
    return 0;
  }
  CHECK(v.hub_count == 0 || v.hub_views != NULL);
  return v.hub_count;
}
/*
 * Lets time run to `until`, a second at a time, as a board would: every status read is answered at once as the hub
 * is set to answer it, and the clock at once. Returns the first other job handed out (it is out then), or SG_JOB_NONE
 * at `until`. A views request is never handed out when the next status read is closer than the gap.
 */
static sg_job run_to(rig *r, uint64_t until) {
  for (;;) {
    sg_job job = step(r);
    if (job == SG_JOB_STATUS) {
      status_answer(r, status_code, status_body);
      continue;
    }
    if (job == SG_JOB_CLOCK) {
      done_ok(r, job, 1);
      continue;
    }
    if (job == SG_JOB_VIEWS) CHECK(r->f.status.next_at >= r->t.now_s + SG_HUBVIEWS_GAP_S);
    if (job != SG_JOB_NONE) return job;
    if (r->t.now_s >= until) return SG_JOB_NONE;
    pass(r, 1);
  }
}
/* Runs on until the views request is handed out, and says when that was; 0 when it was not by `until`. */
static uint64_t views_at(rig *r, uint64_t until) {
  sg_job job = run_to(r, until);
  CHECK(job == SG_JOB_VIEWS || job == SG_JOB_NONE);
  return job == SG_JOB_VIEWS ? r->t.now_s : 0;
}

static void test_views_setup(void) {
  rig r;
  sg_flow_view v;
  /* A board that does not read hub views is never asked to. */
  rig_reading(&r, CALM);
  CHECK_STR(sg_flow_views_path(&r.f), "");
  CHECK_INT(run_to(&r, 2000), SG_JOB_NONE);
  CHECK(view(&r).hub_views == NULL);
  /* Two languages, and the path names the one set. */
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "de"), -1);
  CHECK_STR(sg_flow_views_path(&r.f), "");
  CHECK_INT(run_to(&r, 2100), SG_JOB_NONE);
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "tr"), 0);
  CHECK_STR(sg_flow_views_path(&r.f), SG_HUBVIEWS_PATH "tr");
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "en"), 0);
  CHECK_STR(sg_flow_views_path(&r.f), "/api/ops/devices/views/en");
  CHECK_INT(sg_flow_views(&r.f, NULL, "en"), 0);
  CHECK_STR(sg_flow_views_path(&r.f), "");
  /* The memory given is wiped: nothing that was in it is ever shown. */
  rig_views(&r, CALM);
  {
    static const sg_hubviews zero;
    CHECK(memcmp(&hub_store, &zero, sizeof zero) == 0);
  }
  /* The first request goes as soon as the conditions hold: right after the first status read. */
  CHECK_INT(views_at(&r, 1100), 1000);
  CHECK_INT(r.f.status.last_ok_at, 1000);
  CHECK_INT(hubs_shown(&r), 0);
  views_answer(&r, 200, HV60);
  v = view(&r);
  CHECK_INT(v.screen, SG_SCREEN_STATUS);
  CHECK_INT(v.hub_count, 2);
  if (v.hub_count == 2) {
    CHECK_STR(v.hub_views[0].id, "hub-a");
    CHECK_STR(v.hub_views[1].id, "hub-b");
    CHECK_INT(v.hub_views[1].tone, SG_TONE_ATTENTION);
  }
  /* Then at the pace the answer gave, the status read of that second first. */
  CHECK_INT(views_at(&r, 1200), 1060);
  CHECK_INT(r.f.status.last_ok_at, 1060);
  views_answer(&r, 200, HV30);
  CHECK_INT(hubs_shown(&r), 1);
  CHECK_INT(views_at(&r, 1200), 1090);
  views_answer(&r, 200, HV300);
  CHECK_INT(views_at(&r, 1500), 1390);
}

static void test_views_keep_off_the_status_reads(void) {
  rig r;
  /* A status pace of 7: the views due at 1060 wait for the read at 1063, the first moment the next is 6 away. */
  rig_views(&r, CALM_P(7));
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 1100), 1063);
  CHECK_INT(r.f.status.last_ok_at, 1063);
  /* A pace of 6 leaves exactly the gap; a pace of 5 never does, and no views are read. */
  rig_views(&r, CALM_P(6));
  CHECK_INT(views_at(&r, 1100), 1000);
  rig_views(&r, CALM_P(5));
  CHECK_INT(views_at(&r, 4000), 0);
  /* A status read due in the same second goes first. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(run_to(&r, 1059), SG_JOB_NONE);
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  CHECK_INT(step(&r), SG_JOB_VIEWS);
  views_answer(&r, 200, HV60);
  /* So does a stored write. */
  CHECK_INT(run_to(&r, 1119), SG_JOB_NONE);
  pass(&r, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CALM);
  r.f.want_erase_code = 1;
  CHECK_INT(step(&r), SG_JOB_ERASE_CODE);
  CHECK_INT(step(&r), SG_JOB_NONE);
  done_ok(&r, SG_JOB_ERASE_CODE, 1);
  CHECK_INT(step(&r), SG_JOB_VIEWS);
  /* While one is out nothing else is handed out, and an answer for another job is not taken. */
  pass(&r, 3);
  CHECK_INT(step(&r), SG_JOB_NONE);
  status_answer(&r, 401, NULL);
  CHECK_INT(r.f.status.unauthorized, 0);
  CHECK_INT(r.f.status.last_ok_at, 1120);
  views_answer(&r, 200, HV60);
  CHECK_INT(hubs_shown(&r), 2);
}

static void test_views_only_while_the_status_screen_stands(void) {
  rig r;
  /* Not before the company is confirmed. */
  rig_init(&r, NULL, ID, NULL, 1);
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "en"), 0);
  status_body = CALM;
  status_code = 200;
  CHECK_INT(run_to(&r, 1600), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  /* Not while the status cannot be read: the views held go with it, at once. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  status_code = 503;
  CHECK_INT(run_to(&r, 1059), SG_JOB_NONE);
  CHECK_INT(hubs_shown(&r), 2);
  CHECK_INT(run_to(&r, 1060), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(r.f.views_held, 0);
  CHECK_INT(run_to(&r, 1400), SG_JOB_NONE);
  /* The status is read again: the first request goes at once, the pace of the last answer is over. */
  status_code = 200;
  CHECK(views_at(&r, 1800) != 0);
  CHECK_INT(r.f.status.last_ok_at, r.t.now_s);
  /* Not behind the reset question, though the status is still read there; the views held stay. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(press(&r, SG_IN_HOLD), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(run_to(&r, 1095), SG_JOB_NONE);
  CHECK_INT(r.f.status.last_ok_at, 1090);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_VIEWS);
  CHECK_INT(hubs_shown(&r), 2);
}

static void test_views_back_off(void) {
  rig r;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  /* No answer in time, 503, 404, 429, lost, 503: 60 seconds doubling to 10 minutes. */
  CHECK_INT(views_at(&r, 1100), 1060);
  views_answer(&r, 0, NULL);
  CHECK_INT(views_at(&r, 1200), 1120);
  views_answer(&r, 503, NULL);
  /* The views are kept meanwhile, until their hold time: 2 * 60 + 30 after the answer taken at 1000. */
  CHECK_INT(run_to(&r, 1149), SG_JOB_NONE);
  CHECK_INT(hubs_shown(&r), 2);
  CHECK_INT(run_to(&r, 1150), SG_JOB_NONE);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(views_at(&r, 1300), 1240);
  views_answer(&r, 404, NULL);
  CHECK_INT(views_at(&r, 1500), 1480);
  views_answer(&r, 429, NULL);
  CHECK_INT(views_at(&r, 2000), 1960);
  sg_flow_done(&r.f, SG_JOB_VIEWS, NULL, &r.t);
  CHECK_INT(views_at(&r, 2600), 2560);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 3200), 3160);
  /* A body that is not views, and a redirect, are the same "not now". */
  views_answer(&r, 200, HV_BAD);
  CHECK_INT(views_at(&r, 3800), 3760);
  views_answer(&r, 302, NULL);
  CHECK_INT(views_at(&r, 4400), 4360);
  /* An answer that is read forgives the back-off. */
  views_answer(&r, 200, HV60);
  CHECK_INT(hubs_shown(&r), 2);
  CHECK_INT(views_at(&r, 4500), 4420);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 4500), 4480);
  /* A body that is not views keeps what is held. */
  views_answer(&r, 200, HV_BAD);
  CHECK_INT(hubs_shown(&r), 2);
  /* The jitter only lengthens a back-off, by at most a quarter. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  r.t.jitter = 1000; /* 1000 % (60 / 4 + 1) = 8 */
  views_answer(&r, 503, NULL);
  r.t.jitter = 0;
  CHECK_INT(views_at(&r, 1100), 1068);
  /* At most ten minutes and a quarter: a longer wait was planned on a clock that has since run backwards. */
  views_answer(&r, 503, NULL);
  r.f.views_next_at = r.t.now_s + SG_HUBVIEWS_BACKOFF_MAX_S + SG_HUBVIEWS_BACKOFF_MAX_S / 4u;
  CHECK_INT(run_to(&r, r.t.now_s + 5), SG_JOB_NONE);
  r.f.views_next_at = r.t.now_s + SG_HUBVIEWS_BACKOFF_MAX_S + SG_HUBVIEWS_BACKOFF_MAX_S / 4u + 1u;
  CHECK_INT(run_to(&r, r.t.now_s + 15), SG_JOB_VIEWS);
}

/* At a pace of 30, 60 and 300 the views go exactly 2 * pace + 30 after the answer taken, though no request was made
 * since, and while one is out; that request's answer, coming after, is taken. The status is read every 7 seconds,
 * so that a request can start within 5 seconds of the end. */
static void hold_time(int answer_503) {
  static const char *const bodies[] = {HV30, HV60, HV300};
  static const uint64_t paces[] = {30, 60, 300};
  unsigned i;
  for (i = 0; i < 3; i++) {
    rig r;
    uint64_t end = 1000 + 2 * paces[i] + SG_HUBVIEWS_HOLD_EXTRA_S;
    int failed_before = t_failed;
    sg_job job;
    rig_views(&r, CALM_P(7));
    CHECK_INT(views_at(&r, 1100), 1000);
    views_answer(&r, 200, bodies[i]);
    CHECK(hubs_shown(&r) > 0);
    /* Behind the reset question no request is made. */
    press(&r, SG_IN_HOLD);
    CHECK_INT(run_to(&r, end - 6), SG_JOB_NONE);
    job = press(&r, SG_IN_PRIMARY);
    if (job == SG_JOB_NONE) job = run_to(&r, end - 1);
    CHECK_INT(job, SG_JOB_VIEWS);
    CHECK(r.t.now_s < end);
    CHECK(hubs_shown(&r) > 0);
    while (r.t.now_s < end - 1) {
      pass(&r, 1);
      CHECK_INT(step(&r), SG_JOB_NONE);
      CHECK(hubs_shown(&r) > 0);
    }
    pass(&r, 1);
    CHECK_INT(step(&r), SG_JOB_NONE);
    CHECK_INT(hubs_shown(&r), 0);
    CHECK_INT(r.f.views_held, 0);
    pass(&r, 1);
    if (answer_503) {
      /* "Not now" for the request that was out as the hold ended: nothing held, one step of back-off. */
      views_answer(&r, 503, NULL);
      CHECK_INT(hubs_shown(&r), 0);
      CHECK_INT(r.f.views_backoff_s, SG_HUBVIEWS_BACKOFF_MIN_S);
      {
        /* At the end of the back-off, or the first moment after it that the status reads every 7 seconds leave. */
        uint64_t at = views_at(&r, end + 200);
        CHECK(at >= end + 1 + SG_HUBVIEWS_BACKOFF_MIN_S && at < end + 1 + SG_HUBVIEWS_BACKOFF_MIN_S + 7);
      }
    } else {
      views_answer(&r, 200, bodies[i]);
      CHECK(hubs_shown(&r) > 0);
    }
    if (t_failed != failed_before) printf("  at a pace of %u, answer %s\n", (unsigned)paces[i], answer_503 ? "503" : "200");
  }
}

static void test_views_hold_time(void) {
  hold_time(0);
  hold_time(1);
}

static void test_views_401_and_newer(void) {
  rig r;
  uint64_t status_next;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(views_at(&r, 1100), 1060);
  status_next = r.f.status.next_at;
  /* 401: the views go; the device stays confirmed and its status untouched; asked again as after "not now". */
  views_answer(&r, 401, "{\"error\":\"unauthorized\"}");
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(r.f.status.unauthorized, 0);
  CHECK_INT(r.f.status.resync, 0);
  CHECK_INT(r.f.status.next_at, status_next);
  CHECK_INT(views_at(&r, 1200), 1120);
  /* A second one never makes the device refused. */
  views_answer(&r, 401, NULL);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(r.f.status.unauthorized, 0);
  CHECK_INT(views_at(&r, 1300), 1240);
  views_answer(&r, 200, HV60);
  CHECK_INT(hubs_shown(&r), 2);
  /* A newer version: the views go, the status stays, no "update needed"; five minutes, and the back-off forgiven. */
  CHECK_INT(views_at(&r, 1400), 1300);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 1400), 1360);
  status_next = r.f.status.next_at;
  views_answer(&r, 200, HV_NEWER);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(r.f.status.next_at, status_next);
  CHECK_INT(views_at(&r, 1800), 1660);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 1800), 1720);
}

/* A request out when the conditions end is discarded whole, whatever comes back: nothing taken, nothing forgiven,
 * no step added. */
enum { END_STALE, END_RESET, END_LANG, END_ASK, END_COVER, END_COVER_BACK };
static void discarded(int how, int status, const char *body) {
  rig r;
  sg_job next = SG_JOB_NONE;
  int failed_before = t_failed;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  /* One step of back-off is running, to see that nothing forgives it or adds to it. */
  CHECK_INT(views_at(&r, 1100), 1060);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 1200), 1120);
  CHECK_INT(r.f.views_backoff_s, 60);
  switch (how) {
    case END_STALE:
      /* Out for a minute: the status read waits behind it and the status goes stale. */
      while (r.t.now_s < 1180) {
        pass(&r, 1);
        CHECK_INT(step(&r), SG_JOB_NONE);
      }
      CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
      pass(&r, 1);
      views_answer(&r, status, body);
      /* The status comes back; the views do not, until a new request is answered. */
      CHECK_INT(step(&r), SG_JOB_STATUS);
      status_answer(&r, 200, CALM);
      CHECK_INT(hubs_shown(&r), 0);
      next = step(&r);
      break;
    case END_RESET:
      pass(&r, 1);
      press(&r, SG_IN_HOLD);
      pass(&r, 1);
      views_answer(&r, status, body);
      pass(&r, 1);
      /* The back-off is over by then, so the first request goes at once. */
      next = press(&r, SG_IN_PRIMARY);
      /* Kept: the reset question does not drop them, and the late answer neither drops nor replaces them. */
      CHECK_INT(hubs_shown(&r), 2);
      break;
    case END_LANG:
      pass(&r, 2);
      CHECK_INT(sg_flow_views(&r.f, &hub_store, "tr"), 0);
      CHECK_INT(hubs_shown(&r), 0);
      pass(&r, 1);
      views_answer(&r, status, body);
      CHECK_INT(hubs_shown(&r), 0);
      next = step(&r);
      break;
    case END_ASK:
      /* A board's own menu asks the reset question; the person cancels in the very next step. */
      pass(&r, 1);
      sg_flow_ask_reset(&r.f);
      CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
      pass(&r, 1);
      CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
      CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
      pass(&r, 1);
      views_answer(&r, status, body);
      CHECK_INT(hubs_shown(&r), 2);
      next = step(&r);
      break;
    case END_COVER:
      pass(&r, 1);
      sg_flow_cover(&r.f, 1);
      /* Kept, as behind the reset question, but not handed out while the screen is covered. */
      CHECK_INT(hubs_shown(&r), 0);
      CHECK_INT(r.f.views_held, 1);
      pass(&r, 1);
      views_answer(&r, status, body);
      CHECK_INT(hubs_shown(&r), 0);
      /* Nothing starts while covered; the status is still read. */
      CHECK_INT(run_to(&r, 1140), SG_JOB_NONE);
      CHECK_INT(r.f.status.last_ok_at, 1135);
      sg_flow_cover(&r.f, 0);
      /* The late answer neither dropped nor replaced them. */
      CHECK_INT(hubs_shown(&r), 2);
      next = step(&r);
      break;
    case END_COVER_BACK:
      /* Covered and uncovered again before the answer comes: still discarded. */
      pass(&r, 1);
      sg_flow_cover(&r.f, 1);
      sg_flow_cover(&r.f, 0);
      pass(&r, 1);
      views_answer(&r, status, body);
      CHECK_INT(hubs_shown(&r), 2);
      next = step(&r);
      break;
  }
  CHECK_INT(r.f.views_backoff_s, 60);
  /* The back-off is over by then, so the first request goes at once, in the language now set. */
  CHECK_INT(next, SG_JOB_VIEWS);
  CHECK_STR(sg_flow_views_path(&r.f), how == END_LANG ? SG_HUBVIEWS_PATH "tr" : SG_HUBVIEWS_PATH "en");
  views_answer(&r, 503, NULL);
  CHECK_INT(r.f.views_backoff_s, 120);
  if (t_failed != failed_before) printf("  ending %d, answer %d\n", how, status);
}

static void test_views_out_when_the_conditions_end(void) {
  int how;
  for (how = END_STALE; how <= END_COVER_BACK; how++) {
    discarded(how, 200, HV30);
    discarded(how, 503, NULL);
    discarded(how, 401, NULL);
    discarded(how, 200, HV_NEWER);
    discarded(how, 200, HV_BAD);
    discarded(how, 404, NULL);
    discarded(how, 429, NULL);
    discarded(how, 302, NULL);
  }
}

/* Two requests discarded one after the other: neither adds a step or forgives one. */
static void test_two_discarded_requests(void) {
  rig r;
  int i;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(views_at(&r, 1100), 1060);
  views_answer(&r, 503, NULL);
  CHECK_INT(views_at(&r, 1200), 1120);
  for (i = 0; i < 2; i++) {
    pass(&r, 1);
    press(&r, SG_IN_HOLD);
    pass(&r, 1);
    views_answer(&r, i ? 200 : 503, i ? HV30 : NULL);
    CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_VIEWS);
    CHECK_INT(r.f.views_backoff_s, 60);
    CHECK_INT(hubs_shown(&r), 2);
  }
  views_answer(&r, 503, NULL);
  CHECK_INT(r.f.views_backoff_s, 120);
}

static void test_views_while_covered(void) {
  rig r;
  int i;
  /* Covered with nothing out for a moment: the views are kept, not handed out meanwhile, and back on uncover. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  sg_flow_cover(&r.f, 1);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(run_to(&r, 1149), SG_JOB_NONE);
  CHECK_INT(r.f.views_held, 1);
  sg_flow_cover(&r.f, 0);
  CHECK_INT(hubs_shown(&r), 2);
  /* Covered past their hold time: no request starts, the status is read as ever, and the hold time drops them. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  sg_flow_cover(&r.f, 1);
  CHECK_INT(run_to(&r, 1300), SG_JOB_NONE);
  CHECK_INT(r.f.status.last_ok_at, 1300);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(r.f.views_held, 0);
  /* Uncovered after the pace of the answer taken has run out: the first request goes at once. */
  sg_flow_cover(&r.f, 0);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(step(&r), SG_JOB_VIEWS);
  views_answer(&r, 503, NULL);
  /* A back-off that runs is not cut short, however often the screen is covered and uncovered. */
  for (i = 0; i < 59; i++) {
    sg_flow_cover(&r.f, 1);
    CHECK_INT(run_to(&r, r.t.now_s), SG_JOB_NONE);
    sg_flow_cover(&r.f, 0);
    CHECK_INT(run_to(&r, r.t.now_s + 1), SG_JOB_NONE);
    if (r.t.now_s >= 1359) break;
  }
  CHECK_INT(views_at(&r, 1400), 1360);
  /* Nor is the wait after a newer version. */
  views_answer(&r, 200, HV_NEWER);
  for (i = 0; i < 299; i++) {
    sg_flow_cover(&r.f, i % 2);
    CHECK_INT(run_to(&r, r.t.now_s + 1), SG_JOB_NONE);
    if (r.t.now_s >= 1659) break;
  }
  sg_flow_cover(&r.f, 0);
  CHECK_INT(views_at(&r, 1700), 1660);
  /* A board that does not read views may cover too: nothing changes. */
  rig_reading(&r, CALM);
  sg_flow_cover(&r.f, 1);
  status_body = CALM;
  status_code = 200;
  CHECK_INT(run_to(&r, 1100), SG_JOB_NONE);
  CHECK_INT(r.f.status.last_ok_at, 1090);
}

/* A board that waits inside a job takes a hub view down when its hold ends or the status's own time does, whichever
 * comes first. */
static void test_hub_shown_until(void) {
  rig r;
  sg_job job;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 0);
  views_answer(&r, 200, HV30);
  view(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 1060);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 1060);
  /* The hold end first: the status is read on, the views requests fail. */
  while ((job = run_to(&r, 1075)) == SG_JOB_VIEWS) views_answer(&r, 503, NULL);
  view(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 1135);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 1090);
  /* The status's time first: it is no longer read. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV30);
  status_code = 503;
  while ((job = run_to(&r, 1050)) == SG_JOB_VIEWS) views_answer(&r, 503, NULL);
  view(&r);
  CHECK_INT(sg_flow_shown_until(&r.f), 1060);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 1060);
  /* Nothing handed out, nothing to take down. */
  sg_flow_cover(&r.f, 1);
  view(&r);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 0);
}

/* Refused, a newer status version and an erased confirmation each need another job's answer, and no other job is
 * handed out while the views request is out: they come after its answer, and drop what it brought. */
static void test_views_dropped_with_the_company(void) {
  rig r;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  status_body = V2;
  CHECK_INT(run_to(&r, 1015), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_UPDATE_NEEDED);
  CHECK_INT(r.f.views_held, 0);
  CHECK_INT(run_to(&r, 2000), SG_JOB_NONE);
  /* Refused. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  status_code = 401;
  CHECK_INT(run_to(&r, 1015), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK_INT(r.f.views_held, 0);
  CHECK_INT(run_to(&r, 2000), SG_JOB_NONE);
  /* Pair again: the confirmation goes, and the views with it. */
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
  done_ok(&r, SG_JOB_ERASE_PAIRING, 1);
  {
    static const sg_hubviews zero;
    CHECK(memcmp(&hub_store, &zero, sizeof zero) == 0);
  }
  /* The reset question's "erase": the request out comes back first, and is not taken. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(views_at(&r, 1100), 1060);
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_NONE);
  views_answer(&r, 200, HV30);
  CHECK_INT(step(&r), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  CHECK_INT(r.f.views_held, 0);
  /* A device that stops keeps nothing. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(run_to(&r, 1015), SG_JOB_NONE);
  r.f.want_store_confirmed = 0;
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  r.f.out = SG_JOB_STORE_CONFIRMED;
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(r.f.views_held, 0);
}

/* A status that turns service names off: views held while names were on go at once, and no wait is shortened. */
static void test_views_dropped_when_names_turn_off(void) {
  static const sg_hubviews zero;
  rig r;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(r.f.views_named, 1);
  CHECK_INT(run_to(&r, 1014), SG_JOB_NONE);
  CHECK_INT(hubs_shown(&r), 2);
  /* The status read at 1015 says names are off: the views go with that answer, the status stays. */
  status_body = CALM_NO_NAMES;
  CHECK_INT(run_to(&r, 1015), SG_JOB_NONE);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_INT(r.f.views_held, 0);
  CHECK_INT(r.f.views_named, 0);
  CHECK(memcmp(&hub_store, &zero, sizeof zero) == 0);
  CHECK_INT(hubs_shown(&r), 0);
  CHECK_INT(sg_flow_hub_shown_until(&r.f), 0);
  /* No wait is shortened: the next request is at the pace of the answer taken at 1000. */
  CHECK_INT(views_at(&r, 1100), 1060);
  views_answer(&r, 200, HV60);
  CHECK_INT(r.f.views_named, 0);
  /* Views taken while names are off stay while they stay off (reads at 1075 and 1090). */
  CHECK_INT(run_to(&r, 1100), SG_JOB_NONE);
  CHECK_INT(hubs_shown(&r), 2);
  /* A read that allows names marks them (1105); a read that then says off drops them (1120), before the request due
   * at 1120 is made. */
  status_body = CALM;
  CHECK_INT(run_to(&r, 1110), SG_JOB_NONE);
  CHECK_INT(r.f.views_named, 1);
  CHECK_INT(hubs_shown(&r), 2);
  status_body = CALM_NO_NAMES;
  CHECK_INT(views_at(&r, 1200), 1120);
  CHECK_INT(r.f.views_held, 0);
  /* A critical level keeps them while names stay on; a critical status that turns names off drops them. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  status_body = CRIT;
  CHECK_INT(run_to(&r, 1015), SG_JOB_NONE);
  CHECK_INT(r.f.views_held, 1);
  status_body = CRITICAL_NO_NAMES;
  CHECK_INT(run_to(&r, 1030), SG_JOB_NONE);
  CHECK_INT(r.f.views_held, 0);
}

static void test_views_after_the_conditions_return(void) {
  rig r;
  /* A back-off that is running is waited out. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 503, NULL);
  CHECK_INT(run_to(&r, 1010), SG_JOB_NONE);
  press(&r, SG_IN_HOLD);
  CHECK_INT(run_to(&r, 1020), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(views_at(&r, 1100), 1060);
  /* Nor is the pace of an answer taken: the next request goes when it ends, not on the cancel. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(run_to(&r, 1010), SG_JOB_NONE);
  press(&r, SG_IN_HOLD);
  CHECK_INT(run_to(&r, 1020), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(views_at(&r, 1100), 1060);
  /* The same for a cover of the board's own. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(run_to(&r, 1010), SG_JOB_NONE);
  sg_flow_cover(&r.f, 1);
  CHECK_INT(run_to(&r, 1020), SG_JOB_NONE);
  sg_flow_cover(&r.f, 0);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(views_at(&r, 1100), 1060);
  /* The five minutes after a newer version are waited out like a back-off. */
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV_NEWER);
  CHECK_INT(run_to(&r, 1010), SG_JOB_NONE);
  press(&r, SG_IN_HOLD);
  CHECK_INT(run_to(&r, 1020), SG_JOB_NONE);
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_NONE);
  CHECK_INT(views_at(&r, 1400), 1300);
}

/* A cover, or the reset question, toggled every second through a pace wait of 60 seconds and a back-off of 60 after
 * it: one request, at the end of the pace, and none before the back-off's end. */
static void toggled(int reset_question) {
  rig r;
  unsigned requests = 0;
  uint64_t first = 0;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  while (r.t.now_s < 1119) {
    sg_job job;
    int hide;
    pass(&r, 1);
    /* Hidden on odd seconds, shown on even ones. */
    hide = (int)(r.t.now_s % 2u);
    if (reset_question) job = press(&r, hide ? SG_IN_HOLD : SG_IN_PRIMARY);
    else {
      sg_flow_cover(&r.f, hide);
      job = step(&r);
    }
    while (job != SG_JOB_NONE) {
      if (job == SG_JOB_STATUS) status_answer(&r, 200, CALM);
      else if (job == SG_JOB_VIEWS) {
        if (!requests) first = r.t.now_s;
        requests++;
        views_answer(&r, 503, NULL);
      } else {
        CHECK_INT(job, SG_JOB_NONE);
        break;
      }
      job = step(&r);
    }
  }
  CHECK_INT(requests, 1);
  CHECK_INT(first, 1060);
}

static void test_waits_outlive_a_cover_toggled_every_second(void) {
  toggled(0);
  toggled(1);
}

/* A new language is another path: the pace of the old one's answer is over, a back-off is not. */
static void test_a_new_language_ends_the_pace_only(void) {
  rig r;
  rig_views(&r, CALM);
  CHECK_INT(views_at(&r, 1100), 1000);
  views_answer(&r, 200, HV60);
  CHECK_INT(run_to(&r, 1020), SG_JOB_NONE);
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "tr"), 0);
  CHECK_INT(step(&r), SG_JOB_VIEWS);
  views_answer(&r, 503, NULL);
  CHECK_INT(run_to(&r, 1030), SG_JOB_NONE);
  CHECK_INT(sg_flow_views(&r.f, &hub_store, "en"), 0);
  CHECK_INT(step(&r), SG_JOB_NONE);
  CHECK_INT(views_at(&r, 1100), 1080);
}

/*
 * The core cannot hold the board to its 5 seconds; it shows what happens around them. A views request handed out at
 * 1000, with the next status read due at `due`, finished `t` seconds later: the status read comes on the first step
 * at or after both the finish and its due time, never later, so it is late by max(0, finish - due) and no more. A
 * board that keeps its limit (t up to 5, with the 6 seconds of gap) is never late; one that takes 9 is late by 3 at
 * a status pace of 6.
 */
static void status_read_after_views(const char *status, uint64_t due, uint64_t t) {
  rig r;
  uint64_t finish = 1000 + t, want = finish > due ? finish : due;
  int failed_before = t_failed;
  rig_views(&r, status);
  CHECK_INT(views_at(&r, 1100), 1000);
  CHECK_INT(r.f.status.next_at, due);
  while (r.t.now_s < finish) {
    pass(&r, 1);
    CHECK_INT(step(&r), SG_JOB_NONE);
  }
  views_answer(&r, 200, HV60);
  for (;;) {
    sg_job job = step(&r);
    if (job == SG_JOB_STATUS) break;
    CHECK_INT(job, SG_JOB_NONE);
    if (r.t.now_s > want) break;
    pass(&r, 1);
  }
  CHECK_INT(r.t.now_s, want);
  CHECK_INT(r.t.now_s - due, finish > due ? finish - due : 0);
  if (t_failed != failed_before) printf("  due at %u, finished after %u s\n", (unsigned)due, (unsigned)t);
}

static void test_a_status_read_due_during_views_comes_on_the_first_step_after(void) {
  static const uint64_t lasts[] = {0, 1, 5, 9};
  unsigned i;
  for (i = 0; i < 4; i++) {
    status_read_after_views(CALM_P(6), 1006, lasts[i]);
    status_read_after_views(CALM, 1015, lasts[i]);
  }
  /* A board that takes 18 seconds at a status pace of 15: late by 3. */
  status_read_after_views(CALM, 1015, 18);
}

/*
 * The status path does not change for hub views. The same scripted status answers are given twice, once to a device
 * that reads no hub views and once to one that reads them with every kind of answer. Six of every seven requests
 * take 0 to 5 seconds, as a board within its limit does; every seventh runs until the very second the next status
 * read falls due (6 seconds or more: a board past its limit, finishing exactly then). Every views request is checked
 * to start no closer than 6 seconds to the next status read, and a status read that is due when a views answer
 * comes is handed out on the very next step. Every status read is handed out at the same moment in both runs, and
 * leaves the same screen, the same sounds and the same 401 count.
 */
typedef struct {
  uint64_t at;
  sg_screen screen;
  unsigned tones;
  unsigned unauthorized;
} status_record;

#define SCRIPT_RECORDS 200
#define SCRIPT_TONES 64
/* Every sound made, and the second it was made in. */
typedef struct {
  uint64_t at;
  unsigned tones;
} tone_record;
static unsigned script_tones;
static unsigned run_script(int with_views, status_record *records, tone_record *tones) {
  /* What the hub answers, read after read. */
  static const struct { int code; const char *body; uint32_t retry_after; } script[] = {
      {200, CALM, 0}, {200, CALM_P(20), 0}, {503, NULL, 0}, {200, CALM, 0}, {429, NULL, 7}, {200, PENDING, 0},
      {200, CALM_P(25), 0}, {401, NULL, 0}, {200, CALM, 0}, {200, CRIT, 0}, {200, CRIT, 0}, {404, NULL, 0},
      {200, CRIT_TWO, 0}, {200, CALM, 0}, {0, NULL, 0}, {200, CALM_P(9), 0}, {200, "{}", 0}, {200, CALM, 0},
      {401, NULL, 0}, {401, NULL, 0}, {503, NULL, 0}, {200, CALM, 0}, {200, V2, 0}, {429, NULL, 0}, {200, CALM, 0},
      {200, STALE, 0}, {200, CALM_P(30), 0}, {200, CALM_P(30), 0}};
  static const struct { int code; const char *body; } answers[] = {
      {200, HV60}, {503, NULL}, {0, NULL}, {200, HV30}, {401, NULL}, {200, HV_NEWER}, {200, HV_BAD}, {404, NULL},
      {429, NULL}, {200, HV300}, {302, NULL}};
  rig r;
  unsigned n = 0, reads = 0, asked = 0;
  int expect_status = 0;
  unsigned waited = 0;
  script_tones = 0;
  rig_init(&r, NULL, ID, ID, 1);
  if (with_views) CHECK_INT(sg_flow_views(&r.f, &hub_store, "tr"), 0);
  while (r.t.now_s < 1000 + 4 * 3600 && n < SCRIPT_RECORDS) {
    sg_job job;
    /* The jitter is the same at the same moment in both runs. */
    r.t.jitter = (uint32_t)(r.t.now_s * 2654435761u);
    /* The views run has its screen covered and uncovered now and then, as a board's menu would. */
    if (with_views && (r.t.now_s * 7919u) % 37u == 0) sg_flow_cover(&r.f, !r.f.covered);
    job = step(&r);
    if (expect_status) {
      CHECK(job == SG_JOB_STATUS || job == SG_JOB_CLOCK);
      expect_status = 0;
    }
    {
      unsigned made = sg_flow_take_tones(&r.f);
      if (made && script_tones < SCRIPT_TONES) {
        tones[script_tones].at = r.t.now_s;
        tones[script_tones].tones = made;
        script_tones++;
      }
    }
    if (job == SG_JOB_STATUS) {
      sg_flow_result res = {0};
      sg_status_reply reply = {0};
      /* Reads 60 to 119 are all critical: twenty minutes of it, so that the reminders sound. */
      unsigned k = reads >= 60 && reads < 120 ? 9 : reads % (sizeof script / sizeof script[0]);
      reads++;
      reply.transport = script[k].code ? SG_TRANSPORT_OK : SG_TRANSPORT_NETWORK;
      reply.http_status = script[k].code;
      reply.body = script[k].body;
      reply.body_len = script[k].body ? strlen(script[k].body) : 0;
      reply.retry_after_s = script[k].retry_after;
      res.ok = 1;
      res.status = &reply;
      sg_flow_done(&r.f, SG_JOB_STATUS, &res, &r.t);
      records[n].at = r.t.now_s;
      records[n].screen = view(&r).screen;
      records[n].tones = sg_flow_take_tones(&r.f);
      records[n].unauthorized = r.f.status.unauthorized;
      n++;
      continue;
    }
    if (job == SG_JOB_CLOCK) {
      done_ok(&r, job, 1);
      continue;
    }
    if (job == SG_JOB_VIEWS) {
      unsigned k = asked++;
      uint64_t lasts = k % 6;
      /* Every seventh finishes in the very second the next status read falls due. */
      if (k % 7 == 6) lasts = r.f.status.next_at - r.t.now_s;
      CHECK(with_views);
      CHECK(r.f.status.next_at >= r.t.now_s + SG_HUBVIEWS_GAP_S);
      while (lasts--) {
        pass(&r, 1);
        r.t.jitter = (uint32_t)(r.t.now_s * 2654435761u);
        CHECK_INT(step(&r), SG_JOB_NONE);
      }
      views_answer(&r, answers[k % (sizeof answers / sizeof answers[0])].code, answers[k % (sizeof answers / sizeof answers[0])].body);
      /* A status read due by now comes on the next step (or the clock it needs first). */
      expect_status = r.f.status.next_at <= r.t.now_s;
      if (expect_status) waited++;
      continue;
    }
    CHECK_INT(job, SG_JOB_NONE);
    pass(&r, 1);
  }
  if (with_views) CHECK(asked > 20 && waited > 2);
  return n;
}

static void test_status_path_unchanged_by_views(void) {
  static status_record without[SCRIPT_RECORDS], with[SCRIPT_RECORDS];
  static tone_record tones_without[SCRIPT_TONES], tones_with[SCRIPT_TONES];
  unsigned n = run_script(0, without, tones_without), sounds = script_tones;
  unsigned m = run_script(1, with, tones_with), i, screens = 0, reminders = 0;
  CHECK_INT(m, n);
  /* The same sounds at the same seconds, the reminders of a long outage among them. */
  CHECK_INT(script_tones, sounds);
  for (i = 0; i < sounds && i < script_tones; i++) {
    CHECK(tones_without[i].at == tones_with[i].at && tones_without[i].tones == tones_with[i].tones);
    if (tones_with[i].tones & SG_FLOW_TONE_REMINDER) reminders++;
  }
  CHECK(reminders >= 1);
  CHECK(n > 100);
  for (i = 0; i < n && i < m; i++) {
    int same = without[i].at == with[i].at && without[i].screen == with[i].screen && without[i].tones == with[i].tones &&
               without[i].unauthorized == with[i].unauthorized;
    CHECK(same);
    if (!same) {
      printf("  status read %u: at %u/%u, screen %d/%d\n", i, (unsigned)without[i].at, (unsigned)with[i].at, without[i].screen, with[i].screen);
      break;
    }
    if (without[i].screen != SG_SCREEN_STATUS) screens++;
  }
  /* The script went through the screens the views must not touch. */
  CHECK(screens > 10);
}

/* ---- settings from the hub service (spec/device.md 7.8) ---- */

#define QUIET_SET ",\"settings\":{\"sound\":\"normal\",\"quiet\":true,\"screenOff\":0}"
#define OFF_SET ",\"settings\":{\"sound\":\"off\",\"quiet\":false,\"screenOff\":0}"
#define LOW_SET ",\"settings\":{\"sound\":\"low\",\"quiet\":false,\"screenOff\":600}"

/* `body` with the settings field `field` added at its end. Four buffers in turn: a test may hold that many at once. */
static const char *with(const char *body, const char *field) {
  static char bufs[4][2048];
  static unsigned next;
  char *b = bufs[next++ % 4u];
  size_t n = strlen(body);
  memcpy(b, body, n - 1);
  b[n - 1] = 0;
  strcat(b, field);
  strcat(b, "}");
  return b;
}
static int settings_default(const rig *r) {
  sg_device_settings s = sg_flow_settings(&r->f, r->t.now_s);
  return s.sound == SG_LOUDNESS_NORMAL && !s.quiet && s.screen_off_s == 0 && sg_flow_sound(&r->f, r->t.now_s) == SG_LOUDNESS_NORMAL;
}
/* The next status read, at once, answered with `body`; then a turn. */
static void read_now(rig *r, const char *body) {
  r->f.status.next_at = r->t.now_s;
  CHECK_INT(step(r), SG_JOB_STATUS);
  status_answer(r, 200, body);
  step(r);
}
/* Keeps the status `body` read for `seconds`; returns the tones heard. */
static unsigned held_for(rig *r, const char *body, unsigned seconds) {
  unsigned heard = 0, i;
  for (i = 0; i < seconds; i++) {
    sg_job job = step(r);
    if (job == SG_JOB_STATUS) status_answer(r, 200, body);
    heard |= sg_flow_take_tones(&r->f);
    pass(r, 1);
  }
  return heard;
}

static void test_settings_live_with_the_status(void) {
  rig r;
  sg_device_settings s;
  /* Read with the status, and given to the board. */
  rig_reading(&r, with(CALM, LOW_SET));
  s = sg_flow_settings(&r.f, r.t.now_s);
  CHECK_INT(s.sound, SG_LOUDNESS_LOW);
  CHECK_INT(s.quiet, 0);
  CHECK_INT(s.screen_off_s, 600);
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_LOW);
  /* An answer without the field means the defaults. */
  read_now(&r, CALM);
  CHECK(settings_default(&r));
  read_now(&r, with(CALM, QUIET_SET));
  CHECK_INT(sg_flow_settings(&r.f, r.t.now_s).quiet, 1);
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_OFF);
  /* A field not of its shape is the defaults too, not the settings held before. */
  read_now(&r, with(CALM, ",\"settings\":{\"sound\":\"low\",\"quiet\":true}"));
  CHECK(settings_default(&r));

  /* They go when the status is older than its 60 seconds, without a step in between. */
  rig_reading(&r, with(CALM, QUIET_SET));
  r.t.now_s += SG_STATUS_STALE_S - 1;
  CHECK_INT(sg_flow_settings(&r.f, r.t.now_s).quiet, 1);
  r.t.now_s += 1;
  CHECK(settings_default(&r));
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_OFFLINE);
  CHECK(settings_default(&r));

  /* After a refusal. */
  rig_reading(&r, with(CALM, QUIET_SET));
  refuse(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_REFUSED);
  CHECK(settings_default(&r));
  /* After "pair again". */
  CHECK_INT(press(&r, SG_IN_PRIMARY), SG_JOB_ERASE_PAIRING);
  done_ok(&r, SG_JOB_ERASE_PAIRING, 1);
  CHECK(settings_default(&r));

  /* After a newer version. */
  rig_reading(&r, with(CALM, QUIET_SET));
  read_now(&r, V2);
  CHECK_INT(view(&r).screen, SG_SCREEN_UPDATE_NEEDED);
  CHECK(settings_default(&r));

  /* After a reset. */
  rig_reading(&r, with(CALM, QUIET_SET));
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 1);
  CHECK(settings_default(&r));

  /* After a restart: nothing of them is stored, so a new flow has the defaults until it reads a status. */
  rig_init(&r, NULL, ID, ID, 1);
  step(&r);
  CHECK(settings_default(&r));

  /* Before the company is confirmed they are ignored, and the name is all that is kept of the answer. */
  rig_init(&r, NULL, ID, NULL, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, with(CRIT, QUIET_SET));
  step(&r);
  CHECK_INT(view(&r).screen, SG_SCREEN_CONFIRM);
  CHECK(settings_default(&r));
  CHECK_INT(r.f.status.body.settings.quiet, 0);
  /* Confirmed: the next answer's settings hold, and decide its sound. */
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_STORE_CONFIRMED);
  done_ok(&r, SG_JOB_STORE_CONFIRMED, 1);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, with(CRIT, QUIET_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(sg_flow_settings(&r.f, r.t.now_s).quiet, 1);

  /* Equal revisions with other settings are the same screen: only the settings move. */
  rig_reading(&r, CALM);
  read_now(&r, with(CALM, LOW_SET));
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
  CHECK_STR(view(&r).status->revision, "0000000000000001");
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_LOW);
}

static void test_sound_gate(void) {
  rig r;
  sg_flow_view v;
  uint32_t alerts;
  /* Sound is on exactly when quiet is false and sound is not off; the level is given as it is. */
  rig_reading(&r, with(CALM, ",\"settings\":{\"sound\":\"high\",\"quiet\":false,\"screenOff\":0}"));
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_HIGH);
  read_now(&r, with(CALM, ",\"settings\":{\"sound\":\"high\",\"quiet\":true,\"screenOff\":0}"));
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_OFF);
  read_now(&r, with(CALM, OFF_SET));
  CHECK_INT(sg_flow_sound(&r.f, r.t.now_s), SG_LOUDNESS_OFF);

  /* An answer that turns critical while sound is off makes no sound. Only the sound is held back: the frame flashes,
   * the alert counts and the status screen is new as ever. */
  rig_reading(&r, CALM);
  alerts = view(&r).alerts;
  read_now(&r, with(CRIT, OFF_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  r.t.mono_ms = 0;
  v = view(&r);
  CHECK_INT(v.flash_on, 1);
  CHECK_INT(v.alerts, alerts + 1u);
  /* A count that grows while quiet sounds neither. */
  read_now(&r, with(CRIT_THREE, QUIET_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(view(&r).alerts, alerts + 2u);
  /* Recovery under the quiet time is silent too. */
  read_now(&r, with(CALM, QUIET_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);

  /* One that turns critical and turns sound on makes the sound: the settings apply before the sound. */
  rig_reading(&r, with(CALM, QUIET_SET));
  read_now(&r, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_CRITICAL);
  /* One that turns critical and turns sound off makes none. */
  rig_reading(&r, CALM);
  read_now(&r, with(CRIT, QUIET_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);

  /* A sound raised while sound was on and not yet taken when an answer turns it off is not made, then or later. */
  rig_reading(&r, CALM);
  read_now(&r, CRIT);
  read_now(&r, with(CRIT, OFF_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  read_now(&r, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);

  /* Nor when sound is off for one answer only and on again at the next, the board having taken nothing between. */
  rig_reading(&r, CALM);
  read_now(&r, CRIT);
  read_now(&r, with(CRIT, QUIET_SET));
  read_now(&r, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);

  /* Nor one that fell while sound was off, when an answer turns it on before the board takes its sounds. */
  rig_reading(&r, CALM);
  read_now(&r, with(CRIT, OFF_SET));
  read_now(&r, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);

  /* The stop sound of 8.4 is held back under the quiet time too. */
  rig_reading(&r, with(CALM, QUIET_SET));
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 0);
  CHECK_INT(view(&r).screen, SG_SCREEN_HALT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  /* And made without settings. */
  rig_reading(&r, CALM);
  press(&r, SG_IN_HOLD);
  CHECK_INT(press(&r, SG_IN_SECONDARY), SG_JOB_WIPE_ALL);
  done_ok(&r, SG_JOB_WIPE_ALL, 0);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_ERROR);
}

static void test_reminders_run_while_muted(void) {
  rig r;
  const char *crit_off = with(CRIT, OFF_SET);
  /* Critical at T0 with sound off: no sound, and the reminder clock starts as ever. */
  rig_reading(&r, crit_off);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(held_for(&r, crit_off, 300), 0);
  /* Sound comes back at T0 + 300, the count as it was: nothing at once; the first sound is the next reminder, at
   * T0 + 600, not one held back and not one 10 minutes from now. */
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 300), 0); /* T0 + 300 to T0 + 599 */
  CHECK_INT(held_for(&r, CRIT, 1), SG_FLOW_TONE_REMINDER);       /* T0 + 600 */
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 1), 0);
  CHECK_INT(held_for(&r, CRIT, 1), SG_FLOW_TONE_REMINDER);       /* T0 + 1200 */

  /* A reminder that fell while sound was off is dropped, not made when sound comes back. */
  rig_reading(&r, crit_off);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, crit_off, SG_STATUS_REMINDER_S + 100), 0);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 100), 0); /* T0 + 700 to T0 + 1199 */
  CHECK_INT(held_for(&r, CRIT, 1), SG_FLOW_TONE_REMINDER);       /* T0 + 1200 */

  /* A reminder that falls due while a request is out: muted from T0, a request starts at T0 + 599 and its answer,
   * read at T0 + 602, turns sound on. The reminder of T0 + 600 fell while sound was off: it is held back, never made
   * later, and the first sound is the next reminder, at T0 + 1200 (the clock counts from when a reminder fell due). */
  rig_reading(&r, crit_off);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, crit_off, SG_STATUS_REMINDER_S - 1), 0);
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  pass(&r, 3);
  status_answer(&r, 200, CRIT);
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 2), 0); /* T0 + 602 to T0 + 1199 */
  CHECK_INT(held_for(&r, CRIT, 1), SG_FLOW_TONE_REMINDER);   /* T0 + 1200 */

  /* The mirror: sound on from T0, the reminder of T0 + 600 falls due while a request is out, and the answer read at
   * T0 + 602 turns the quiet time on. Ruling: the reminder was not made before the answer was read, and the settings
   * of an answer apply before what follows it; from that answer on they say no sound at all (7.8). So it is not
   * played, now or when sound comes back; the clock runs on and the next sound is the reminder at T0 + 1200. */
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 1), 0);
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 3);
  status_answer(&r, 200, with(CRIT, QUIET_SET));
  CHECK_INT(sg_flow_take_tones(&r.f), 0);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 2), 0);
  CHECK_INT(held_for(&r, CRIT, 1), SG_FLOW_TONE_REMINDER);

  /* Sound on, the reminder of T0 + 600 due while a request is out, and the answer read at T0 + 602 says calm: the
   * recovery sounds, and no critical reminder after it. */
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 1), 0);
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 3);
  status_answer(&r, 200, CALM);
  CHECK_INT(held_for(&r, CALM, SG_STATUS_REMINDER_S + 10), SG_FLOW_TONE_RECOVERED);
  /* The same answer `unknown`: no sound at all, neither recovery nor reminder. */
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S - 1), 0);
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 3);
  status_answer(&r, 200, STALE);
  CHECK_INT(held_for(&r, STALE, SG_STATUS_REMINDER_S + 10), 0);
  /* Muted before, and the answer says calm: the held-back reminder stays held back; the recovery sounds. */
  rig_reading(&r, crit_off);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, crit_off, SG_STATUS_REMINDER_S - 1), 0);
  r.f.status.next_at = r.t.now_s;
  CHECK_INT(step(&r), SG_JOB_STATUS);
  pass(&r, 3);
  status_answer(&r, 200, CALM);
  CHECK_INT(held_for(&r, CALM, SG_STATUS_REMINDER_S + 10), SG_FLOW_TONE_RECOVERED);

  /* A count that grows while sound is on sounds at once, before the next reminder. */
  rig_reading(&r, crit_off);
  sg_flow_take_tones(&r.f);
  CHECK_INT(held_for(&r, crit_off, 100), 0);
  CHECK_INT(held_for(&r, CRIT, 100), 0);
  CHECK_INT(held_for(&r, CRIT_THREE, 16), SG_FLOW_TONE_CRITICAL);

  /* Reminders a touch silenced stay silent when sound comes back. */
  rig_reading(&r, CRIT);
  sg_flow_take_tones(&r.f);
  CHECK_INT(press(&r, SG_IN_TAP), SG_JOB_NONE);
  CHECK_INT(held_for(&r, crit_off, 100), 0);
  CHECK_INT(held_for(&r, CRIT, SG_STATUS_REMINDER_S * 2), 0);
}

void test_flow(void) {
  test_unpaired_without_network();
  test_code_is_stored_first();
  test_code_that_cannot_be_stored_halts();
  test_broken_generator_halts();
  test_pairing_view_counts_down();
  test_paired_stores_device_id_then_erases_code();
  test_device_id_that_cannot_be_stored_halts();
  test_old_confirmation_that_cannot_be_erased_halts();
  test_one_job_at_a_time();
  test_clock_wait_backs_off();
  test_paired_device_has_no_network_screen();
  test_unconfirmed_shows_only_the_name();
  test_confirm_is_stored_before_it_counts();
  test_confirm_needs_the_name_on_the_screen();
  test_confirmation_stored_after_the_name_went();
  test_confirmation_for_another_device_is_asked_again();
  test_status_goes_stale_while_a_request_is_out();
  test_correct_is_about_the_name_that_was_shown();
  test_name_goes_stale_too();
  test_nothing_of_the_company_is_kept_once_stale();
  test_a_press_before_the_screen_is_not_an_answer();
  test_stale_confirmation_in_storage_is_not_carried_to_a_new_pairing();
  test_offline_reasons();
  test_first_401_waits_for_the_clock();
  test_update_needed();
  test_not_my_company_asks_before_erasing();
  test_cancel_takes_back_an_erase_that_is_still_waiting();
  test_a_waiting_confirmation_is_dropped_when_its_screen_goes();
  test_a_confirmation_left_in_storage_does_not_survive_a_new_pairing_and_a_restart();
  test_a_hold_takes_back_what_was_waiting();
  test_shown_until_for_a_board_that_waits();
  test_a_result_without_a_result();
  test_items_turn_within_their_count();
  test_nothing_is_kept_behind_a_stop();
  test_a_waiting_correct_never_confirms_another_name();
  test_a_correct_whose_screen_went_and_came_back_is_not_done();
  test_no_name_is_left_behind_a_finished_flow();
  test_shown_until_is_about_what_was_drawn();
  test_wipe_that_failed_halts();
  test_hold_opens_reset_only_when_the_board_says_so();
  test_a_board_with_its_own_menu_asks_for_the_reset_question();
  test_setup_drops_the_reset_question();
  test_a_critical_alert_closes_the_reset_question();
  test_a_critical_alert_behind_a_cover_still_closes_the_reset_question();
  test_a_failed_read_does_not_close_the_reset_question();
  test_a_tap_before_the_screen_is_presented_answers_nothing();
  test_a_hold_begun_on_a_closed_reset_question_answers_nothing();
  test_a_hold_in_the_turn_the_alert_closes_the_question_answers_nothing();
  test_the_reset_question_remembers_what_was_on_the_glass();
  test_only_what_reached_the_glass_counts();
  test_cancel_is_taken_in_the_turn_an_alert_grows_behind_the_question();
  test_cancel_always_takes_a_waiting_erase_back();
  test_a_screen_new_again_drops_what_was_waiting();
  test_a_smaller_alert_does_not_take_a_hold_away();
  test_committing_buttons_wait_for_a_look();
  test_status_returned_is_presented_with_its_frame();
  test_guard_counts_from_the_glass();
  test_status_keeps_being_read_behind_the_reset_question();
  test_cancel_after_refusal_shows_refused();
  test_refused_pairs_again_by_hand();
  test_cover_drops_a_waiting_pair_again_and_correct();
  test_erase_pairing_that_failed_halts();
  test_tones_flash_and_turns();
  test_reminder_and_mute();
  test_settings_live_with_the_status();
  test_sound_gate();
  test_reminders_run_while_muted();
  test_erased_means_nothing_is_left();
  test_only_a_tap_silences();
  test_clock_wait_on_a_paired_device();
  test_a_failed_job_is_not_read();
  test_item_turns();
  test_pair_again_waiting_is_dropped_when_the_hub_answers();
  test_screens_between_the_steps();
  test_buttons_per_screen();
  test_random_campaign();
  test_views_setup();
  test_views_keep_off_the_status_reads();
  test_views_only_while_the_status_screen_stands();
  test_views_back_off();
  test_views_hold_time();
  test_views_401_and_newer();
  test_views_out_when_the_conditions_end();
  test_views_dropped_with_the_company();
  test_views_dropped_when_names_turn_off();
  test_views_after_the_conditions_return();
  test_a_status_read_due_during_views_comes_on_the_first_step_after();
  test_status_path_unchanged_by_views();
  test_two_discarded_requests();
  test_views_while_covered();
  test_hub_shown_until();
  test_waits_outlive_a_cover_toggled_every_second();
  test_a_new_language_ends_the_pace_only();
}
