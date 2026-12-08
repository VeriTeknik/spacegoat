/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "update_flow.h"

#include <stdio.h>
#include <string.h>

#include "sg/core.h"

/* The largest counter (update.md section 2). */
#define COUNTER_MAX 9007199254740991LL

void sg_upd_session_init(sg_upd_session *s) {
  memset(s, 0, sizeof *s);
  snprintf(s->last_result, sizeof s->last_result, "%s", "none");
  { size_t i; for (i = 0; i < SG_UPD_WAIT_SLOTS; i++) s->wait_counter[i] = -1; }
}

int sg_upd_slot_ok(const char *text) {
  size_t n = 0;
  if (!text) return 0;
  for (; text[n]; n++) {
    char ch = text[n];
    if (n >= SG_UPD_SLOT_MAX - 1) return 0;
    if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '-')) return 0;
  }
  return n > 0;
}

/* Every change to the session is kept before the run goes on: a session that cannot be kept stops the run. */
static int save(const sg_upd_ops *ops, const sg_upd_session *s) {
  if (ops->save_session(ops->ctx, s) == 0) return 0;
  ops->log(ops->ctx, "the session cannot be kept: nothing more is decided in this run");
  return -1;
}

static int set_result(const sg_upd_ops *ops, sg_upd_session *s, const char *code) {
  snprintf(s->last_result, sizeof s->last_result, "%s", code);
  return save(ops, s);
}

/* A marker step whose result changes no decision is still said when it fails. */
static void marker_step(const sg_upd_ops *ops, int result, const char *what) {
  char line[96];
  if (result == 0) return;
  snprintf(line, sizeof line, "the switch marker could not be %s", what);
  ops->log(ops->ctx, line);
}

/* Appends `text` at `at`; `cap` once it does not fit, and every later call keeps it there. */
static size_t put(char *out, size_t cap, size_t at, const char *text) {
  size_t n = strlen(text);
  if (at >= cap || n >= cap - at) return cap;
  memcpy(out + at, text, n + 1);
  return at + n;
}

static size_t put_counter(char *out, size_t cap, size_t at, int64_t v) {
  char num[24];
  if (v < 0) return put(out, cap, at, "null");
  snprintf(num, sizeof num, "%lld", (long long)v);
  return put(out, cap, at, num);
}

size_t sg_upd_report_body(const sg_upd_device *dev, const sg_upd_values *v, const char *last_result, char *out, size_t cap) {
  /* Keys in byte order, compact, as the vector in update.md section 9. Every value here is ASCII without quotes or
   * backslashes: family, model and version come from the image and are checked there, lastResult is one of ours. */
  size_t at = 0;
  if (!out || cap == 0) return 0;
  out[0] = 0;
  at = put(out, cap, at, "{\"confirmed\":");
  at = put_counter(out, cap, at, v->confirmed);
  at = put(out, cap, at, ",\"family\":\"");
  at = put(out, cap, at, dev->family);
  at = put(out, cap, at, "\",\"lastFailed\":");
  at = put_counter(out, cap, at, v->last_failed);
  at = put(out, cap, at, ",\"lastResult\":\"");
  at = put(out, cap, at, last_result);
  at = put(out, cap, at, "\",\"model\":\"");
  at = put(out, cap, at, dev->model);
  at = put(out, cap, at, "\",\"trying\":");
  at = put_counter(out, cap, at, v->trying);
  at = put(out, cap, at, ",\"version\":\"");
  at = put(out, cap, at, dev->version);
  at = put(out, cap, at, "\"}");
  if (at >= cap || at > SG_UPD_REPORT_MAX) {
    out[0] = 0;
    return 0;
  }
  return at;
}

/* A report when one is due (update.md section 9): after the first status answer since the device started, and again
 * whenever one of the seven values changes. One try per run that is not recorded (`*failed`): the next is built afresh
 * at a later run, as the waits of section 7 ask (runs come from the timer or a new hint, minutes apart). A body that
 * was not acknowledged may still have reached the hub service, so it no longer counts as the one recorded: the next
 * due report sends the values as they are then, even when they equal the last body recorded. */
static int report_if_due(const sg_upd_ops *ops, const sg_upd_device *dev, const sg_upd_values *v, sg_upd_session *s, int *failed) {
  char body[SG_UPD_REPORT_MAX + 1];
  size_t len;
  sg_upd_answer a;
  if (!dev->can_ask || *failed) return 0;
  if (!s->status_seen) {
    if (!ops->status(ops->ctx)) return 0;
    s->status_seen = 1;
    if (save(ops, s) != 0) return -1;
  }
  len = sg_upd_report_body(dev, v, s->last_result, body, sizeof body);
  if (len == 0 || strcmp(body, s->reported) == 0 || strcmp(body, s->refused) == 0) return 0;
  a = ops->report(ops->ctx, body, len);
  /* 204: recorded. 400: this body breaks the contract and is never sent again as it is; kept apart from the body
   * recorded, so that a later uncertain send, which forgets the recorded one, never forgets a refusal. */
  if (a.http_status == 204 || a.http_status == 400) {
    memcpy(a.http_status == 204 ? s->reported : s->refused, body, len + 1);
    return save(ops, s) != 0 ? -1 : 0;
  }
  *failed = 1;
  if (s->reported[0]) {
    s->reported[0] = 0;
    if (save(ops, s) != 0) return -1;
  }
  return 0;
}

/* ---- the start-up rule (update.md section 5) ---- */

static int platform_roll_back(const sg_upd_ops *ops);

static sg_upd_outcome start_up(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s) {
  int64_t rolled;
  int r = ops->read_values(ops->ctx, v);
  if (r < 0) return SG_UPD_FAULT;
  if (r == 1 && s->start_done) {
    /* The values were there when this boot's rule ran: gone now, they were lost, and starting over from the running
     * image could lower `confirmed`. A fault, never a first start. */
    ops->log(ops->ctx, "the stored values are gone since this start: nothing is guessed");
    return SG_UPD_FAULT;
  }
  if (r == 1) {
    int64_t c;
    int kind;
    /* No values, but a mark file of this updater's (a rollback record above all) or the switch marker, or one of them
     * that cannot be read: the device has been here before, and the values were lost. A fault, never a first start
     * from the running image (which could confirm an image on trial, or drop lastFailed). */
    sg_upd_marker m;
    int mark = ops->read_confirming(ops->ctx, &c, &kind);
    /* The switch marker too: it is only ever there while `trying` is (or was) stored. */
    int marker = ops->read_marker(ops->ctx, &m);
    if (mark != 1 || marker != 1) {
      ops->log(ops->ctx, "the stored values are gone but a mark or the switch marker of this updater is there: nothing is guessed");
      return SG_UPD_FAULT;
    }
  }
  if (r == 1) {
    /* First start. */
    v->confirmed = dev->image_counter;
    v->trying = -1;
    v->last_failed = -1;
    if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
  }
  if (s->start_done) return SG_UPD_DONE;
  /* The record an active rollback leaves (roll_back below): `rolled-back <counter>`. It is the evidence of that failed
   * trial, and it carries lastResult across the restart, since the session does not outlast it. */
  {
    int64_t c;
    int kind = 0;
    r = ops->read_confirming(ops->ctx, &c, &kind);
    if (r < 0) return SG_UPD_FAULT;
    rolled = r == 0 && kind == SG_UPD_MARK_ROLLED_BACK ? c : -1;
  }
  if (v->trying < 0) {
    int64_t floor = v->last_failed > v->confirmed ? v->last_failed : v->confirmed;
    if (rolled >= 0 && dev->image_counter == rolled) {
      /* The platform started the image this device rolled back from: never confirmed; rolled back again, the record
       * kept until another image runs. */
      ops->log(ops->ctx, "the image this device rolled back from is running again: rolling back again");
      if (set_result(ops, s, "rolled_back") != 0) return SG_UPD_FAULT;
      if (platform_roll_back(ops) != 0) return SG_UPD_FAULT;
      s->restart_pending = 1;
      if (save(ops, s) != 0) return SG_UPD_FAULT;
      if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart after the rollback could not be asked for");
      return SG_UPD_RESTARTED;
    }
    if (dev->image_counter > floor) {
      /* An image put on by hand: confirmed only rises, and only above lastFailed too, so that no path confirms a
       * counter at or below one that failed. It clears lastFailed, which is then below it. */
      v->confirmed = dev->image_counter;
      v->last_failed = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
    } else if (rolled >= 0 && rolled == v->last_failed) {
      /* The first start after this device rolled back: said once. */
      if (set_result(ops, s, "rolled_back") != 0) return SG_UPD_FAULT;
    }
    /* Another image runs: the record has done its work. */
    if (rolled >= 0 && ops->remove_confirming(ops->ctx) != 0) ops->log(ops->ctx, "the rollback record could not be removed");
  } else if (dev->image_counter != v->trying) {
    /* Not the image on trial: the boot target was switched only when the marker says so. */
    sg_upd_marker m;
    char running[SG_UPD_SLOT_MAX];
    /* A rollback this device made for this counter is evidence of the switch by itself, read first: neither the marker
     * nor the platform is needed then. */
    int switched = rolled >= 0 && rolled == v->trying;
    if (!switched) {
      r = ops->read_marker(ops->ctx, &m);
      if (r < 0) return SG_UPD_FAULT;
      if (r == 0) {
        if (ops->running_slot(ops->ctx, running) != 0) return SG_UPD_FAULT;
        switched = m.counter == v->trying && strcmp(m.slot, running) != 0;
      }
    }
    /* The result is kept before the values it goes with: a run stopped between the two finds `trying` still set and
     * decides the same again, never values without their result. */
    if (switched) {
      if (set_result(ops, s, "rolled_back") != 0) return SG_UPD_FAULT;
      v->last_failed = v->trying;
      v->trying = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
      /* One left behind belongs to no attempt: the next one removes it first. */
      marker_step(ops, ops->remove_marker(ops->ctx), "removed after a rollback");
      if (rolled >= 0 && ops->remove_confirming(ops->ctx) != 0) ops->log(ops->ctx, "the rollback record could not be removed");
    } else {
      if (set_result(ops, s, "none") != 0) return SG_UPD_FAULT;
      v->trying = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
    }
  }
  /* Kept before anything else is decided: a second run in this boot that ran the rule again could take the switch
   * of its own attempt for a failed trial. */
  s->start_done = 1;
  return save(ops, s) == 0 ? SG_UPD_DONE : SG_UPD_FAULT;
}

/* ---- confirming a release on trial (update.md section 5) ---- */

/* Steps 2 to 4 of confirming, once a mark-good call returned success (in this run, or in an earlier one that recorded
 * it as `marked-good`). `installed` is kept before the values, so that a run stopped between the two finds the record
 * and `trying` still set, and finishes the same way. */
static sg_upd_outcome confirmed_good(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s) {
  if (set_result(ops, s, "installed") != 0) return SG_UPD_FAULT;
  v->confirmed = v->trying;
  v->trying = -1;
  if (v->last_failed >= 0 && v->last_failed < v->confirmed) v->last_failed = -1;
  if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
  marker_step(ops, ops->remove_marker(ops->ctx), "removed after confirming");
  if (ops->remove_confirming(ops->ctx) != 0) ops->log(ops->ctx, "the confirming mark could not be removed (it names a counter now confirmed)");
  return SG_UPD_DONE;
}

/* Step 1, the mark-good call, and what follows from its answer: success is recorded (`marked-good`) and the
 * confirmation finished; a refusal removes the confirming mark, so that only a new status answer leads to another
 * call; no answer keeps the mark, and the call is made again at the next turn within the trial time. Only a call that
 * returned success counts: the platform reading the slot good is no proof, since a boot path may read a slot new on
 * trial as good (RAUC's U-Boot and GRUB backends do). 1: go on asking; otherwise the outcome. */
static int mark_and_finish(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s, sg_upd_outcome *out) {
  int r = ops->mark_good(ops->ctx);
  if (r == 0) {
    if (ops->write_confirming(ops->ctx, v->trying, SG_UPD_MARK_GOOD) != 0) ops->log(ops->ctx, "the marked-good record could not be written");
    *out = confirmed_good(ops, v, s);
    return 0;
  }
  if (r < 0) {
    ops->log(ops->ctx, "the platform refused to mark the running slot good: a new status answer is needed");
    if (ops->remove_confirming(ops->ctx) != 0) {
      ops->log(ops->ctx, "the confirming mark of a refused mark-good cannot be removed: nothing more is decided in this run");
      *out = SG_UPD_FAULT;
      return 0;
    }
  } else {
    ops->log(ops->ctx, "the mark-good call got no answer: asked again");
  }
  return 1;
}

/* The platform's half of a rollback: the previous slot good and the boot target, the running one bad (`roll_back`).
 * Done only when every one of those calls returned success and the boot target, when it can be read, names a slot
 * other than the running one, so that no restart leads back into the trial. Asked again after 10, 20, 40, 80 and 120
 * seconds; 0 when done, -1 when it never was (the run then ends as a fault, with no restart: the trial watchdog, which
 * needs no bus, is the last line). */
static int platform_roll_back(const sg_upd_ops *ops) {
  uint32_t wait = SG_UPD_TRIAL_RETRY_MIN_S;
  int tries;
  for (tries = 0;; tries++) {
    char next[SG_UPD_SLOT_MAX], running[SG_UPD_SLOT_MAX];
    int r = ops->roll_back(ops->ctx);
    int known = ops->boot_target(ops->ctx, next) == 0 && ops->running_slot(ops->ctx, running) == 0;
    if (r == 0 && (!known || strcmp(next, running) != 0)) return 0;
    ops->log(ops->ctx, r != 0 ? "the rollback was refused or got no answer: asked again"
                              : "the platform still names the trial slot as the next start after the rollback: asked again");
    if (tries == 4) {
      ops->log(ops->ctx, "the rollback did not go through: no restart into the trial image; the next run asks again");
      return -1;
    }
    ops->sleep_s(ops->ctx, wait);
    wait = wait * 2u > SG_UPD_TRIAL_RETRY_MAX_S ? SG_UPD_TRIAL_RETRY_MAX_S : wait * 2u;
  }
}

/* A trial that ran out without a successful mark-good, on a platform that would start the trial slot again or that
 * cannot say: the device rolls back itself. In this order: the record `rolled-back <counter>`, written whole over the
 * confirming mark (from then on no run confirms this trial: every run that finds it finishes the rollback, and the
 * start-up rule takes it as the evidence of a failed trial and carries lastResult across the restart); the platform's
 * half; lastResult and "restart due" in the session; lastFailed with trying emptied; the marker removed; the restart.
 * A record that cannot be written stops everything here, a fault, trying and the marker as they were. A run stopped
 * anywhere after the record finishes the rollback, never a confirmation. */
static sg_upd_outcome roll_back(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s) {
  ops->log(ops->ctx, "the trial time is over and the platform would start this image again, or cannot say: rolling back");
  if (ops->write_confirming(ops->ctx, v->trying, SG_UPD_MARK_ROLLED_BACK) != 0) {
    ops->log(ops->ctx, "the rollback record cannot be written: nothing is rolled back in this run; the next run asks again");
    return SG_UPD_FAULT;
  }
  if (platform_roll_back(ops) != 0) return SG_UPD_FAULT;
  snprintf(s->last_result, sizeof s->last_result, "%s", "rolled_back");
  s->restart_pending = 1;
  if (save(ops, s) != 0) return SG_UPD_FAULT;
  v->last_failed = v->trying;
  v->trying = -1;
  if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
  marker_step(ops, ops->remove_marker(ops->ctx), "removed after a rollback");
  if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart after the rollback could not be asked for");
  return SG_UPD_RESTARTED;
}

static sg_upd_outcome confirm(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s) {
  uint32_t wait = SG_UPD_TRIAL_RETRY_MIN_S;
  for (;;) {
    uint64_t now;
    int64_t c;
    int marked = 0, answered;
    sg_upd_outcome out;
    /* The record of an earlier run: `marked-good` for this counter, the call returned success and only steps 2 to 4
     * are left; `confirming` for it, a status answer was read within the trial time and the call is made again
     * without a new answer. Anything else asks for a status answer. */
    int got = ops->read_confirming(ops->ctx, &c, &marked), has;
    /* A mark that cannot be read is a storage fault, never "no mark": it may be the record of a rollback. */
    if (got < 0) return SG_UPD_FAULT;
    has = got == 0 && c == v->trying;
    if (has && marked == SG_UPD_MARK_GOOD) return confirmed_good(ops, v, s);
    /* A rollback of this trial was decided and not finished (stopped before the restart was kept): finished, never
     * confirmed. */
    if (has && marked == SG_UPD_MARK_ROLLED_BACK) return roll_back(ops, v, s);
    now = ops->now_s(ops->ctx);
    if (has && marked == SG_UPD_MARK_CONFIRMING && now < dev->trial_s) {
      if (!mark_and_finish(ops, v, s, &out)) return out;
      now = ops->now_s(ops->ctx);
    } else if (now < dev->trial_s) {
      answered = ops->status(ops->ctx);
      /* The trial time is judged when the answer is read, not when it was asked for: a 200 read after the deadline
       * comes too late, and the trial has failed as the contract says. */
      now = ops->now_s(ops->ctx);
      if (answered && now < dev->trial_s) {
        s->status_seen = 1;
        /* The mark first, on the disk: from then on a stop repeats the call without a new answer. */
        if (ops->write_confirming(ops->ctx, v->trying, SG_UPD_MARK_CONFIRMING) != 0) {
          /* No call without it: a stop after the call would leave no record that an answer was read in time. Asked
           * again at the next turn, within the trial time. */
          ops->log(ops->ctx, "the confirming mark could not be written: the slot is not marked good yet");
        } else if (!mark_and_finish(ops, v, s, &out)) {
          return out;
        }
        now = ops->now_s(ops->ctx);
      }
    }
    if (now >= dev->trial_s) {
      char next[SG_UPD_SLOT_MAX], running[SG_UPD_SLOT_MAX];
      /* The trial time is over: the device starts again, and the platform returns to the previous image. When the
       * platform names this very slot as the next start (a mark-good that took effect with its reply lost, a boot path
       * that holds the trial slot), or cannot say, a plain restart could only begin the same trial again: the device
       * rolls back itself. */
      if (ops->boot_target(ops->ctx, next) != 0 || ops->running_slot(ops->ctx, running) != 0 || strcmp(next, running) == 0)
        return roll_back(ops, v, s);
      s->restart_pending = 1;
      (void)save(ops, s); /* the restart is asked for either way: the platform returns to the previous image */
      if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart at the end of the trial time could not be asked for");
      return SG_UPD_RESTARTED;
    }
    ops->sleep_s(ops->ctx, (uint32_t)(dev->trial_s - now < wait ? dev->trial_s - now : wait));
    wait = wait * 2u > SG_UPD_TRIAL_RETRY_MAX_S ? SG_UPD_TRIAL_RETRY_MAX_S : wait * 2u;
  }
}

/* ---- waits ---- */

typedef struct {
  uint32_t next_s;
} backoff;

/* 60 seconds, doubling to 10 minutes, each lengthened by up to a quarter at random (update.md section 7). */
static void not_now(const sg_upd_ops *ops, backoff *b) {
  uint32_t base = b->next_s ? b->next_s : SG_UPD_NOT_NOW_MIN_S;
  uint32_t extra = ops->random(ops->ctx) % (base / 4u + 1u);
  ops->sleep_s(ops->ctx, base + extra);
  b->next_s = base * 2u > SG_UPD_NOT_NOW_MAX_S ? SG_UPD_NOT_NOW_MAX_S : base * 2u;
}

/* ---- the download (update.md section 8) ---- */

typedef enum { DL_OK, DL_BAD, DL_ABANDON } dl_result;

typedef enum { ANS_NONE, ANS_TOOK, ANS_BAD, ANS_ABANDON, ANS_NOT_NOW, ANS_WRONG_START } answer_kind;

typedef struct {
  const sg_upd_ops *ops;
  uint64_t size, held;
  int64_t asked; /* the Range start sent, -1: none */
  answer_kind kind;
  int over, write_failed;
} download;

/* "bytes A-B/T", digits only. 0 when it cannot be read. */
static int content_range(const char *text, uint64_t *first, uint64_t *last, uint64_t *total) {
  uint64_t *parts[3];
  const char *p = text;
  int i;
  parts[0] = first;
  parts[1] = last;
  parts[2] = total;
  if (strncmp(p, "bytes ", 6) != 0) return 0;
  p += 6;
  for (i = 0; i < 3; i++) {
    uint64_t v = 0;
    int digits = 0;
    while (*p >= '0' && *p <= '9') {
      if (v > (UINT64_MAX - 9u) / 10u || digits >= 19) return 0;
      v = v * 10u + (uint64_t)(*p - '0');
      digits++;
      p++;
    }
    if (!digits) return 0;
    *parts[i] = v;
    if (i == 0 && *p++ != '-') return 0;
    if (i == 1 && *p++ != '/') return 0;
  }
  return *p == 0 && *first <= *last && *last < *total;
}

static int sink_head(void *ctx, int status, int64_t length, const char *range) {
  download *d = ctx;
  uint64_t first, last, total;
  if (status == 200) {
    if (length < 0 || (uint64_t)length != d->size) { d->kind = ANS_BAD; return 0; }
    /* A 200 to a Range request is the whole file: what was held goes. */
    if (d->held > 0) {
      if (d->ops->part_reset(d->ops->ctx) != 0) { d->kind = ANS_ABANDON; return 0; }
      d->held = 0;
    }
    d->kind = ANS_TOOK;
    return 1;
  }
  if (status == 206) {
    /* In this order: no or an unreadable Content-Range, then the total, then the start. */
    if (!range || !content_range(range, &first, &last, &total)) { d->kind = ANS_BAD; return 0; }
    if (total != d->size) { d->kind = ANS_BAD; return 0; }
    if (first != (d->asked < 0 ? 0u : (uint64_t)d->asked)) { d->kind = ANS_WRONG_START; return 0; }
    /* The bytes from the start to the end of the file, and nothing else. */
    if (last != total - 1u) { d->kind = ANS_BAD; return 0; }
    d->kind = ANS_TOOK;
    return 1;
  }
  if (status == 416) { d->kind = ANS_BAD; return 0; }
  /* 401, 404: abandoned. A redirect is a failure and is not followed. */
  if (status == 401 || status == 404 || (status >= 300 && status < 400)) { d->kind = ANS_ABANDON; return 0; }
  d->kind = ANS_NOT_NOW;
  return 0;
}

static int sink_body(void *ctx, const uint8_t *data, size_t len) {
  download *d = ctx;
  size_t take = len;
  /* Stop at size + 1 bytes: one more is already wrong. */
  if (d->held + len > d->size) {
    take = (size_t)(d->size - d->held);
    d->over = 1;
  }
  if (take && d->ops->part_append(d->ops->ctx, data, take) != 0) {
    d->write_failed = 1;
    return 0;
  }
  d->held += take;
  return !d->over;
}

static dl_result check_whole(const sg_upd_ops *ops, const sg_release_manifest *m, uint64_t held) {
  uint8_t digest[32];
  if (ops->part_sha256(ops->ctx, digest) != 0) return DL_ABANDON;
  return sg_release_artifact_ok(m, held, digest) ? DL_OK : DL_BAD;
}

static dl_result fetch(const sg_upd_ops *ops, const sg_release_manifest *m) {
  static const sg_upd_sink sink = {sink_head, sink_body};
  char sha[65];
  download d;
  backoff b = {0};
  int wrong_starts = 0;
  memset(&d, 0, sizeof d);
  d.ops = ops;
  d.size = m->size;
  sg_hex(sha, m->sha256, 32);
  if (ops->part_open(ops->ctx, sha, &d.held) != 0) {
    ops->log(ops->ctx, "the file to download into cannot be opened: the download is abandoned");
    return DL_ABANDON;
  }
  /* Room for what is still to come, and a margin, or no request at all. */
  if (d.held < d.size && !ops->room_for(ops->ctx, d.size - d.held + SG_UPD_SPACE_MARGIN)) {
    ops->log(ops->ctx, "not enough free space for the release: the download is abandoned");
    return DL_ABANDON;
  }
  for (;;) {
    int whole;
    uint64_t before;
    /* A file already as long as the manifest says is checked before any further request. */
    if (d.held == d.size) return check_whole(ops, m, d.held);
    if (d.held > d.size) {
      if (ops->part_reset(ops->ctx) != 0) return DL_ABANDON;
      d.held = 0;
    }
    d.asked = d.held > 0 ? (int64_t)d.held : -1;
    d.kind = ANS_NONE;
    d.over = d.write_failed = 0;
    before = d.held;
    whole = ops->artifact(ops->ctx, sha, d.asked, &sink, &d);
    if (d.write_failed) {
      ops->log(ops->ctx, "the downloaded bytes cannot be written: the download is abandoned");
      return DL_ABANDON;
    }
    /* Bytes added: the waits start again from the shortest. */
    if (d.held > before) b.next_s = 0;
    switch (d.kind) {
      case ANS_BAD: return DL_BAD;
      case ANS_ABANDON: return DL_ABANDON;
      case ANS_WRONG_START:
        if (++wrong_starts >= 2) return DL_BAD;
        if (ops->part_reset(ops->ctx) != 0) return DL_ABANDON;
        d.held = 0;
        continue;
      case ANS_TOOK:
        wrong_starts = 0;
        if (d.over) return DL_BAD;
        if (whole) {
          /* Complete, as the endpoint says: whatever is held is the file. */
          if (d.held < d.size) return DL_BAD;
          continue;
        }
        not_now(ops, &b); /* cut short: continued after a wait */
        continue;
      case ANS_NOT_NOW:
      case ANS_NONE:
      default:
        not_now(ops, &b);
        continue;
    }
  }
}

/* ---- installing (update.md section 5) ---- */

/* trying emptied after an install that does not go ahead: lastResult none kept first, then trying written, and only then
 * the restart no longer pending. A run stopped on the way still asks for the restart, and the next start finds `trying`
 * with no marker and reports none: the same outcome. */
static sg_upd_outcome give_up_trying(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s) {
  /* The result first when the session can be kept; `trying` is emptied either way: a session that cannot be kept must
   * not leave a device whose boot target never changed on trial until something else restarts it. */
  int kept = set_result(ops, s, "none") == 0;
  v->trying = -1;
  if (ops->write_values(ops->ctx, v) != 0 || !kept) return SG_UPD_FAULT;
  if (s->restart_pending) {
    s->restart_pending = 0;
    if (save(ops, s) != 0) return SG_UPD_FAULT;
  }
  return SG_UPD_DONE;
}

static sg_upd_outcome install(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s, int64_t counter) {
  char slot[SG_UPD_SLOT_MAX], running[SG_UPD_SLOT_MAX];
  sg_upd_marker m;
  int r;
  /* 1. The file to the slot that is not running. */
  r = ops->install(ops->ctx, counter, slot);
  ops->part_remove(ops->ctx);
  if (r != 0 || !sg_upd_slot_ok(slot) || ops->running_slot(ops->ctx, running) != 0 || strcmp(slot, running) == 0) {
    ops->log(ops->ctx, "the installer did not write the other slot");
    return SG_UPD_DONE;
  }
  /* 2. No marker of an earlier attempt (nor a confirming mark: it would name another counter, but none is kept), then
   * trying. */
  if (ops->remove_marker(ops->ctx) != 0 || ops->remove_confirming(ops->ctx) != 0) {
    ops->log(ops->ctx, "the switch marker of an earlier attempt cannot be removed: nothing is switched");
    return SG_UPD_DONE;
  }
  /* "Restart due" is kept before `trying` is stored: a run stopped after storing it (and before the switch) is then
   * followed by a restart, after which the start-up rule empties `trying`; never by runs that find `trying` set on an
   * image that is not on trial, which would ask for nothing until something else restarted the device. A run in this
   * boot that came after the switch asks for the restart and decides nothing. */
  s->restart_pending = 1;
  if (save(ops, s) != 0) {
    s->restart_pending = 0;
    return SG_UPD_FAULT;
  }
  v->trying = counter;
  if (ops->write_values(ops->ctx, v) != 0) {
    sg_upd_values back;
    v->trying = -1;
    /* Read back: when the stored values plainly do not hold `trying`, nothing was switched and nothing needs a restart
     * (a restart for every hint that meets the same storage fault would be a loop): "restart due" is cleared and the
     * attempt ends as one that did not install, so the counter waits its 60 minutes. When they may hold it, or cannot
     * be read, "restart due" stays and the start-up rule of the next start decides from what is there. */
    if (ops->read_values(ops->ctx, &back) == 0 && back.trying != counter) {
      ops->log(ops->ctx, "trying could not be stored: nothing was switched");
      s->restart_pending = 0;
      return save(ops, s) == 0 ? SG_UPD_DONE : SG_UPD_FAULT;
    }
    return SG_UPD_FAULT;
  }
  /* 3. The boot target, for one trial start. A call that failed is checked against what the platform now names as the
   * next start: the switch may have happened and only its reply been lost. */
  r = ops->set_boot_target(ops->ctx, slot);
  if (r != 0) {
    char target[SG_UPD_SLOT_MAX];
    if (ops->boot_target(ops->ctx, target) == 0 && strcmp(target, slot) == 0) {
      ops->log(ops->ctx, "the boot-target call reported no success, but the platform names the new slot: the switch happened");
    } else if (r < 0) {
      ops->log(ops->ctx, "the boot target could not be switched");
      return give_up_trying(ops, v, s);
    } else {
      /* No answer, and the platform does not name the new slot: the call may still take effect. `trying` stays and no
       * marker is written (a marker could record a failed trial that never happened); after the restart the start-up
       * rule finds either the new image (it confirms as usual) or the old one and no marker (trying emptied, none). */
      ops->log(ops->ctx, "the boot-target call got no answer and the platform does not show it done: the next start decides");
      if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart could not be asked for: the next run asks again");
      return SG_UPD_RESTARTED;
    }
  }
  /* 4. The marker, at once. One that cannot be written leaves a failed trial unrecorded, which errs toward retrying. */
  snprintf(m.slot, sizeof m.slot, "%s", slot);
  m.counter = counter;
  marker_step(ops, ops->write_marker(ops->ctx, &m), "written after the switch");
  /* 5. Start again. */
  if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart could not be asked for: the next run asks again");
  return SG_UPD_RESTARTED;
}

/* ---- one attempt (update.md section 6) ---- */

static sg_upd_outcome attempt(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s) {
  uint8_t envelope[SG_RELEASE_ENVELOPE_MAX + 1];
  backoff b = {0};
  sg_upd_answer a;
  sg_release_device rd;
  sg_release_manifest m;
  sg_release_result result;
  dl_result got;
  for (;;) {
    a = ops->release(ops->ctx, envelope, SG_RELEASE_ENVELOPE_MAX);
    if (a.http_status == 200) break;
    if (a.http_status == 204 || a.http_status == 401 || a.http_status == 404) return SG_UPD_DONE;
    not_now(ops, &b);
  }
  rd.family = dev->family;
  rd.model = dev->model;
  rd.format = dev->format;
  rd.confirmed = v->confirmed;
  rd.trying = v->trying;
  rd.last_failed = v->last_failed;
  result = sg_release_check(envelope, a.body_len > SG_RELEASE_ENVELOPE_MAX ? SG_RELEASE_ENVELOPE_MAX + 1 : a.body_len, &rd, dev->keys,
                            dev->key_count, &m);
  if (set_result(ops, s, sg_release_result_code(result)) != 0) return SG_UPD_FAULT;
  if (result != SG_REL_OK) return SG_UPD_DONE;
  got = fetch(ops, &m);
  if (got == DL_BAD) {
    ops->part_remove(ops->ctx);
    return set_result(ops, s, "bad_artifact") == 0 ? SG_UPD_DONE : SG_UPD_FAULT;
  }
  if (got == DL_ABANDON) return SG_UPD_DONE;
  return install(ops, v, s, m.counter);
}

/* 1 while `hint` waits its 60 minutes, or while every slot holds another counter that still waits. */
static int hint_waits(const sg_upd_session *s, int64_t hint, uint64_t now) {
  size_t i, live = 0;
  for (i = 0; i < SG_UPD_WAIT_SLOTS; i++) {
    if (s->wait_counter[i] < 0 || now >= s->wait_until_s[i]) continue;
    if (s->wait_counter[i] == hint) return 1;
    live++;
  }
  return live == SG_UPD_WAIT_SLOTS;
}

/* `hint` waits from now: in its own slot, else a free or expired one. */
static void hint_wait_from(sg_upd_session *s, int64_t hint, uint64_t now) {
  size_t i, at = SG_UPD_WAIT_SLOTS;
  for (i = 0; i < SG_UPD_WAIT_SLOTS && at == SG_UPD_WAIT_SLOTS; i++)
    if (s->wait_counter[i] == hint) at = i;
  for (i = 0; i < SG_UPD_WAIT_SLOTS && at == SG_UPD_WAIT_SLOTS; i++)
    if (s->wait_counter[i] < 0 || now >= s->wait_until_s[i]) at = i;
  if (at == SG_UPD_WAIT_SLOTS) {
    /* Only reached by a run that ignored hint_waits: the slot that frees first is taken. */
    at = 0;
    for (i = 1; i < SG_UPD_WAIT_SLOTS; i++)
      if (s->wait_until_s[i] < s->wait_until_s[at]) at = i;
  }
  s->wait_counter[at] = hint;
  s->wait_until_s[at] = now + SG_UPD_SAME_HINT_WAIT_S;
}

static int hint_wanted(const sg_upd_values *v, int64_t hint) {
  return hint >= 1 && hint <= COUNTER_MAX && v->trying < 0 && hint > v->confirmed && (v->last_failed < 0 || v->last_failed < hint);
}

sg_upd_outcome sg_upd_run(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_session *s) {
  sg_upd_values v;
  sg_upd_outcome out;
  int report_failed = 0;
  /* The device was asked to start again in this boot, or was about to be: nothing is decided before it has. */
  if (s->restart_pending) {
    if (ops->restart(ops->ctx) != 0) ops->log(ops->ctx, "the restart could not be asked for");
    return SG_UPD_RESTARTED;
  }
  out = start_up(ops, dev, &v, s);
  if (out != SG_UPD_DONE) return out;
  if (v.trying >= 0 && dev->image_counter == v.trying) {
    out = confirm(ops, dev, &v, s);
    if (out != SG_UPD_DONE) return out;
  }
  if (report_if_due(ops, dev, &v, s, &report_failed) != 0) return SG_UPD_FAULT;
  for (;;) {
    int64_t hint = ops->hint(ops->ctx);
    uint64_t now = ops->now_s(ops->ctx);
    if (!hint_wanted(&v, hint)) break;
    if (hint_waits(s, hint, now)) break;
    if (!dev->can_ask) {
      ops->log(ops->ctx, "a release is hinted, but without the device's identity or a hub address nothing is asked");
      break;
    }
    out = attempt(ops, dev, &v, s);
    /* After an installation the report waits for the new start: the restart is already asked for. */
    if (out == SG_UPD_RESTARTED || out == SG_UPD_FAULT) return out;
    /* Ended without an installation: the same counter is not asked about for 60 minutes. A hint seen meanwhile is
     * judged now, by the same rules. */
    hint_wait_from(s, hint, ops->now_s(ops->ctx));
    if (save(ops, s) != 0 || report_if_due(ops, dev, &v, s, &report_failed) != 0) return SG_UPD_FAULT;
  }
  return SG_UPD_DONE;
}
