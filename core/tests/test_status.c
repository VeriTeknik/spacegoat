/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

#define HEAD "{\"v\":1,\"company\":{\"name\":\"Acme\"},\"headline\":{"
#define TAIL ",\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0},\"fresh\":true,\"showNames\":true," \
             "\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":"
#define CALM HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]}" TAIL "15}"
#define PENDING HEAD "\"level\":\"decision_pending\",\"label\":\"decisions_pending\",\"count\":1,\"revision\":\"0000000000000004\",\"items\":[]}" TAIL "15}"
#define STALE HEAD "\"level\":\"unknown\",\"label\":\"monitoring_stale\",\"count\":0,\"revision\":\"0000000000000005\",\"items\":[]}" TAIL "15}"
#define ITEM "{\"kind\":\"vps\",\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"}"

static char crit_buf[1024];
static const char *crit(unsigned count) {
  snprintf(crit_buf, sizeof crit_buf, HEAD "\"level\":\"critical\",\"label\":\"unreachable\",\"count\":%u,"
           "\"revision\":\"00000000000000c%u\",\"items\":[" ITEM "]}" TAIL "15}", count, count % 10u);
  return crit_buf;
}
static char poll_buf[1024];
static const char *calm_poll(const char *seconds) {
  snprintf(poll_buf, sizeof poll_buf, HEAD "\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,"
           "\"revision\":\"0000000000000001\",\"items\":[]}" TAIL "%s}", seconds);
  return poll_buf;
}

static sg_status_reply http(int status, const char *body) {
  sg_status_reply r = {0};
  r.transport = SG_TRANSPORT_OK;
  r.http_status = status;
  r.body = body;
  r.body_len = body ? strlen(body) : 0;
  return r;
}
static sg_status_reply failed(sg_transport t) {
  sg_status_reply r = {0};
  r.transport = t;
  return r;
}
static unsigned reply(sg_status *s, int status, const char *body, uint64_t now) {
  sg_status_reply r = http(status, body);
  return sg_status_on_reply(s, &r, now, 0);
}
static int body_is_empty(const sg_status *s) {
  const unsigned char *p = (const unsigned char *)&s->body;
  size_t i;
  for (i = 0; i < sizeof s->body; i++) if (p[i]) return 0;
  return 1;
}

static void test_start(void) {
  sg_status s;
  sg_status_init(&s, 0);
  CHECK_INT(s.view, SG_SVIEW_CONNECTING);
  CHECK_INT(s.have, 0);
  /* No signed request before the clock is known. */
  CHECK_INT(sg_status_next(&s, 0, 0), SG_STATUS_NEED_CLOCK);
  CHECK_INT(s.view, SG_SVIEW_NO_CLOCK);
  CHECK_INT(sg_status_next(&s, 0, 1), SG_STATUS_POLL);
  CHECK_INT(s.view, SG_SVIEW_CONNECTING);
}

static void test_confirmation(void) {
  sg_status s;
  sg_status_init(&s, 0);
  /* Until the person confirms the company on the device, an answer shows its name and nothing else happens:
   * a critical headline makes no sound and no reminder. */
  CHECK_INT(reply(&s, 200, crit(2), 100), 0);
  CHECK_INT(s.view, SG_SVIEW_CONFIRM);
  CHECK_INT(s.have, 1);
  CHECK_STR(s.body.company, "Acme");
  /* The core does not even keep the rest: there is nothing for a board to draw by mistake. */
  CHECK_INT(s.body.count, 0);
  CHECK_INT(s.body.item_count, 0);
  CHECK_INT(s.body.items[0].name[0], 0);
  CHECK_INT(s.body.revision[0], 0);
  CHECK_INT(s.body.total, 0);
  CHECK_INT(sg_status_reminder_due(&s, 100 + 10 * SG_STATUS_REMINDER_S), 0);
  /* It keeps asking at the hub's pace meanwhile. */
  CHECK_INT(sg_status_next(&s, 114, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 115, 1), SG_STATUS_POLL);
  CHECK_INT(reply(&s, 200, crit(3), 115), 0);
  CHECK_INT(s.view, SG_SVIEW_CONFIRM);

  sg_status_confirm(&s);
  CHECK_INT(s.confirmed, 1);
  /* Confirming shows nothing by itself: the status is asked for again, at once. */
  CHECK_INT(s.view, SG_SVIEW_CONNECTING);
  CHECK_INT(s.have, 0);
  CHECK_INT(sg_status_next(&s, 116, 1), SG_STATUS_POLL);
  /* The first answer after it is the first one that is shown and may alert. */
  CHECK_INT(reply(&s, 200, crit(3), 116), SG_EV_ALERT_CRITICAL);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  CHECK_INT(s.body.count, 3);
  CHECK_STR(s.body.items[0].name, "web-1");

  /* There is nothing to confirm while no name is shown: a refused device stays refused. */
  sg_status_init(&s, 0);
  reply(&s, 401, "", 0);
  sg_status_clock_synced(&s);
  reply(&s, 401, "", 1);
  sg_status_confirm(&s);
  CHECK_INT(s.confirmed, 0);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  CHECK_INT(sg_status_next(&s, 2, 1), SG_STATUS_WAIT);

  /* A device that was confirmed before starts confirmed. */
  sg_status_init(&s, 1);
  CHECK_INT(reply(&s, 200, CALM, 5), 0);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
}

static void test_pace(void) {
  sg_status s;
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 100);
  CHECK_INT(sg_status_next(&s, 114, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 115, 1), SG_STATUS_POLL);
  /* The hub's pace is followed within bounds: never a busy loop, never a device that sleeps for a day. */
  reply(&s, 200, calm_poll("0"), 200);
  CHECK_INT(sg_status_next(&s, 200 + SG_STATUS_POLL_MIN_S - 1, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 200 + SG_STATUS_POLL_MIN_S, 1), SG_STATUS_POLL);
  reply(&s, 200, calm_poll("86400"), 300);
  CHECK_INT(sg_status_next(&s, 300 + SG_STATUS_POLL_MAX_S - 1, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 300 + SG_STATUS_POLL_MAX_S, 1), SG_STATUS_POLL);
  /* The slowest pace still asks twice before the data would go stale: a hub cannot make a device that it
   * answers show "cannot be read". */
  CHECK(2 * SG_STATUS_POLL_MAX_S <= SG_STATUS_STALE_S);
  CHECK_INT(s.have, 1);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
}

static void test_back_off(void) {
  sg_status s;
  sg_status_reply r;
  uint64_t now = 1000;
  uint32_t want = 10;
  int i;
  sg_status_init(&s, 1);
  for (i = 0; i < 8; i++) {
    CHECK_INT(reply(&s, 503, "{\"error\":\"unavailable\"}", now), 0);
    CHECK_INT(s.view, SG_SVIEW_BUSY);
    CHECK_INT(sg_status_next(&s, now + want - 1, 1), SG_STATUS_WAIT);
    CHECK_INT(sg_status_next(&s, now + want, 1), SG_STATUS_POLL);
    now += want;
    want = want * 2 > 300 ? 300 : want * 2;
  }
  /* Jitter only lengthens a wait, by at most a quarter. */
  sg_status_init(&s, 1);
  r = http(503, "");
  sg_status_on_reply(&s, &r, 0, 2);
  CHECK_INT(sg_status_next(&s, 11, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 12, 1), SG_STATUS_POLL);
  sg_status_init(&s, 1);
  sg_status_on_reply(&s, &r, 0, 0xfffffffeu);
  CHECK_INT(sg_status_next(&s, 13, 1), SG_STATUS_POLL);

  /* The first answer that is read forgives the back-off. */
  sg_status_init(&s, 1);
  reply(&s, 503, "", 0);
  reply(&s, 503, "", 10);
  reply(&s, 200, CALM, 30);
  reply(&s, 503, "", 45);
  CHECK_INT(sg_status_next(&s, 54, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 55, 1), SG_STATUS_POLL);

  /* What each failure looks like once there is nothing to show. */
  sg_status_init(&s, 1);
  reply(&s, 404, "{\"error\":\"not_found\"}", 0);
  CHECK_INT(s.view, SG_SVIEW_NOT_OPEN);
  reply(&s, 429, "{\"error\":\"rate_limited\"}", 0);
  CHECK_INT(s.view, SG_SVIEW_BUSY);
  reply(&s, 500, "oops", 0);
  CHECK_INT(s.view, SG_SVIEW_UNEXPECTED);
  reply(&s, 302, "", 0);
  CHECK_INT(s.view, SG_SVIEW_UNEXPECTED);
  r = failed(SG_TRANSPORT_NETWORK);
  sg_status_on_reply(&s, &r, 0, 0);
  CHECK_INT(s.view, SG_SVIEW_UNREACHABLE);
  r = failed(SG_TRANSPORT_TLS);
  sg_status_on_reply(&s, &r, 0, 0);
  CHECK_INT(s.view, SG_SVIEW_TLS);

  /* A 200 that is not a status body is a failure like any other: nothing of it is used. */
  sg_status_init(&s, 1);
  CHECK_INT(reply(&s, 200, "{\"v\":1}", 0), 0);
  CHECK_INT(s.view, SG_SVIEW_UNEXPECTED);
  CHECK_INT(s.have, 0);
  CHECK_INT(sg_status_next(&s, 9, 1), SG_STATUS_WAIT);
  r = http(200, CALM);
  r.body_len = SG_STATUS_BODY_MAX + 1; /* longer than the contract allows: not read at all */
  sg_status_on_reply(&s, &r, 20, 0);
  CHECK_INT(s.have, 0);
  r = http(200, NULL);
  sg_status_on_reply(&s, &r, 40, 0);
  CHECK_INT(s.have, 0);
}

static void test_retry_after(void) {
  sg_status s;
  sg_status_reply r = http(429, "{\"error\":\"rate_limited\"}");
  sg_status_init(&s, 1);
  r.retry_after_s = 20;
  sg_status_on_reply(&s, &r, 100, 0);
  CHECK_INT(sg_status_next(&s, 119, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 120, 1), SG_STATUS_POLL);
  /* The hub cannot park the device for longer than its own longest wait. */
  r.retry_after_s = 86400;
  sg_status_on_reply(&s, &r, 200, 0);
  CHECK_INT(sg_status_next(&s, 200 + 299, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 200 + 300, 1), SG_STATUS_POLL);
  /* ... nor make it ask every second. */
  r.retry_after_s = 1;
  sg_status_on_reply(&s, &r, 1000, 0);
  CHECK_INT(sg_status_next(&s, 1000 + SG_STATUS_POLL_MIN_S - 1, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 1000 + SG_STATUS_POLL_MIN_S, 1), SG_STATUS_POLL);
  /* Only a 429 carries it. */
  r = http(503, "");
  r.retry_after_s = 200;
  sg_status_init(&s, 1);
  sg_status_on_reply(&s, &r, 0, 0);
  CHECK_INT(sg_status_next(&s, 10, 1), SG_STATUS_POLL);
}

static void test_stale(void) {
  sg_status s;
  sg_status_reply r = failed(SG_TRANSPORT_NETWORK);
  sg_status_init(&s, 1);
  reply(&s, 200, crit(1), 1000);
  CHECK_INT(sg_status_shown_until(&s), 1000 + SG_STATUS_STALE_S);
  /* One missed request changes nothing on the screen. */
  sg_status_on_reply(&s, &r, 1015, 0);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  CHECK_INT(s.have, 1);
  sg_status_next(&s, 1000 + SG_STATUS_STALE_S - 1, 1);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  CHECK_INT(s.have, 1);
  /* A minute without an answer: what it knew is gone, not shown greyed. */
  sg_status_next(&s, 1000 + SG_STATUS_STALE_S, 1);
  CHECK_INT(s.have, 0);
  CHECK_INT(s.view, SG_SVIEW_UNREACHABLE);
  CHECK(body_is_empty(&s));
  CHECK_INT(sg_status_shown_until(&s), 0);
  /* It says why when it knows. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  r = failed(SG_TRANSPORT_TLS);
  sg_status_on_reply(&s, &r, 15, 0);
  sg_status_next(&s, 60, 1);
  CHECK_INT(s.view, SG_SVIEW_TLS);
  /* Nothing failed, nothing was asked either (a stalled board): still not shown as current. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  sg_status_next(&s, 60, 1);
  CHECK_INT(s.have, 0);
  CHECK_INT(s.view, SG_SVIEW_UNREACHABLE);
  /* A clock that ran backwards is not trusted to keep data fresh. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 5000);
  sg_status_next(&s, 4000, 1);
  CHECK_INT(s.have, 0);
  /* An answer brings it back. */
  reply(&s, 200, CALM, 4001);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  /* The longest wait the device plans itself (five minutes and a quarter) is not mistaken for one. */
  sg_status_init(&s, 1);
  {
    sg_status_reply busy = http(503, "");
    int i;
    for (i = 0; i < 8; i++) sg_status_on_reply(&s, &busy, 0, 74);
  }
  CHECK_INT(sg_status_next(&s, 0, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 373, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 374, 1), SG_STATUS_POLL);
  /* A wait planned on the clock before it ran backwards does not hold the device for hours. */
  sg_status_init(&s, 1);
  reply(&s, 503, "", 100000);
  CHECK_INT(sg_status_next(&s, 500, 1), SG_STATUS_POLL);
}

static void test_refused(void) {
  sg_status s;
  sg_status_init(&s, 1);
  reply(&s, 200, crit(1), 100);
  /* A wrong clock and a revoked device look the same: sync once and ask again, showing what it has. */
  CHECK_INT(reply(&s, 401, "{\"error\":\"unauthorized\"}", 115), 0);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  CHECK_INT(s.have, 1);
  CHECK_INT(sg_status_next(&s, 115, 1), SG_STATUS_NEED_CLOCK);
  sg_status_clock_synced(&s);
  CHECK_INT(sg_status_next(&s, 115, 1), SG_STATUS_POLL);
  /* Refused again: nothing of the company stays on the device. */
  CHECK_INT(reply(&s, 401, "{\"error\":\"unauthorized\"}", 116), 0);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  CHECK_INT(s.have, 0);
  CHECK(body_is_empty(&s));
  CHECK_INT(sg_status_reminder_due(&s, 116 + 10 * SG_STATUS_REMINDER_S), 0);
  /* From then on it only asks slowly, and never loops on the clock. */
  CHECK_INT(sg_status_next(&s, 116 + SG_STATUS_REFUSED_POLL_S - 1, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 116 + SG_STATUS_REFUSED_POLL_S, 1), SG_STATUS_POLL);
  reply(&s, 401, "", 500);
  CHECK_INT(sg_status_next(&s, 500, 1), SG_STATUS_WAIT);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  /* A refused device stays refused, on its screen and in its pace, through answers that say nothing new: only
   * an answer that is read lifts it. The person keeps the "pair again" button meanwhile. */
  reply(&s, 503, "", 900);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  CHECK_INT(sg_status_next(&s, 900 + SG_STATUS_REFUSED_POLL_S - 1, 1), SG_STATUS_WAIT);
  {
    sg_status_reply lost = failed(SG_TRANSPORT_NETWORK);
    sg_status_on_reply(&s, &lost, 1250, 0);
    CHECK_INT(s.view, SG_SVIEW_REFUSED);
  }
  reply(&s, 401, "", 1600);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  CHECK_INT(sg_status_next(&s, 1600, 1), SG_STATUS_WAIT); /* and no new clock round */
  {
    sg_status_reply limited = http(429, "");
    limited.retry_after_s = 5;
    sg_status_on_reply(&s, &limited, 1900, 0);
    CHECK_INT(s.view, SG_SVIEW_REFUSED);
    CHECK_INT(sg_status_next(&s, 1900 + SG_STATUS_REFUSED_POLL_S - 1, 1), SG_STATUS_WAIT);
  }
  /* A refused device does not blame the clock on its screen. */
  sg_status_next(&s, 1950, 0);
  CHECK_INT(s.view, SG_SVIEW_REFUSED);
  /* It was the clock after all: an answer is an answer. */
  reply(&s, 200, CALM, 2000);
  CHECK_INT(s.view, SG_SVIEW_STATUS);

  /* What sounded before a refusal is forgotten with the data: a critical headline after it is news again. */
  sg_status_init(&s, 1);
  CHECK_INT(reply(&s, 200, crit(1), 0), SG_EV_ALERT_CRITICAL);
  reply(&s, 401, "", 15);
  sg_status_clock_synced(&s);
  reply(&s, 401, "", 16);
  CHECK_INT(reply(&s, 200, crit(1), 400), SG_EV_ALERT_CRITICAL);

  /* An answer that comes late does not put back on the screen what was already too old before it came. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  reply(&s, 503, "", 70);
  CHECK_INT(s.have, 0);
  CHECK_INT(s.view, SG_SVIEW_BUSY);
  sg_status_init(&s, 1);
  reply(&s, 200, crit(1), 0);
  CHECK_INT(sg_status_reminder_due(&s, 5 * SG_STATUS_REMINDER_S), 0); /* nor is a sound made for it */
  CHECK_INT(s.have, 0);
  /* Whoever notices that the data is too old, the screen is told in the same breath: a view that says "status"
   * over data that is gone would be drawn as an empty, calm screen. */
  sg_status_init(&s, 1);
  reply(&s, 200, crit(1), 0);
  sg_status_next(&s, 59, 1);
  sg_status_reminder_due(&s, 60);
  CHECK_INT(s.have, 0);
  CHECK_INT(s.view, SG_SVIEW_UNREACHABLE);
  sg_status_init(&s, 0);
  reply(&s, 200, CALM, 0);
  sg_status_reminder_due(&s, 60);
  CHECK_INT(s.view, SG_SVIEW_UNREACHABLE);
  /* A clock that will not be set is said, once there is nothing else to show. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  reply(&s, 401, "", 15);
  sg_status_next(&s, 80, 1);
  CHECK_INT(s.view, SG_SVIEW_NO_CLOCK);

  /* An accepted request in between forgives the first 401. */
  sg_status_init(&s, 1);
  reply(&s, 401, "", 0);
  sg_status_clock_synced(&s);
  reply(&s, 200, CALM, 1);
  reply(&s, 401, "", 16);
  CHECK_INT(s.view, SG_SVIEW_STATUS);
  CHECK_INT(sg_status_next(&s, 16, 1), SG_STATUS_NEED_CLOCK);
}

static void test_version(void) {
  sg_status s;
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  /* A body of a version this software does not know is not guessed at, and the old data does not linger. */
  CHECK_INT(reply(&s, 200, "{\"v\":2,\"company\":{\"name\":\"Acme\"}}", 15), 0);
  CHECK_INT(s.view, SG_SVIEW_UPDATE_NEEDED);
  CHECK_INT(s.have, 0);
  CHECK(body_is_empty(&s));
  CHECK_INT(sg_status_next(&s, 15 + SG_STATUS_REFUSED_POLL_S - 1, 1), SG_STATUS_WAIT);
  CHECK_INT(sg_status_next(&s, 15 + SG_STATUS_REFUSED_POLL_S, 1), SG_STATUS_POLL);
  CHECK_INT(s.view, SG_SVIEW_UPDATE_NEEDED);
  reply(&s, 503, "", 400);
  CHECK_INT(s.view, SG_SVIEW_UPDATE_NEEDED);
  CHECK_INT(sg_status_next(&s, 400 + SG_STATUS_REFUSED_POLL_S - 1, 1), SG_STATUS_WAIT);
  /* It is an answer all the same: it forgives a 401 and a back-off, and what sounded before is forgotten. */
  sg_status_init(&s, 1);
  CHECK_INT(reply(&s, 200, crit(1), 0), SG_EV_ALERT_CRITICAL);
  reply(&s, 401, "", 15);
  sg_status_clock_synced(&s);
  reply(&s, 200, "{\"v\":2}", 16);
  reply(&s, 401, "", 400);
  CHECK_INT(s.view, SG_SVIEW_UPDATE_NEEDED); /* a first 401 again, not a refusal */
  sg_status_clock_synced(&s);
  CHECK_INT(reply(&s, 200, crit(1), 401), SG_EV_ALERT_CRITICAL);
}

static void test_alerts(void) {
  sg_status s;
  sg_status_init(&s, 1);
  CHECK_INT(reply(&s, 200, CALM, 0), 0);
  CHECK_INT(reply(&s, 200, PENDING, 15), 0); /* a pending decision is shown, not sounded */
  /* Becoming critical sounds once; staying critical does not. */
  CHECK_INT(reply(&s, 200, crit(1), 30), SG_EV_ALERT_CRITICAL);
  CHECK_INT(reply(&s, 200, crit(1), 45), 0);
  /* One more service down sounds again; one fewer does not. */
  CHECK_INT(reply(&s, 200, crit(2), 60), SG_EV_ALERT_CRITICAL);
  CHECK_INT(reply(&s, 200, crit(1), 75), 0);
  CHECK_INT(reply(&s, 200, crit(2), 90), SG_EV_ALERT_CRITICAL);
  /* Recovery sounds once. */
  CHECK_INT(reply(&s, 200, CALM, 105), SG_EV_ALERT_RECOVERED);
  CHECK_INT(reply(&s, 200, CALM, 120), 0);
  CHECK_INT(reply(&s, 200, crit(1), 135), SG_EV_ALERT_CRITICAL);
  CHECK_INT(reply(&s, 200, PENDING, 150), SG_EV_ALERT_RECOVERED);

  /* Critical to unknown is not a recovery: nothing says the services are back. */
  CHECK_INT(reply(&s, 200, crit(1), 165), SG_EV_ALERT_CRITICAL);
  CHECK_INT(reply(&s, 200, STALE, 180), 0);
  CHECK_INT(reply(&s, 200, CALM, 195), 0);

  /* Losing the hub is neither an alert nor a recovery, and what was critical before is not announced twice. */
  CHECK_INT(reply(&s, 200, crit(1), 300), SG_EV_ALERT_CRITICAL);
  sg_status_next(&s, 300 + SG_STATUS_STALE_S, 1);
  CHECK_INT(s.have, 0);
  CHECK_INT(reply(&s, 200, crit(1), 400), 0);
  sg_status_next(&s, 400 + SG_STATUS_STALE_S, 1);
  CHECK_INT(reply(&s, 200, CALM, 500), SG_EV_ALERT_RECOVERED);
}

/* The hub keeps answering "critical, one service" every 15 seconds, up to and including `to`. */
static void critical_until(sg_status *s, uint64_t from, uint64_t to) {
  uint64_t t;
  for (t = from + 15; t <= to; t += 15) CHECK_INT(reply(s, 200, crit(1), t), 0);
}

static void test_reminders(void) {
  sg_status s;
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  CHECK_INT(sg_status_reminder_due(&s, 5000), 0);
  reply(&s, 200, crit(1), 1000);
  critical_until(&s, 1000, 1000 + SG_STATUS_REMINDER_S - 15);
  CHECK_INT(sg_status_reminder_due(&s, 1000 + SG_STATUS_REMINDER_S - 1), 0);
  critical_until(&s, 1000 + SG_STATUS_REMINDER_S - 15, 1000 + SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 1000 + SG_STATUS_REMINDER_S), 1);
  CHECK_INT(sg_status_reminder_due(&s, 1000 + SG_STATUS_REMINDER_S), 0); /* once per interval */
  critical_until(&s, 1000 + SG_STATUS_REMINDER_S, 1000 + 2 * SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 1000 + 2 * SG_STATUS_REMINDER_S), 1);
  /* A touch silences reminders until this outage ends. */
  sg_status_mute(&s);
  critical_until(&s, 1000 + 2 * SG_STATUS_REMINDER_S, 1000 + 3 * SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 1000 + 3 * SG_STATUS_REMINDER_S), 0);
  /* The next outage is a new one. */
  reply(&s, 200, CALM, 4000);
  reply(&s, 200, crit(1), 4015);
  critical_until(&s, 4015, 4015 + SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 4015 + SG_STATUS_REMINDER_S), 1);
  /* No reminder for data that is no longer shown. */
  sg_status_next(&s, 4015 + SG_STATUS_REMINDER_S + SG_STATUS_STALE_S, 1);
  CHECK_INT(sg_status_reminder_due(&s, 4015 + 3 * SG_STATUS_REMINDER_S), 0);
  /* A headline that is still critical when the hub can be read again is not greeted with a reminder at once. */
  sg_status_init(&s, 1);
  reply(&s, 200, crit(1), 0);
  sg_status_next(&s, 5000, 1);
  CHECK_INT(s.have, 0);
  CHECK_INT(reply(&s, 200, crit(1), 5000), 0);
  CHECK_INT(sg_status_reminder_due(&s, 5000), 0);
  critical_until(&s, 5000, 5000 + SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 5000 + SG_STATUS_REMINDER_S), 1);
  /* A touch while nothing is wrong silences nothing later. */
  sg_status_init(&s, 1);
  reply(&s, 200, CALM, 0);
  sg_status_mute(&s);
  reply(&s, 200, crit(1), 15);
  critical_until(&s, 15, 15 + SG_STATUS_REMINDER_S);
  CHECK_INT(sg_status_reminder_due(&s, 15 + SG_STATUS_REMINDER_S), 1);
}

void test_status(void) {
  test_start();
  test_confirmation();
  test_pace();
  test_back_off();
  test_retry_after();
  test_stale();
  test_refused();
  test_version();
  test_alerts();
  test_reminders();
}
