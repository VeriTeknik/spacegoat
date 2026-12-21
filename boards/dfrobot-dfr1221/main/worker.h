/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The worker: the only code that waits on the network. The loop hands it the flow's network jobs and never waits for
 * them; it takes what came back on a later turn and gives it to the flow (sg_flow_done) itself.
 *
 * Two lanes, each its own FreeRTOS task, so that the status is never stuck behind the views:
 *   - the hub lane: SG_JOB_ENROLL, SG_JOB_STATUS and SG_JOB_CLOCK, waited for as long as they take (as every board
 *     does: the flow has no time limit of its own, and what it shows ages without it);
 *   - the views lane: SG_JOB_VIEWS, given up on SG_HUBVIEWS_TIMEOUT_S after it was handed out. sg_hub_views bounds
 *     what it answers to that time but not how long the call takes (a name lookup, a handshake or a peer that
 *     trickles its answer can hold it longer); the loop is told "no answer" at the deadline, the flow goes on to its
 *     next job on the hub lane, and whatever the call brings back later is dropped. A new views request waits until
 *     that call has returned: it is refused meanwhile, and the loop tells the flow it did not get through.
 * The rule (worker_lane.c) is tested on the host: tests/worker_lane_test.c.
 */
#ifndef SG_WORKER_H
#define SG_WORKER_H
#include <stdbool.h>

#include "sg/core.h"

/* What the worker sends with: the device key and the flow it reads the code, the device id and the views path from,
 * at submit, in the loop's thread. Both outlive the worker. Call once, before sg_worker_start. */
void sg_worker_bind(const sg_identity *id, const sg_flow *flow);
/* Starts the two tasks. Stops the program when they cannot be made: without them nothing reaches the hub service. */
void sg_worker_start(void);
/* Hands a job to its lane. SG_JOB_ENROLL, SG_JOB_STATUS, SG_JOB_CLOCK or SG_JOB_VIEWS; false for any other, and when
 * the lane is busy (a views call given up on that has not returned yet). On false the job was not started: the loop
 * tells the flow at once that it did not get through. */
bool sg_worker_submit(sg_job job);
/* A job that finished, or that the loop stops waiting for, or SG_JOB_NONE. Never waits. Fill the flow's result with
 * sg_worker_result before anything else is submitted, call sg_flow_done, then sg_worker_wipe. */
sg_job sg_worker_take(void);
/* The result of the job sg_worker_take just returned: its reply in the worker's buffers, or no reply when the views
 * request was given up on. Valid until sg_worker_wipe. */
void sg_worker_result(sg_job job, sg_flow_result *out);
/* After sg_flow_done: the reply and its body (the company's) are wiped. */
void sg_worker_wipe(sg_job job);
/* True while the flow waits on a job the worker holds (not a views call it gave up on). */
bool sg_worker_waiting(void);
/* True while either task may be inside a call: before the setup network opens, nothing of the hub may be under way.
 * A views call given up on counts: it still holds a connection. */
bool sg_worker_running(void);
/* The least stack either task has had left, in bytes: for the log. */
unsigned sg_worker_stack_left(void);
#endif
