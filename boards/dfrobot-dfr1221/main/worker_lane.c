/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "worker_lane.h"

static int past(const sg_lane *l, uint64_t now_ms) { return l->deadline_ms != 0 && now_ms >= l->deadline_ms; }

void sg_lane_init(sg_lane *l) {
  l->state = SG_LANE_IDLE;
  l->ticket = 0;
  l->deadline_ms = 0;
}

uint32_t sg_lane_submit(sg_lane *l, uint64_t now_ms, uint32_t bound_ms) {
  if (l->state != SG_LANE_IDLE) return 0;
  /* Never 0: 0 is "refused". */
  if (++l->ticket == 0) l->ticket = 1;
  l->deadline_ms = bound_ms ? now_ms + bound_ms : 0;
  /* A deadline of 0 would mean "never": a bound that lands on it is one millisecond later. */
  if (bound_ms && l->deadline_ms == 0) l->deadline_ms = 1;
  l->state = SG_LANE_OUT;
  return l->ticket;
}

int sg_lane_finish(sg_lane *l, uint32_t ticket, uint64_t now_ms) {
  if (ticket != l->ticket) return 0;
  if (l->state == SG_LANE_OUT) {
    if (!past(l, now_ms)) {
      l->state = SG_LANE_DONE;
      return 1;
    }
    /* Past its deadline: no answer, whatever it says. The loop is still owed its "gave up". */
    l->state = SG_LANE_EXPIRED;
    return 0;
  }
  /* The loop already gave up on it: the lane is free again. */
  if (l->state == SG_LANE_LATE) l->state = SG_LANE_IDLE;
  return 0;
}

sg_lane_taken sg_lane_take(sg_lane *l, uint64_t now_ms) {
  switch (l->state) {
    case SG_LANE_DONE:
      l->state = SG_LANE_IDLE;
      return SG_LANE_ANSWER;
    case SG_LANE_EXPIRED:
      l->state = SG_LANE_IDLE;
      return SG_LANE_GAVE_UP;
    case SG_LANE_OUT:
      if (!past(l, now_ms)) return SG_LANE_NOTHING;
      l->state = SG_LANE_LATE;
      return SG_LANE_GAVE_UP;
    default:
      return SG_LANE_NOTHING;
  }
}

int sg_lane_waiting(const sg_lane *l) {
  return l->state == SG_LANE_OUT || l->state == SG_LANE_DONE || l->state == SG_LANE_EXPIRED;
}

int sg_lane_running(const sg_lane *l) { return l->state == SG_LANE_OUT || l->state == SG_LANE_LATE; }
