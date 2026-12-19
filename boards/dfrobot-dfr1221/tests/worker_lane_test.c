/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the worker's lanes (../main/worker_lane.c): an answer in time is taken once; the loop stops waiting
 * for a bounded request at its deadline and is told so once; a late call's answer is never taken, not even after a
 * newer request; a lane with a late call refuses a new request until the call returns; and the status lane goes on
 * answering while the views lane holds a call that never returns.
 * Build: from boards/dfrobot-dfr1221,
 *   cc -Wall -Wextra -Werror -I main tests/worker_lane_test.c main/worker_lane.c -o /tmp/worker_lane_test && /tmp/worker_lane_test
 */
#include <stdio.h>

#include "worker_lane.h"

static int failures, checks;

#define CHECK(cond)                                         \
  do {                                                      \
    checks++;                                               \
    if (!(cond)) {                                          \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      failures++;                                           \
    }                                                       \
  } while (0)

#define BOUND 5000u /* SG_HUBVIEWS_TIMEOUT_S, in milliseconds */

static void answer_in_time(void) {
  sg_lane l;
  uint32_t t;
  sg_lane_init(&l);
  CHECK(!sg_lane_waiting(&l) && !sg_lane_running(&l));
  t = sg_lane_submit(&l, 1000, BOUND);
  CHECK(t != 0);
  CHECK(sg_lane_waiting(&l) && sg_lane_running(&l));
  CHECK(sg_lane_take(&l, 2000) == SG_LANE_NOTHING);
  /* A second request while one is out is refused. */
  CHECK(sg_lane_submit(&l, 2000, BOUND) == 0);
  CHECK(sg_lane_finish(&l, t, 5999) == 1);
  CHECK(sg_lane_waiting(&l) && !sg_lane_running(&l));
  /* Also when it is taken after the deadline: the call returned in time. */
  CHECK(sg_lane_take(&l, 9000) == SG_LANE_ANSWER);
  CHECK(sg_lane_take(&l, 9000) == SG_LANE_NOTHING);
  CHECK(!sg_lane_waiting(&l) && !sg_lane_running(&l));
  CHECK(sg_lane_submit(&l, 9000, BOUND) != 0);
}

static void gave_up_once_then_late_dropped(void) {
  sg_lane l;
  uint32_t t, t2;
  sg_lane_init(&l);
  t = sg_lane_submit(&l, 1000, BOUND);
  CHECK(sg_lane_take(&l, 5999) == SG_LANE_NOTHING);
  CHECK(sg_lane_take(&l, 6000) == SG_LANE_GAVE_UP);
  /* Said once. */
  CHECK(sg_lane_take(&l, 7000) == SG_LANE_NOTHING);
  CHECK(sg_lane_take(&l, 60000) == SG_LANE_NOTHING);
  /* The loop waits for nothing now, but the call still runs: no new request, no shared buffer. */
  CHECK(!sg_lane_waiting(&l) && sg_lane_running(&l));
  CHECK(sg_lane_submit(&l, 7000, BOUND) == 0);
  /* The late call comes back: dropped, and the lane is free. */
  CHECK(sg_lane_finish(&l, t, 90000) == 0);
  CHECK(sg_lane_take(&l, 90000) == SG_LANE_NOTHING);
  CHECK(!sg_lane_waiting(&l) && !sg_lane_running(&l));
  t2 = sg_lane_submit(&l, 90000, BOUND);
  CHECK(t2 != 0 && t2 != t);
  CHECK(sg_lane_finish(&l, t2, 91000) == 1);
  CHECK(sg_lane_take(&l, 91000) == SG_LANE_ANSWER);
}

static void finished_past_deadline_is_late(void) {
  sg_lane l;
  uint32_t t;
  sg_lane_init(&l);
  t = sg_lane_submit(&l, 1000, BOUND);
  /* The call returned after the deadline, before the loop looked: no answer, never taken. */
  CHECK(sg_lane_finish(&l, t, 6000) == 0);
  CHECK(sg_lane_take(&l, 6001) == SG_LANE_GAVE_UP);
  CHECK(sg_lane_take(&l, 6002) == SG_LANE_NOTHING);
  CHECK(!sg_lane_waiting(&l) && !sg_lane_running(&l));
  CHECK(sg_lane_submit(&l, 6002, BOUND) != 0);
}

static void old_ticket_never_taken(void) {
  sg_lane l;
  uint32_t a, b;
  sg_lane_init(&l);
  a = sg_lane_submit(&l, 0, BOUND);
  CHECK(sg_lane_finish(&l, a, 100) == 1);
  CHECK(sg_lane_take(&l, 100) == SG_LANE_ANSWER);
  b = sg_lane_submit(&l, 200, BOUND);
  /* An answer that names the request before is not this one's. */
  CHECK(sg_lane_finish(&l, a, 300) == 0);
  CHECK(sg_lane_take(&l, 300) == SG_LANE_NOTHING);
  CHECK(sg_lane_waiting(&l));
  CHECK(sg_lane_finish(&l, b, 400) == 1);
  CHECK(sg_lane_take(&l, 400) == SG_LANE_ANSWER);
}

/* Re-review 17 of 37: no request is waited for without end. A lane refuses a request without a bound, and the hub
 * lane's request (SG_HUB_LANE_BOUND_MS) that has not returned after an hour was given up on at its bound: said once,
 * not waited on, its late answer dropped, and the lane free again when it returns. */
static void no_request_waits_without_end(void) {
  sg_lane l;
  uint32_t t;
  sg_lane_init(&l);
  CHECK(sg_lane_submit(&l, 1000, 0) == 0);
  CHECK(!sg_lane_waiting(&l) && !sg_lane_running(&l));
  t = sg_lane_submit(&l, 1000, SG_HUB_LANE_BOUND_MS);
  CHECK(t != 0);
  CHECK(sg_lane_take(&l, 1000u + SG_HUB_LANE_BOUND_MS - 1u) == SG_LANE_NOTHING);
  CHECK(sg_lane_waiting(&l));
  CHECK(sg_lane_take(&l, 1000u + SG_HUB_LANE_BOUND_MS) == SG_LANE_GAVE_UP);
  CHECK(sg_lane_take(&l, 1000u + 3600u * 1000u) == SG_LANE_NOTHING);
  CHECK(!sg_lane_waiting(&l) && sg_lane_running(&l));
  CHECK(sg_lane_submit(&l, 1000u + 3600u * 1000u, SG_HUB_LANE_BOUND_MS) == 0);
  CHECK(sg_lane_finish(&l, t, 1000u + 3600u * 1000u) == 0);
  CHECK(sg_lane_take(&l, 1000u + 3600u * 1000u) == SG_LANE_NOTHING);
  CHECK(sg_lane_submit(&l, 1000u + 3600u * 1000u, SG_HUB_LANE_BOUND_MS) != 0);
}

/* Review focus: a views call that never returns does not hold the status up. */
static void status_flows_beside_a_stuck_views_call(void) {
  sg_lane status, views;
  uint32_t v, s;
  uint64_t now;
  int answers = 0;
  sg_lane_init(&status);
  sg_lane_init(&views);
  v = sg_lane_submit(&views, 0, BOUND);
  CHECK(v != 0);
  CHECK(sg_lane_take(&views, 5000) == SG_LANE_GAVE_UP);
  /* Ten minutes of status reads every 15 s while the views call is still in its name lookup. */
  for (now = 5000; now < 600000; now += 15000) {
    s = sg_lane_submit(&status, now, SG_HUB_LANE_BOUND_MS);
    CHECK(s != 0);
    CHECK(sg_lane_finish(&status, s, now + 800) == 1);
    if (sg_lane_take(&status, now + 800) == SG_LANE_ANSWER) answers++;
    /* The views lane takes nothing new while its call runs, and never hands anything back. */
    CHECK(sg_lane_submit(&views, now, BOUND) == 0);
    CHECK(sg_lane_take(&views, now + 800) == SG_LANE_NOTHING);
  }
  CHECK(answers == 40);
  CHECK(sg_lane_finish(&views, v, 600000) == 0);
  CHECK(sg_lane_take(&views, 600000) == SG_LANE_NOTHING);
  CHECK(sg_lane_submit(&views, 600000, BOUND) != 0);
}

int main(void) {
  answer_in_time();
  gave_up_once_then_late_dropped();
  finished_past_deadline_is_late();
  old_ticket_never_taken();
  no_request_waits_without_end();
  status_flows_beside_a_stuck_views_call();
  printf("worker_lane_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
