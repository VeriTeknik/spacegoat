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
#define CALM HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL
#define PENDING HEAD "\"level\":\"decision_pending\",\"label\":\"decisions_pending\",\"count\":1,\"revision\":\"0000000000000004\",\"items\":[]}" TAIL
#define STALE HEAD "\"level\":\"unknown\",\"label\":\"monitoring_stale\",\"count\":0,\"revision\":\"0000000000000005\",\"items\":[]}" TAIL
#define ITEM "{\"kind\":\"vps\",\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"}"
#define CRIT HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c2\",\"items\":[" ITEM "]}" TAIL
#define OTHER_CALM "{\"v\":1,\"company\":{\"name\":\"Other Ltd\"},\"headline\":{" "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL
#define CRIT_NONE HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c3\",\"items\":[]}" TAIL
#define CRIT_TWO HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":2,\"revision\":\"00000000000000c4\",\"items\":[" ITEM "," ITEM "]}" TAIL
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
static sg_job press(rig *r, sg_input input) {
  sg_job job;
  r->t.input = input;
  job = sg_flow_step(&r->f, &r->t);
  r->t.input = SG_IN_NONE;
  view(r);
  return job;
}
/* The input arrives before the board drew again. */
static sg_job press_undrawn(rig *r, sg_input input) {
  sg_job job;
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
static sg_flow_view view(rig *r) {
  sg_flow_view v;
  sg_flow_view_get(&r->f, &r->t, &v);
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

static void test_status_keeps_being_read_behind_the_reset_question(void) {
  rig r;
  rig_reading(&r, CALM);
  press(&r, SG_IN_HOLD);
  pass(&r, 15);
  CHECK_INT(step(&r), SG_JOB_STATUS);
  status_answer(&r, 200, CRIT);
  CHECK_INT(view(&r).screen, SG_SCREEN_RESET_CONFIRM);
  CHECK_INT(sg_flow_take_tones(&r.f), SG_FLOW_TONE_CRITICAL);
  press(&r, SG_IN_PRIMARY);
  CHECK_INT(view(&r).screen, SG_SCREEN_STATUS);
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
static void test_random_campaign(void) {
  static const char *const bodies[] = {CALM, PENDING, STALE, CRIT, OTHER_CALM, V2, "{", ""};
  static const int codes[] = {200, 200, 200, 200, 401, 404, 429, 503, 500};
  rig r;
  unsigned long i;
  unsigned violations = 0, walks = 0, statuses = 0, confirms = 0, wipes = 0, halts = 0;
  sg_job out = SG_JOB_NONE;
  int confirmed_once = 0, had_want_wipe = 0;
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
          !r.f.want_wipe) violations++;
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
  test_status_keeps_being_read_behind_the_reset_question();
  test_cancel_after_refusal_shows_refused();
  test_refused_pairs_again_by_hand();
  test_erase_pairing_that_failed_halts();
  test_tones_flash_and_turns();
  test_reminder_and_mute();
  test_erased_means_nothing_is_left();
  test_only_a_tap_silences();
  test_clock_wait_on_a_paired_device();
  test_a_failed_job_is_not_read();
  test_item_turns();
  test_pair_again_waiting_is_dropped_when_the_hub_answers();
  test_screens_between_the_steps();
  test_buttons_per_screen();
  test_random_campaign();
}
