/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"
#include "vectors.h"

#define KEY "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"
#define ID "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9"

static sg_enroll_reply http(int status, const char *body) {
  sg_enroll_reply r;
  r.transport = SG_TRANSPORT_OK;
  r.http_status = status;
  r.body = body;
  r.body_len = body ? strlen(body) : 0;
  return r;
}
static sg_enroll_reply failed(sg_transport t) {
  sg_enroll_reply r = {0};
  r.transport = t;
  return r;
}
static sg_enroll pending_at(uint64_t now) {
  sg_enroll e;
  sg_enroll_reply r = http(202, "{\"status\":\"pending\",\"expiresAt\":\"2026-12-01T10:15:00.000Z\"}");
  sg_enroll_init(&e, "ACDEFGHJ", NULL);
  CHECK_INT(sg_enroll_on_reply(&e, &r, now, 0), SG_ENROLL_KEEP);
  return e;
}

static void test_body(void) {
  char out[128], hex[257];
  size_t n = sg_enroll_body(KEY, "ACDEFGHJ", out, sizeof out);
  CHECK_INT(n, strlen(out));
  sg_hex(hex, (const uint8_t *)out, n);
  /* Byte for byte the body the hub service's vector signs: "code" first, no spaces. */
  CHECK_STR(hex, SG_REQUEST_VECTORS[1].body_hex);
  CHECK_INT(sg_enroll_body(KEY, "acdefghj", out, sizeof out), 0);
  CHECK_INT(sg_enroll_body("ed25519:a\"b", "ACDEFGHJ", out, sizeof out), 0);
  CHECK_INT(sg_enroll_body("rsa:abc", "ACDEFGHJ", out, sizeof out), 0);
  CHECK_INT(sg_enroll_body(KEY, "ACDEFGHJ", out, 20), 0);
}

static void test_start(void) {
  sg_enroll e;
  sg_enroll_init(&e, NULL, NULL);
  CHECK_INT(sg_enroll_next(&e, 0, 1), SG_ENROLL_NEED_CODE);
  sg_enroll_init(&e, "not-a-code", NULL);
  CHECK_INT(sg_enroll_next(&e, 0, 1), SG_ENROLL_NEED_CODE);
  CHECK_INT(sg_enroll_set_code(&e, "acdefghj"), -1);
  CHECK_INT(sg_enroll_set_code(&e, "ACDEFGHJ"), 0);
  CHECK_STR(e.code, "ACDEFGHJ");
  /* No signed request before the clock is known: a wrong timestamp is refused like a wrong key. */
  CHECK_INT(sg_enroll_next(&e, 0, 0), SG_ENROLL_NEED_CLOCK);
  CHECK_INT(e.view, SG_VIEW_NO_CLOCK);
  CHECK_INT(sg_enroll_next(&e, 0, 1), SG_ENROLL_POLL);

  /* A stored device id is the end state; a malformed one is not trusted. */
  sg_enroll_init(&e, "ACDEFGHJ", ID);
  CHECK_INT(sg_enroll_next(&e, 0, 0), SG_ENROLL_DONE);
  CHECK_INT(e.view, SG_VIEW_PAIRED);
  CHECK_STR(e.device_id, ID);
  sg_enroll_init(&e, "ACDEFGHJ", "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0fZ");
  CHECK_INT(sg_enroll_next(&e, 0, 1), SG_ENROLL_POLL);
  CHECK_STR(e.device_id, "");
}

static void test_pending(void) {
  sg_enroll e = pending_at(100);
  CHECK_INT(e.view, SG_VIEW_PAIRING);
  CHECK_INT(e.expires_unix, 1796120100); /* 2026-12-01T10:15:00Z */
  CHECK_INT(sg_enroll_next(&e, 109, 1), SG_ENROLL_WAIT);
  CHECK_INT(sg_enroll_next(&e, 110, 1), SG_ENROLL_POLL);
  CHECK_STR(e.code, "ACDEFGHJ");
  {
    /* An expiry that cannot be read is not a reason to stop: the view just has no countdown. */
    sg_enroll_reply r = http(202, "{\"status\":\"pending\",\"expiresAt\":\"soon\"}");
    CHECK_INT(sg_enroll_on_reply(&e, &r, 110, 0), SG_ENROLL_KEEP);
    CHECK_INT(e.view, SG_VIEW_PAIRING);
    CHECK_INT(e.expires_unix, 0);
  }
}

static void test_enrolled(void) {
  sg_enroll e = pending_at(100);
  sg_enroll_reply r = http(200, "{ \"status\" : \"enrolled\", \"deviceId\" : \"" ID "\" }");
  CHECK_INT(sg_enroll_on_reply(&e, &r, 110, 0), SG_ENROLL_PAIRED);
  CHECK_STR(e.device_id, ID);
  CHECK_STR(e.code, ""); /* the code is spent */
  CHECK_INT(e.view, SG_VIEW_PAIRED);
  CHECK_INT(sg_enroll_next(&e, 111, 1), SG_ENROLL_DONE);

  {
    const char *bad[] = {
      "{\"status\":\"enrolled\"}",
      "{\"status\":\"enrolled\",\"deviceId\":\"0f1e2d3c\"}",
      "{\"status\":\"enrolled\",\"deviceId\":\"0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9x\"}",
      "{\"status\":\"enrolled\",\"deviceId\":\"0F1E2D3C-4B5A-4978-8695-A4B3C2D1E0F9\"}",
      "{\"status\":\"pending\",\"deviceId\":\"" ID "\"}",
      "{\"status\":\"enrolled\",\"deviceId\":{\"id\":\"" ID "\"}}",
      "{\"note\":\"\\\"status\\\":\\\"enrolled\\\",\\\"deviceId\\\":\\\"" ID "\\\"\"}",
      "[\"enrolled\"]", "", "{", "not json",
    };
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
      sg_enroll p = pending_at(100);
      sg_enroll_reply b = http(200, bad[i]);
      CHECK_INT(sg_enroll_on_reply(&p, &b, 110, 0), SG_ENROLL_KEEP);
      CHECK_STR(p.device_id, "");
      CHECK_INT(p.view, SG_VIEW_UNEXPECTED);
      CHECK_STR(p.code, "ACDEFGHJ");
    }
  }
}

static void test_conflict(void) {
  sg_enroll e = pending_at(100);
  sg_enroll_reply r = http(409, "{\"error\":\"new_code_required\"}");
  CHECK_INT(sg_enroll_on_reply(&e, &r, 110, 0), SG_ENROLL_NEW_CODE);
  CHECK_STR(e.code, "");
  CHECK_INT(sg_enroll_next(&e, 110, 1), SG_ENROLL_NEED_CODE);
  CHECK_INT(sg_enroll_set_code(&e, "KLMNPQRT"), 0);
  CHECK_INT(sg_enroll_next(&e, 110, 1), SG_ENROLL_POLL); /* the new code is tried at once */
  /* A second refusal in a row waits: every new code spends the network's start budget at the hub. */
  CHECK_INT(sg_enroll_on_reply(&e, &r, 111, 0), SG_ENROLL_NEW_CODE);
  CHECK_INT(sg_enroll_set_code(&e, "UVWXY346"), 0);
  CHECK_INT(sg_enroll_next(&e, 111, 1), SG_ENROLL_WAIT);
  CHECK_INT(sg_enroll_next(&e, 121, 1), SG_ENROLL_POLL);
  {
    /* A 409 that says something else does not cost the code. */
    sg_enroll p = pending_at(100);
    sg_enroll_reply other = http(409, "{\"error\":\"conflict\"}");
    CHECK_INT(sg_enroll_on_reply(&p, &other, 110, 0), SG_ENROLL_KEEP);
    CHECK_STR(p.code, "ACDEFGHJ");
    CHECK_INT(p.view, SG_VIEW_UNEXPECTED);
  }
}

static void test_backoff(void) {
  sg_enroll e = pending_at(0);
  sg_enroll_reply busy = http(503, "{\"error\":\"unavailable\"}");
  static const uint32_t steps[] = {10, 20, 40, 80, 160, 300, 300};
  uint64_t now = 10;
  size_t i;
  for (i = 0; i < sizeof steps / sizeof steps[0]; i++) {
    CHECK_INT(sg_enroll_on_reply(&e, &busy, now, 0), SG_ENROLL_KEEP);
    CHECK_INT(e.view, SG_VIEW_BUSY);
    CHECK_INT(sg_enroll_next(&e, now + steps[i] - 1, 1), SG_ENROLL_WAIT);
    CHECK_INT(sg_enroll_next(&e, now + steps[i], 1), SG_ENROLL_POLL);
    now += steps[i];
  }
  CHECK_STR(e.code, "ACDEFGHJ");
  {
    /* Jitter only ever adds, and at most a quarter of the step. */
    sg_enroll j = pending_at(0);
    CHECK_INT(sg_enroll_on_reply(&j, &busy, 10, 0xffffffffu), SG_ENROLL_KEEP);
    CHECK_INT(sg_enroll_next(&j, 10 + 9, 1), SG_ENROLL_WAIT);
    CHECK_INT(sg_enroll_next(&j, 10 + 10 + 2, 1), SG_ENROLL_POLL);
  }
  {
    /* An answer resets the step. */
    sg_enroll_reply ok = http(202, "{\"status\":\"pending\",\"expiresAt\":\"2026-12-01T10:15:00.000Z\"}");
    CHECK_INT(sg_enroll_on_reply(&e, &ok, now, 0), SG_ENROLL_KEEP);
    CHECK_INT(sg_enroll_on_reply(&e, &busy, now + 10, 0), SG_ENROLL_KEEP);
    CHECK_INT(sg_enroll_next(&e, now + 20, 1), SG_ENROLL_POLL);
  }
  {
    struct { sg_enroll_reply reply; sg_enroll_view view; } cases[] = {
      {http(404, "<html>not found</html>"), SG_VIEW_NOT_OPEN},
      {http(429, "{\"error\":\"rate_limited\"}"), SG_VIEW_BUSY},
      {http(413, ""), SG_VIEW_UNEXPECTED},
      {http(500, NULL), SG_VIEW_UNEXPECTED},
      {http(302, ""), SG_VIEW_UNEXPECTED},
      {http(202, "{\"status\":\"enrolled\"}"), SG_VIEW_UNEXPECTED},
      {failed(SG_TRANSPORT_NETWORK), SG_VIEW_UNREACHABLE},
      {failed(SG_TRANSPORT_TLS), SG_VIEW_TLS},
    };
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
      sg_enroll p = pending_at(0);
      CHECK_INT(sg_enroll_on_reply(&p, &cases[i].reply, 10, 0), SG_ENROLL_KEEP);
      CHECK_INT(p.view, cases[i].view);
      CHECK_STR(p.code, "ACDEFGHJ");
      CHECK_INT(sg_enroll_next(&p, 19, 1), SG_ENROLL_WAIT);
      CHECK_INT(sg_enroll_next(&p, 20, 1), SG_ENROLL_POLL);
    }
  }
  {
    /* A body longer than the core reads is not parsed, whatever it starts with. */
    char big[SG_ENROLL_BODY_MAX + 64];
    sg_enroll p = pending_at(0);
    sg_enroll_reply r;
    memset(big, ' ', sizeof big);
    memcpy(big, "{\"status\":\"enrolled\",\"deviceId\":\"" ID "\"}", 33 + 36 + 2);
    r.transport = SG_TRANSPORT_OK; r.http_status = 200; r.body = big; r.body_len = sizeof big;
    CHECK_INT(sg_enroll_on_reply(&p, &r, 10, 0), SG_ENROLL_KEEP);
    CHECK_INT(p.view, SG_VIEW_UNEXPECTED);
  }
}

static void test_unauthorized(void) {
  sg_enroll e = pending_at(0);
  sg_enroll_reply no = http(401, "{\"error\":\"unauthorized\"}");
  /* The first refusal may be the clock: sync it again and try once, at once. */
  CHECK_INT(sg_enroll_on_reply(&e, &no, 10, 0), SG_ENROLL_KEEP);
  CHECK_INT(sg_enroll_next(&e, 10, 1), SG_ENROLL_NEED_CLOCK);
  CHECK_INT(sg_enroll_next(&e, 11, 1), SG_ENROLL_NEED_CLOCK); /* until the board says it has synced */
  sg_enroll_clock_synced(&e);
  CHECK_INT(sg_enroll_next(&e, 12, 1), SG_ENROLL_POLL);
  /* The second in a row is a refusal: say so and slow down. The hub does not tell why, and the core does not guess. */
  CHECK_INT(sg_enroll_on_reply(&e, &no, 12, 0), SG_ENROLL_KEEP);
  CHECK_INT(e.view, SG_VIEW_REFUSED);
  CHECK_STR(e.code, "ACDEFGHJ");
  CHECK_INT(sg_enroll_next(&e, 12 + 299, 1), SG_ENROLL_WAIT);
  CHECK_INT(sg_enroll_next(&e, 12 + 300, 1), SG_ENROLL_POLL);
  CHECK_INT(sg_enroll_on_reply(&e, &no, 312, 0), SG_ENROLL_KEEP);
  CHECK_INT(sg_enroll_next(&e, 312, 1), SG_ENROLL_WAIT); /* no resync loop */
  {
    /* An accepted request in between starts the count again. */
    sg_enroll p = pending_at(0);
    sg_enroll_reply ok = http(202, "{\"status\":\"pending\",\"expiresAt\":\"2026-12-01T10:15:00.000Z\"}");
    CHECK_INT(sg_enroll_on_reply(&p, &no, 10, 0), SG_ENROLL_KEEP);
    sg_enroll_clock_synced(&p);
    CHECK_INT(sg_enroll_on_reply(&p, &ok, 11, 0), SG_ENROLL_KEEP);
    CHECK_INT(sg_enroll_on_reply(&p, &no, 21, 0), SG_ENROLL_KEEP);
    CHECK_INT(sg_enroll_next(&p, 21, 1), SG_ENROLL_NEED_CLOCK);
  }
}

static void test_iso(void) {
  CHECK_INT(sg_parse_utc("1970-01-01T00:00:00Z"), 0);
  CHECK_INT(sg_parse_utc("2026-12-01T10:15:00.000Z"), 1796120100);
  CHECK_INT(sg_parse_utc("2028-02-29T23:59:59.999Z"), 1835481599);
  CHECK_INT(sg_parse_utc("2026-12-01T10:15:00+03:00"), 0);
  CHECK_INT(sg_parse_utc("2026-13-01T10:15:00Z"), 0);
  CHECK_INT(sg_parse_utc("2026-02-30T10:15:00Z"), 0);
  CHECK_INT(sg_parse_utc("2026-12-01 10:15:00Z"), 0);
  CHECK_INT(sg_parse_utc(""), 0);
}

void test_enroll(void) {
  test_body();
  test_start();
  test_pending();
  test_enrolled();
  test_conflict();
  test_backoff();
  test_unauthorized();
  test_iso();
}
