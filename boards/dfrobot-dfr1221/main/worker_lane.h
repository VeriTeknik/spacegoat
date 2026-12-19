/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * One lane of the worker (worker.c): who owns a request and its buffers, and when the loop stops waiting for it.
 * Pure, without FreeRTOS: the caller holds the worker's lock around every call and gives the time, so a host test
 * (tests/worker_lane_test.c) runs the same file.
 *
 * A lane carries one request at a time. The loop submits it; the lane's task runs it and says when its call
 * returned; the loop takes the result. Every request has a bound (spec: every flow job ends within a board-defined
 * time), and the lane gives up on it at its deadline: the loop is told
 * once that there was no answer, the call that is still running is late, and whatever it brings back is dropped by
 * the task itself. A late call keeps the lane busy until it returns: a new request is refused meanwhile, so that a
 * late answer can never be taken for the answer to a newer request, and the two never share a buffer.
 */
#ifndef SG_WORKER_LANE_H
#define SG_WORKER_LANE_H
#include <stdint.h>

typedef enum {
  SG_LANE_IDLE, /* nothing out; the loop may submit */
  SG_LANE_OUT,  /* the task runs the request; the loop waits for its answer */
  SG_LANE_DONE, /* the call returned in time; its buffers hold the answer until the loop takes it */
  SG_LANE_LATE, /* the loop gave up on the request; the call is still running, and what it brings back is dropped */
  SG_LANE_EXPIRED /* the call returned past its deadline, before the loop looked: dropped, the loop not told yet */
} sg_lane_state;

typedef struct {
  sg_lane_state state;
  uint32_t ticket;      /* the request out: a new number for every request */
  uint64_t deadline_ms; /* when the loop stops waiting */
} sg_lane;

typedef enum {
  SG_LANE_NOTHING, /* nothing to hand to the flow this turn */
  SG_LANE_ANSWER,  /* the call returned in time: its buffers hold the answer, the loop reads them now */
  SG_LANE_GAVE_UP  /* the deadline passed: no answer, said once */
} sg_lane_taken;

void sg_lane_init(sg_lane *l);
/* The hub lane's bound (enroll, status, clock): the exchange's own budget (SG_HUB_EXCHANGE_BUDGET_MS, 20 s, what the
 * Linux board gives the same requests) and the clock's wait (15 s) both fit, with 10 s for what a budget cannot cut
 * (the name lookup, the secure channel's setup). A hub that trickles its answer past it is no answer: the flow is
 * told the request failed and backs off, and the setup network and a reset are no longer held up by it. */
#define SG_HUB_LANE_BOUND_MS 30000u
/* From the loop. Only an idle lane takes a request, and only with a bound (`bound_ms` 0 is refused: no request is
 * waited for without end). Returns the request's ticket (never 0), or 0 when the lane is busy (a request out, an
 * answer not taken, or a late call still running) or no bound was given. */
uint32_t sg_lane_submit(sg_lane *l, uint64_t now_ms, uint32_t bound_ms);
/* From the task, when the call for `ticket` returned. 1: keep the answer, the loop takes it. 0: it is late (the
 * deadline passed, or the loop already gave up, or the ticket is not the request out): the task wipes its buffers,
 * and the lane is idle again if that was the late call. */
int sg_lane_finish(sg_lane *l, uint32_t ticket, uint64_t now_ms);
/* From the loop, every turn. ANSWER leaves the lane idle: the loop reads the buffers before it submits again, in the
 * same thread, and the task touches them only for a request it was given. GAVE_UP leaves it late. */
sg_lane_taken sg_lane_take(sg_lane *l, uint64_t now_ms);
/* 1 while the loop waits on the lane: a request out and not given up on, or an answer not yet taken. */
int sg_lane_waiting(const sg_lane *l);
/* 1 while the lane's task may be in a call: out, or late. */
int sg_lane_running(const sg_lane *l);
#endif
