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
  s->wait_counter = -1;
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

static void set_result(const sg_upd_ops *ops, sg_upd_session *s, const char *code) {
  snprintf(s->last_result, sizeof s->last_result, "%s", code);
  ops->save_session(ops->ctx, s);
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
 * whenever one of the seven values changes. One try per run; one not recorded is built afresh at a later run. */
static void report_if_due(const sg_upd_ops *ops, const sg_upd_device *dev, const sg_upd_values *v, sg_upd_session *s) {
  char body[SG_UPD_REPORT_MAX + 1];
  size_t len;
  sg_upd_answer a;
  if (!s->status_seen) {
    if (!ops->status(ops->ctx)) return;
    s->status_seen = 1;
    ops->save_session(ops->ctx, s);
  }
  len = sg_upd_report_body(dev, v, s->last_result, body, sizeof body);
  if (len == 0 || strcmp(body, s->reported) == 0) return;
  a = ops->report(ops->ctx, body, len);
  /* 204: recorded. 400: this body breaks the contract and is never sent again as it is. */
  if (a.http_status == 204 || a.http_status == 400) {
    memcpy(s->reported, body, len + 1);
    ops->save_session(ops->ctx, s);
  }
}

/* ---- the start-up rule (update.md section 5) ---- */

static sg_upd_outcome start_up(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s) {
  int r = ops->read_values(ops->ctx, v);
  if (r < 0) return SG_UPD_FAULT;
  if (r == 1) {
    /* First start. */
    v->confirmed = dev->image_counter;
    v->trying = -1;
    v->last_failed = -1;
    if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
  }
  if (s->start_done) return SG_UPD_DONE;
  if (v->trying < 0) {
    /* An image put on by hand: confirmed only rises. */
    if (dev->image_counter > v->confirmed) {
      v->confirmed = dev->image_counter;
      if (v->last_failed >= 0 && v->last_failed < v->confirmed) v->last_failed = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
    }
  } else if (dev->image_counter != v->trying) {
    /* Not the image on trial: the boot target was switched only when the marker says so. */
    sg_upd_marker m;
    char running[SG_UPD_SLOT_MAX];
    int switched = 0;
    r = ops->read_marker(ops->ctx, &m);
    if (r < 0) return SG_UPD_FAULT;
    if (r == 0) {
      if (ops->running_slot(ops->ctx, running) != 0) return SG_UPD_FAULT;
      switched = m.counter == v->trying && strcmp(m.slot, running) != 0;
    }
    if (switched) {
      v->last_failed = v->trying;
      v->trying = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
      (void)ops->remove_marker(ops->ctx); /* one left behind belongs to no attempt: the next one removes it first */
      set_result(ops, s, "rolled_back");
    } else {
      v->trying = -1;
      if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
      set_result(ops, s, "none");
    }
  }
  s->start_done = 1;
  ops->save_session(ops->ctx, s);
  return SG_UPD_DONE;
}

/* ---- confirming a release on trial (update.md section 5) ---- */

static sg_upd_outcome confirm(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s) {
  uint32_t wait = SG_UPD_TRIAL_RETRY_MIN_S;
  for (;;) {
    uint64_t now = ops->now_s(ops->ctx);
    if (ops->status(ops->ctx)) {
      s->status_seen = 1;
      if (ops->mark_good(ops->ctx) == 0) {
        v->confirmed = v->trying;
        v->trying = -1;
        if (v->last_failed >= 0 && v->last_failed < v->confirmed) v->last_failed = -1;
        if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
        (void)ops->remove_marker(ops->ctx);
        set_result(ops, s, "installed");
        return SG_UPD_DONE;
      }
    }
    now = ops->now_s(ops->ctx);
    if (now >= dev->trial_s) {
      /* The trial time is over: the device starts again, and the platform returns to the previous image. */
      s->restart_pending = 1;
      ops->save_session(ops->ctx, s);
      (void)ops->restart(ops->ctx);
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
  if (ops->part_open(ops->ctx, sha, &d.held) != 0) return DL_ABANDON;
  for (;;) {
    int whole;
    /* A file already as long as the manifest says is checked before any further request. */
    if (d.held == d.size) return check_whole(ops, m, d.held);
    if (d.held > d.size) {
      if (ops->part_reset(ops->ctx) != 0) return DL_ABANDON;
      d.held = 0;
    }
    d.asked = d.held > 0 ? (int64_t)d.held : -1;
    d.kind = ANS_NONE;
    d.over = d.write_failed = 0;
    whole = ops->artifact(ops->ctx, sha, d.asked, &sink, &d);
    if (d.write_failed) return DL_ABANDON;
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

static sg_upd_outcome install(const sg_upd_ops *ops, sg_upd_values *v, sg_upd_session *s, int64_t counter, int *installed) {
  char slot[SG_UPD_SLOT_MAX], running[SG_UPD_SLOT_MAX];
  sg_upd_marker m;
  int r;
  *installed = 0;
  /* 1. The file to the slot that is not running. */
  r = ops->install(ops->ctx, slot);
  ops->part_remove(ops->ctx);
  if (r != 0 || !sg_upd_slot_ok(slot) || ops->running_slot(ops->ctx, running) != 0 || strcmp(slot, running) == 0) return SG_UPD_DONE;
  /* 2. No marker of an earlier attempt, then trying. */
  if (ops->remove_marker(ops->ctx) != 0) return SG_UPD_DONE;
  v->trying = counter;
  if (ops->write_values(ops->ctx, v) != 0) {
    v->trying = -1;
    return SG_UPD_FAULT;
  }
  /* 3. The boot target, for one trial start. */
  if (ops->set_boot_target(ops->ctx, slot) != 0) {
    v->trying = -1;
    if (ops->write_values(ops->ctx, v) != 0) return SG_UPD_FAULT;
    set_result(ops, s, "none");
    return SG_UPD_DONE;
  }
  /* 4. The marker, at once. One that cannot be written leaves a failed trial unrecorded, which errs toward retrying. */
  snprintf(m.slot, sizeof m.slot, "%s", slot);
  m.counter = counter;
  (void)ops->write_marker(ops->ctx, &m);
  /* 5. Start again. */
  s->restart_pending = 1;
  ops->save_session(ops->ctx, s);
  *installed = 1;
  (void)ops->restart(ops->ctx);
  return SG_UPD_RESTARTED;
}

/* ---- one attempt (update.md section 6) ---- */

static sg_upd_outcome attempt(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_values *v, sg_upd_session *s, int *installed) {
  uint8_t envelope[SG_RELEASE_ENVELOPE_MAX + 1];
  backoff b = {0};
  sg_upd_answer a;
  sg_release_device rd;
  sg_release_manifest m;
  sg_release_result result;
  dl_result got;
  *installed = 0;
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
  set_result(ops, s, sg_release_result_code(result));
  if (result != SG_REL_OK) return SG_UPD_DONE;
  got = fetch(ops, &m);
  if (got == DL_BAD) {
    ops->part_remove(ops->ctx);
    set_result(ops, s, "bad_artifact");
    return SG_UPD_DONE;
  }
  if (got == DL_ABANDON) return SG_UPD_DONE;
  return install(ops, v, s, m.counter, installed);
}

static int hint_wanted(const sg_upd_values *v, int64_t hint) {
  return hint >= 1 && hint <= COUNTER_MAX && v->trying < 0 && hint > v->confirmed && (v->last_failed < 0 || v->last_failed < hint);
}

sg_upd_outcome sg_upd_run(const sg_upd_ops *ops, const sg_upd_device *dev, sg_upd_session *s) {
  sg_upd_values v;
  sg_upd_outcome out;
  /* The device was asked to start again in this boot: nothing is decided before it has. */
  if (s->restart_pending) {
    (void)ops->restart(ops->ctx);
    return SG_UPD_RESTARTED;
  }
  out = start_up(ops, dev, &v, s);
  if (out != SG_UPD_DONE) return out;
  if (v.trying >= 0 && dev->image_counter == v.trying) {
    out = confirm(ops, dev, &v, s);
    if (out != SG_UPD_DONE) return out;
  }
  report_if_due(ops, dev, &v, s);
  for (;;) {
    int64_t hint = ops->hint(ops->ctx);
    int installed;
    uint64_t now = ops->now_s(ops->ctx);
    if (!hint_wanted(&v, hint)) break;
    if (hint == s->wait_counter && now < s->wait_until_s) break;
    out = attempt(ops, dev, &v, s, &installed);
    /* After an installation the report waits for the new start: the restart is already asked for. */
    if (out == SG_UPD_RESTARTED || out == SG_UPD_FAULT) return out;
    /* Ended without an installation: the same counter is not asked about for 60 minutes. A hint seen meanwhile is
     * judged now, by the same rules. */
    s->wait_counter = hint;
    s->wait_until_s = ops->now_s(ops->ctx) + SG_UPD_SAME_HINT_WAIT_S;
    ops->save_session(ops->ctx, s);
    report_if_due(ops, dev, &v, s);
  }
  return SG_UPD_DONE;
}
