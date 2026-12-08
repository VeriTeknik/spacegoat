/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The updater's decisions (spec/update.md, sections 4 to 9), with every effect handed in: storage, the platform's
 * slots (RAUC on a device, a stand-in in the tests), the hub requests, the downloaded file, the clock and the hint.
 * Nothing here opens a file, a socket or a bus; update_main.c gives it the real ones, tests/update_flow_test.c fakes.
 */
#ifndef SG_UPDATE_FLOW_H
#define SG_UPDATE_FLOW_H
#include <stddef.h>
#include <stdint.h>

#include "sg/release.h"

/* A slot's name as the platform says it (RAUC: "rootfs.0"): 1 to 31 of A-Z a-z 0-9 . _ - */
#define SG_UPD_SLOT_MAX 32
/* The report body (update.md section 9) is at most this long. */
#define SG_UPD_REPORT_MAX 512
/* After an attempt for a hint that ended without an installation (update.md section 6). */
#define SG_UPD_SAME_HINT_WAIT_S 3600u
/* How many counters wait their 60 minutes at once. A hint of yet another counter, while every slot still waits, waits
 * too until the first slot frees: alternating hints never ask the release endpoint more often than this an hour. */
#define SG_UPD_WAIT_SLOTS 4
/* "Not now" (update.md section 7): 60 seconds, doubling to 10 minutes, each lengthened by up to a quarter. */
#define SG_UPD_NOT_NOW_MIN_S 60u
#define SG_UPD_NOT_NOW_MAX_S 600u
/* Room kept free on the state's file system beyond what the file still needs, before a download starts. */
#define SG_UPD_SPACE_MARGIN (64ull * 1024ull * 1024ull)
/* The confirming status read on trial is asked again at this pace, doubling, until the trial time runs out. */
#define SG_UPD_TRIAL_RETRY_MIN_S 10u
#define SG_UPD_TRIAL_RETRY_MAX_S 120u

/* The kinds of the mark file (`marked` below): after a status answer, after a mark-good that returned success, and
 * after an active rollback (update.md section 5). */
#define SG_UPD_MARK_CONFIRMING 0
#define SG_UPD_MARK_GOOD 1
#define SG_UPD_MARK_ROLLED_BACK 2

/* The three persistent values of update.md section 5; an empty one is -1. */
typedef struct {
  int64_t confirmed, trying, last_failed;
} sg_upd_values;

/* The switch marker `switchedTo <slot> <counter>` (update.md section 5, installing, step 4). */
typedef struct {
  char slot[SG_UPD_SLOT_MAX];
  int64_t counter;
} sg_upd_marker;

/* What lasts until the device starts again, and no longer (kept under /run on a device). */
typedef struct {
  int start_done;      /* the start-up rule ran in this boot: it runs once per device start, not per program run */
  int restart_pending; /* set before the boot-target call and kept once it succeeded: nothing more until the restart */
  int status_seen;     /* a status answer was read since the device started (update.md section 9) */
  char last_result[24];                 /* update.md section 9, `lastResult`; "none" at start */
  char reported[SG_UPD_REPORT_MAX + 1]; /* the last body the hub service recorded (204) */
  char refused[SG_UPD_REPORT_MAX + 1];  /* the last body it refused with 400: never sent again as it is */
  int64_t wait_counter[SG_UPD_WAIT_SLOTS]; /* hints asked about without an installation, -1: a free slot */
  uint64_t wait_until_s[SG_UPD_WAIT_SLOTS]; /* ... each until it may be asked about again, on the boot clock */
} sg_upd_session;

/* How an answer to the release, report or status request came back. */
typedef struct {
  int http_status; /* 0: no answer (no route, a certificate that did not verify, a lost connection, no time left) */
  size_t body_len; /* release only: the bytes received, at most the cap given plus one */
} sg_upd_answer;

/*
 * What the download hands each answer to: `head` once, before the first byte of the body, with the status and the
 * two headers that matter (`length` -1 when there was no Content-Length; `content_range` NULL when there was none, else
 * its value, NUL-terminated, without the name). `head` returns 1 when the body is to be taken; then `body` gets it.
 * `body` returns 0 to stop the transfer.
 */
typedef struct {
  int (*head)(void *sink, int http_status, int64_t length, const char *content_range);
  int (*body)(void *sink, const uint8_t *data, size_t len);
} sg_upd_sink;

typedef struct {
  void *ctx;
  /* Storage. Reads: 0 found, 1 absent, -1 a fault (unreadable, not of the form). Writes and the removal: 0 or -1. */
  int (*read_values)(void *ctx, sg_upd_values *v);
  int (*write_values)(void *ctx, const sg_upd_values *v);
  int (*read_marker)(void *ctx, sg_upd_marker *m);
  int (*write_marker)(void *ctx, const sg_upd_marker *m);
  int (*remove_marker)(void *ctx);
  /* The confirming mark, `confirming <counter>` (written whole after a status answer, before the mark-good call) or
   * `marked-good <counter>` (rewritten so once the call returned success), or `rolled-back <counter>` (after an active
   * rollback; SG_UPD_MARK_*). Read: 0 with the counter and the kind in `marked`, 1 absent, -1 a fault. */
  int (*read_confirming)(void *ctx, int64_t *counter, int *marked);
  int (*write_confirming)(void *ctx, int64_t counter, int marked);
  int (*remove_confirming)(void *ctx);
  /* 0 when the session is kept; -1 when it is not, and the run stops (SG_UPD_FAULT) before deciding anything more. */
  int (*save_session)(void *ctx, const sg_upd_session *s);
  /* The platform. `install` writes the downloaded file to the slot that is not running and does not change the boot
   * target; it says which slot it wrote. `set_boot_target` makes that slot the target of one trial start. */
  int (*running_slot)(void *ctx, char out[SG_UPD_SLOT_MAX]);
  /* `counter` is the counter of the release judged (section 4): the platform hands it to the installer, which refuses a
   * file whose own counter is another (images/README.md, install-check). */
  int (*install)(void *ctx, int64_t counter, char slot_out[SG_UPD_SLOT_MAX]);
  /* 0 done; -1 the platform answered that it did not do it; 1 no answer came (a lost reply, a timeout), so whether it
   * took effect is not known. */
  int (*set_boot_target)(void *ctx, const char *slot);
  /* As set_boot_target: 0 done, -1 refused, 1 no answer (whether it took effect is not known; it is asked again). */
  int (*mark_good)(void *ctx);
  /* What the platform holds now, read back after a boot-target call whose answer was lost: the slot the next start
   * goes to (0, or -1 when it cannot be read). Whether a slot reads good is never read back: a boot path may read a
   * slot new on trial as good. */
  int (*boot_target)(void *ctx, char out[SG_UPD_SLOT_MAX]);
  /* A trial that ran out on a platform that would start it again: makes the slot that is not running the good one and
   * the boot target, and the running one bad. 0 done, -1 refused, 1 no answer; checked with `boot_target`. */
  int (*roll_back)(void *ctx);
  int (*restart)(void *ctx);
  /* The hub service (update.md sections 7 to 9, and the status request of device.md). `status` returns 1 when a 200
   * was read whose body is a valid version 1 status, else 0. `release` reads at most `cap` + 1 bytes into `buf`.
   * `artifact` asks for the file named by `sha256_hex`, from byte `start` (-1: no Range header); it returns 1 when the
   * answer came whole as its framing says, 0 when it was cut short or there was none. */
  int (*status)(void *ctx);
  sg_upd_answer (*release)(void *ctx, uint8_t *buf, size_t cap);
  sg_upd_answer (*report)(void *ctx, const char *body, size_t len);
  int (*artifact)(void *ctx, const char *sha256_hex, int64_t start, const sg_upd_sink *sink, void *sink_ctx);
  /* The downloaded file, named by the digest it should have; opening it drops a file of any other digest. */
  int (*part_open)(void *ctx, const char *sha256_hex, uint64_t *held);
  int (*part_reset)(void *ctx);
  int (*part_append)(void *ctx, const uint8_t *data, size_t len);
  int (*part_sha256)(void *ctx, uint8_t out[32]);
  void (*part_remove)(void *ctx);
  /* The boot clock in seconds (it does not go back and starts near 0 at every start), a wait, random bits. */
  uint64_t (*now_s)(void *ctx);
  void (*sleep_s)(void *ctx, uint32_t seconds);
  uint32_t (*random)(void *ctx);
  /* The latest hint the display saw, -1 when there is none or it cannot be read. */
  int64_t (*hint)(void *ctx);
  /* 1 when the file system of the updater's state has `bytes` free for this user. */
  int (*room_for)(void *ctx, uint64_t bytes);
  /* A line for the log: what went wrong or was left undone, never a secret. */
  void (*log)(void *ctx, const char *line);
} sg_upd_ops;

/* What the device is, from its own image (update.md sections 5 and 10). */
typedef struct {
  const char *family, *model, *format, *version; /* version: "0.0.0" for a build that is not a release */
  int64_t image_counter;                          /* the running image's own counter; 0 for a build that is not a release */
  const sg_release_key *keys;
  size_t key_count;
  uint32_t trial_s; /* the board's trial time, counted from the device's start on the boot clock */
  int can_ask;      /* the device has its identity and a hub address: without them no attempt starts */
} sg_upd_device;

typedef enum {
  SG_UPD_DONE,      /* nothing more to do now */
  SG_UPD_RESTARTED, /* the device was asked to start again (or should be: the call failed, `restart_pending` says) */
  SG_UPD_FAULT      /* storage could not be read or written as the rules need: nothing was guessed */
} sg_upd_outcome;

/* A session as a device starts: nothing done, `lastResult` none. */
void sg_upd_session_init(sg_upd_session *s);

/*
 * One run of the updater: the start-up rule (once per device start), confirming a release on trial, the report, then
 * one attempt at a time for as long as the latest hint asks for one. Returns when nothing more is to be done now.
 */
sg_upd_outcome sg_upd_run(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_session *s);

/* The report body of update.md section 9 for these values; its length, 0 when it does not fit. */
size_t sg_upd_report_body(const sg_upd_device *dev, const sg_upd_values *v, const char *last_result, char *out, size_t cap);

/* 1 when `text` is a slot name of the form above. */
int sg_upd_slot_ok(const char *text);
#endif
