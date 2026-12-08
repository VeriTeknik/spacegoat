/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The updater's decisions against a fake device: storage, two slots with a one-shot boot target, the hub and a clock,
 * all in memory. A power cut is played by cutting the run at its n-th durable step (a write, a removal, a platform
 * call), for every n, and starting the device again; the new image either comes up or does not (the platform falls
 * back). Whatever the cut, the device ends in the state spec/update.md section 5 gives, and never records a failed
 * trial that did not happen.
 */
#include <setjmp.h>
#include <stdio.h>
#include <string.h>

#include "sg/core.h"
#include "update_flow.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_I(got, want) do { long long g_ = (long long)(got), w_ = (long long)(want); checked++; if (g_ != w_) { failed++; \
  printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #got, g_, w_); } } while (0)

/* spec/vectors/update.json: the envelope `primary-rauc-12` and the artifact `exact` it describes (64 bytes 0x5a). */
static const char ENVELOPE_12[] =
    "{\"manifest\":{\"artifact\":{\"format\":\"rauc-bundle\",\"sha256\":\"cc7321cce5e4409bd8077d58422e1214969059bbd40b4eeb0de0a642f40f7282\",\"size\":64},"
    "\"chipSecurityVersion\":null,\"counter\":12,\"family\":\"gosterge\",\"minSourceCounter\":0,\"model\":\"rpi-display\","
    "\"publishedAt\":\"2026-12-01T09:00:00.000Z\",\"securityFix\":false,\"version\":\"1.4.0\"},"
    "\"signature\":\"ed25519:test-release-primary:TubEEnP953VDMRB7agad83D7HAMercjvNibVpiUF2cmt521MH5DCqlopp-a7fDjmoaYOUoV-ZE9yU4V65PclBA\"}";
static const char SHA_12[] = "cc7321cce5e4409bd8077d58422e1214969059bbd40b4eeb0de0a642f40f7282";
#define SIZE_12 64

static sg_release_key keys[2];

static int b64(char ch) {
  if (ch >= 'A' && ch <= 'Z') return ch - 'A';
  if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
  if (ch >= '0' && ch <= '9') return ch - '0' + 52;
  return ch == '-' ? 62 : ch == '_' ? 63 : -1;
}
static void key_of(sg_release_key *k, const char *id, const char *text) {
  unsigned acc = 0;
  int bits = 0;
  size_t n = 0;
  snprintf(k->key_id, sizeof k->key_id, "%s", id);
  for (; *text && n < 32; text++) {
    acc = (acc << 6) | (unsigned)b64(*text);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      k->public_key[n++] = (uint8_t)(acc >> bits);
    }
  }
}

/* ---- the fake device ---- */

#define ART_MAX 8
typedef struct {
  int status;
  int64_t length;      /* -1: no Content-Length */
  const char *range;   /* NULL: no Content-Range */
  size_t from, to;     /* the bytes of the artifact sent */
  int cut;             /* the connection is lost after them */
} art_answer;

typedef struct {
  /* disk */
  int have_values, values_fault, have_marker;
  int64_t confirming; /* the confirming mark's counter, -1: none */
  int confirming_marked; /* ... rewritten as `marked-good` */
  int platform_says_good; /* the boot path reads every slot good (RAUC's U-Boot and GRUB backends) */
  sg_upd_values values;
  sg_upd_marker marker;
  /* platform: two slots, the counter of the image each holds, the primary one and a one-shot target */
  int64_t slot_counter[2];
  int primary, oneshot, running;
  int fail_boot_target, fail_install;
  /* A platform call whose reply is lost: 1 it took effect, 2 it did not; either way the call returns "no answer". */
  int boot_target_lost, mark_good_lost, fail_mark_good;
  int mark_good_lost_first; /* this many first mark-good calls take effect and lose their reply; then they answer */
  int kill_on_switching_save; /* the program stops at the save that keeps "restart due" (once) */
  int kill_at_marked;         /* 1: stops before `marked-good` is written; 2: right after (once) */
  int fail_write_confirming;  /* writing the confirming mark fails this many times */
  int report_fail;            /* this many reports get 503 */
  int fail_write_rolled;      /* writing the rolled-back record fails */
  int report_400;             /* this many reports get 400 */
  int running_slot_fails;     /* the platform cannot say which slot runs */
  int fail_trying_write;      /* storing trying fails, nothing written */
  int marker_fault;           /* the switch marker cannot be read */
  int confirming_fault;       /* the mark file cannot be read */
  int fail_roll_back;         /* the rollback is refused this many times */
  int roll_back_lost;         /* every rollback gets no answer (and does nothing) */
  int kill_at_rollback_values; /* the program stops right before the rollback's values are written (once) */
  int roll_backs;
  int mark_good_calls;
  int readback_fails; /* the platform cannot say its boot target or the running slot's state */
  int64_t installing; /* the counter of the file handed to install */
  int64_t install_counter; /* the counter install was told, the judged one */
  /* hub */
  int online;
  int release_status[8], release_count, release_calls; /* the answers in turn; past them, `release_default` */
  int release_default;
  art_answer art[ART_MAX];
  int art_count, art_calls;
  int64_t asked[16];
  int reports;
  char last_report[SG_UPD_REPORT_MAX + 1];
  /* the downloaded file */
  uint8_t part[256];
  size_t part_len;
  char part_name[65];
  /* time and the hint */
  uint64_t now;
  uint32_t slept_total, sleeps[32];
  int sleep_count;
  int64_t hint, hint_during_attempt;
  /* power */
  int steps, cut, restarted, outcome_up;
  int cut_fired; /* the cut asked for did happen */
  int kill_only;         /* the cut stops the program, not the power: the next run is in the same boot */
  int offline_after_cut; /* after the cut the hub service is never reached again */
  jmp_buf power;
  sg_upd_session session; /* what was kept: a run starts from it, and only a save changes it */
  enum { SAVE_OK, SAVE_FAILS_START_DONE, SAVE_FAILS_SWITCHING, SAVE_FAILS_CLEARING, SAVE_FAILS_FROM_SWITCHING } save_fault;
  int save_dead;
  int save_failures, boot_target_calls;
  int room;
  uint32_t status_takes;
  int logs;
  char last_log[160];
} world;

static world w;

static void step(void) {
  if (++w.steps == w.cut) {
    w.cut_fired = 1;
    longjmp(w.power, 1);
  }
}

static const char *slot_name(int i) { return i ? "rootfs.1" : "rootfs.0"; }
static int slot_index(const char *name) { return strcmp(name, "rootfs.1") == 0; }

static int f_read_values(void *c, sg_upd_values *v) {
  (void)c;
  if (w.values_fault) return -1;
  if (!w.have_values) return 1;
  *v = w.values;
  return 0;
}
static int f_write_values(void *c, const sg_upd_values *v) {
  (void)c;
  if (w.fail_trying_write && v->trying >= 0 && w.values.trying < 0) return -1;
  if (w.kill_at_rollback_values && v->last_failed >= 0 && v->trying < 0 && w.values.trying >= 0) {
    w.kill_at_rollback_values = 0;
    longjmp(w.power, 1);
  }
  step();
  w.values = *v;
  w.have_values = 1;
  return 0;
}
static int f_read_marker(void *c, sg_upd_marker *m) {
  (void)c;
  if (w.marker_fault) return -1;
  if (!w.have_marker) return 1;
  *m = w.marker;
  return 0;
}
static int f_write_marker(void *c, const sg_upd_marker *m) { (void)c; step(); w.marker = *m; w.have_marker = 1; return 0; }
static int f_remove_marker(void *c) { (void)c; step(); w.have_marker = 0; return 0; }
static int f_read_confirming(void *c, int64_t *n, int *marked) {
  (void)c;
  if (w.confirming_fault) return -1;
  if (w.confirming < 0) return 1;
  *n = w.confirming;
  *marked = w.confirming_marked;
  return 0;
}
static int f_write_confirming(void *c, int64_t n, int marked) {
  int kill = marked == SG_UPD_MARK_GOOD ? w.kill_at_marked : 0;
  (void)c;
  if (marked == SG_UPD_MARK_ROLLED_BACK) {
    step();
    if (w.fail_write_rolled) return -1;
  }
  if (w.fail_write_confirming > 0) {
    w.fail_write_confirming--;
    return -1;
  }
  if (kill == 1) {
    w.kill_at_marked = 0;
    longjmp(w.power, 1);
  }
  w.confirming = n;
  w.confirming_marked = marked;
  if (kill == 2) {
    w.kill_at_marked = 0;
    longjmp(w.power, 1);
  }
  return 0;
}
static int f_remove_confirming(void *c) { (void)c; w.confirming = -1; return 0; }
/* A save fails when it would record the step named by `save_fault`; the kept session then stays as it was. */
static int f_save_session(void *c, const sg_upd_session *s) {
  (void)c;
  if (w.kill_on_switching_save && s->restart_pending && !w.session.restart_pending) {
    w.kill_on_switching_save = 0;
    longjmp(w.power, 1);
  }
  if (w.save_fault == SAVE_FAILS_FROM_SWITCHING && s->restart_pending && !w.session.restart_pending) w.save_dead = 1;
  if (w.save_dead || (w.save_fault == SAVE_FAILS_START_DONE && s->start_done && !w.session.start_done) ||
      (w.save_fault == SAVE_FAILS_SWITCHING && s->restart_pending && !w.session.restart_pending) ||
      (w.save_fault == SAVE_FAILS_CLEARING && !s->restart_pending && w.session.restart_pending)) {
    w.save_failures++;
    return -1;
  }
  w.session = *s;
  return 0;
}
static int f_room_for(void *c, uint64_t bytes) { (void)c; (void)bytes; return w.room; }
static void f_log(void *c, const char *line) {
  (void)c;
  w.logs++;
  snprintf(w.last_log, sizeof w.last_log, "%s", line);
}
static int f_running_slot(void *c, char out[SG_UPD_SLOT_MAX]) {
  (void)c;
  if (w.running_slot_fails) return -1;
  snprintf(out, SG_UPD_SLOT_MAX, "%s", slot_name(w.running));
  return 0;
}
static int f_install(void *c, int64_t counter, char out[SG_UPD_SLOT_MAX]) {
  int other = !w.running;
  (void)c;
  w.install_counter = counter;
  step();
  if (w.fail_install) return -1;
  w.slot_counter[other] = w.installing;
  snprintf(out, SG_UPD_SLOT_MAX, "%s", slot_name(other));
  return 0;
}
static int f_set_boot_target(void *c, const char *slot) {
  (void)c;
  step();
  w.boot_target_calls++;
  if (w.fail_boot_target) return -1;
  if (w.boot_target_lost == 2) return 1;
  w.oneshot = slot_index(slot);
  return w.boot_target_lost ? 1 : 0;
}
static int f_mark_good(void *c) {
  (void)c;
  step();
  w.mark_good_calls++;
  if (w.fail_mark_good) return -1;
  if (w.mark_good_lost == 2) return 1;
  if (w.mark_good_calls <= w.mark_good_lost_first) {
    w.primary = w.running;
    return 1;
  }
  w.primary = w.running;
  return w.mark_good_lost ? 1 : 0;
}
/* The rollback of a trial that ran out: the slot that is not running becomes the primary, no trial set. */
static int f_roll_back(void *c) {
  (void)c;
  step();
  if (w.roll_back_lost) {
    w.roll_backs++;
    return 1;
  }
  w.roll_backs++;
  if (w.fail_roll_back > 0) {
    w.fail_roll_back--;
    return -1;
  }
  w.primary = !w.running;
  w.oneshot = -1;
  return 0;
}
/* What the next start takes: the one-shot target, else the primary. */
static int f_boot_target(void *c, char out[SG_UPD_SLOT_MAX]) {
  (void)c;
  if (w.readback_fails) return -1;
  snprintf(out, SG_UPD_SLOT_MAX, "%s", slot_name(w.oneshot >= 0 ? w.oneshot : w.primary));
  return 0;
}

static int f_restart(void *c) { (void)c; step(); w.restarted = 1; return 0; }
/* A status request takes `status_takes` seconds of the boot clock before its answer is read. */
static int f_status(void *c) {
  (void)c;
  w.now += w.status_takes;
  return w.online;
}
static sg_upd_answer f_release(void *c, uint8_t *buf, size_t cap) {
  sg_upd_answer a = {0, 0};
  int status = w.release_calls < w.release_count ? w.release_status[w.release_calls] : w.release_default;
  (void)c;
  w.release_calls++;
  if (w.hint_during_attempt >= 0) w.hint = w.hint_during_attempt;
  /* A device that keeps asking for the same hint has lost its waits: the test says so instead of hanging. */
  if (w.release_calls > 64) {
    failed++;
    printf("FAIL the release endpoint was asked more than 64 times in one run\n");
    w.hint = -1;
    status = 204;
  }
  a.http_status = status;
  if (status == 200) {
    a.body_len = strlen(ENVELOPE_12) < cap + 1 ? strlen(ENVELOPE_12) : cap + 1;
    memcpy(buf, ENVELOPE_12, a.body_len);
  }
  return a;
}
static sg_upd_answer f_report(void *c, const char *body, size_t len) {
  sg_upd_answer a = {204, 0};
  (void)c;
  if (!w.online) a.http_status = 0;
  if (w.report_fail > 0) {
    w.report_fail--;
    a.http_status = 503;
  } else if (w.report_400 > 0) {
    w.report_400--;
    a.http_status = 400;
  }
  w.reports++;
  memcpy(w.last_report, body, len);
  w.last_report[len] = 0;
  return a;
}
static uint8_t artifact_byte(size_t i) { return i < SIZE_12 ? 0x5a : 0x5b; }
static int f_artifact(void *c, const char *sha, int64_t start, const sg_upd_sink *sink, void *sc) {
  art_answer a;
  char range[64];
  size_t i;
  (void)c;
  CHECK(strcmp(sha, SHA_12) == 0);
  if (w.art_calls < 16) w.asked[w.art_calls] = start;
  if (w.art_calls < w.art_count) {
    a = w.art[w.art_calls];
  } else if (start < 0) {
    art_answer whole = {200, SIZE_12, NULL, 0, SIZE_12, 0};
    a = whole;
  } else {
    art_answer rest = {206, SIZE_12 - start, NULL, (size_t)start, SIZE_12, 0};
    snprintf(range, sizeof range, "bytes %lld-%d/%d", (long long)start, SIZE_12 - 1, SIZE_12);
    rest.range = range;
    a = rest;
  }
  w.art_calls++;
  if (a.status == 0) return 0;
  if (!sink->head(sc, a.status, a.length, a.range)) return !a.cut;
  for (i = a.from; i < a.to; i++) {
    uint8_t b = artifact_byte(i);
    if (!sink->body(sc, &b, 1)) break;
  }
  return !a.cut;
}
static int f_part_open(void *c, const char *sha, uint64_t *held) {
  (void)c;
  if (strcmp(w.part_name, sha) != 0) {
    w.part_len = 0;
    snprintf(w.part_name, sizeof w.part_name, "%s", sha);
  }
  *held = w.part_len;
  return 0;
}
static int f_part_reset(void *c) { (void)c; w.part_len = 0; return 0; }
static int f_part_append(void *c, const uint8_t *d, size_t n) {
  (void)c;
  if (w.part_len + n > sizeof w.part) return -1;
  memcpy(w.part + w.part_len, d, n);
  w.part_len += n;
  return 0;
}
static int f_part_sha256(void *c, uint8_t out[32]) { (void)c; sg_sha256(w.part, w.part_len, out); return 0; }
static void f_part_remove(void *c) { (void)c; w.part_len = 0; w.part_name[0] = 0; }
static uint64_t f_now(void *c) { (void)c; return w.now; }
static void f_sleep(void *c, uint32_t s) {
  (void)c;
  if (w.sleep_count < 32) w.sleeps[w.sleep_count] = s;
  w.sleep_count++;
  w.slept_total += s;
  w.now += s;
}
static uint32_t f_random(void *c) { (void)c; return 0; }
static int64_t f_hint(void *c) { (void)c; return w.hint; }

static const sg_upd_ops ops = {NULL, f_read_values, f_write_values, f_read_marker, f_write_marker, f_remove_marker,
                               f_read_confirming, f_write_confirming, f_remove_confirming,
                               f_save_session, f_running_slot, f_install, f_set_boot_target, f_mark_good, f_boot_target, f_roll_back,
                               f_restart,
                               f_status, f_release, f_report, f_artifact, f_part_open, f_part_reset, f_part_append,
                               f_part_sha256, f_part_remove, f_now, f_sleep, f_random, f_hint, f_room_for, f_log};

/* A device on image 11 in slot 0, its values stored, online, the hub offering release 12 on a hint. */
static void fresh_world(void) {
  memset(&w, 0, sizeof w);
  w.have_values = 1;
  w.values.confirmed = 11;
  w.values.trying = -1;
  w.values.last_failed = -1;
  w.slot_counter[0] = 11;
  w.slot_counter[1] = 9;
  w.primary = 0;
  w.oneshot = -1;
  w.running = 0;
  w.installing = 12;
  w.online = 1;
  w.release_default = 200;
  w.hint = 12;
  w.hint_during_attempt = -1;
  w.confirming = -1;
  w.room = 1;
  sg_upd_session_init(&w.session);
}

static sg_upd_device device(void) {
  sg_upd_device d;
  d.family = "gosterge";
  d.model = "rpi-display";
  d.format = "rauc-bundle";
  d.version = w.slot_counter[w.running] == 12 ? "1.4.0" : "1.3.0";
  d.image_counter = w.slot_counter[w.running];
  d.keys = keys;
  d.key_count = 2;
  d.trial_s = 600;
  d.can_ask = 1;
  return d;
}

/* One run from the kept session: what the run holds in memory and did not save is lost when it ends. */
static sg_upd_outcome run1(const sg_upd_device *d) {
  sg_upd_session s = w.session;
  return sg_upd_run(&ops, d, &s);
}

/* The device starts: a one-shot target is taken once; an image that does not come up falls back to the primary. */
static void boot(void) {
  if (w.oneshot >= 0) {
    w.running = w.outcome_up ? w.oneshot : w.primary;
    w.oneshot = -1;
  } else {
    w.running = w.primary;
  }
  w.now = 0;
  w.restarted = 0;
  sg_upd_session_init(&w.session);
}

/* Runs the device, start after start, until a run ends with nothing more to do. A cut (power lost at step `cut`) or a
 * restart starts it again. After the first start the hub hints at nothing: what is left is the start-up rule. */
static sg_upd_outcome run_device(int cut, int outcome_up) {
  /* Kept in memory across the longjmp of a power cut. */
  volatile sg_upd_outcome out = SG_UPD_DONE;
  volatile int starts;
  w.cut = cut;
  w.outcome_up = outcome_up;
  for (starts = 0; starts < 8; starts++) {
    sg_upd_device d = device();
    if (setjmp(w.power) == 0) {
      out = run1(&d);
      if (out != SG_UPD_RESTARTED) return out;
    } else {
      if (w.offline_after_cut) w.online = 0;
      if (w.kill_only) continue; /* the same boot: the session is what was kept */
    }
    w.hint = -1;
    boot();
  }
  return out;
}

/* ---- the table: every cut, both outcomes ---- */

typedef struct {
  int cut, up;
  int64_t confirmed, trying, last_failed, running;
} row;

static void every_cut(void) {
  /* The durable steps of an uncut install: install, remove marker, store trying, boot target, marker, restart; then
   * on the new image mark good, store confirmed, remove marker (up), or store lastFailed, remove marker (fallback).
   * A cut at n loses step n and everything after it. */
  static const row rows[] = {
      /* trying never stored: nothing happened */
      {1, 1, 11, -1, -1, 11}, {2, 1, 11, -1, -1, 11}, {3, 1, 11, -1, -1, 11},
      {1, 0, 11, -1, -1, 11}, {2, 0, 11, -1, -1, 11}, {3, 0, 11, -1, -1, 11},
      /* trying stored, boot target unchanged: emptied, never a failed trial */
      {4, 1, 11, -1, -1, 11}, {4, 0, 11, -1, -1, 11},
      /* switched, the marker not written: the new image confirms; one that falls back leaves the accepted gap */
      {5, 1, 12, -1, -1, 12}, {5, 0, 11, -1, -1, 11},
      /* switched and marked: the new image confirms, or the trial failed */
      {6, 1, 12, -1, -1, 12}, {6, 0, 11, -1, 12, 11},
      /* up, cut before mark-good: a power cut during the trial is a failed trial */
      {7, 1, 11, -1, 12, 11},
      /* up, marked good before trying cleared: confirms again */
      {8, 1, 12, -1, -1, 12},
      /* up, confirmed stored, marker not removed: a stale marker is harmless */
      {9, 1, 12, -1, -1, 12},
      /* fallback, cut while recording the rollback, or before the marker went */
      {7, 0, 11, -1, 12, 11}, {8, 0, 11, -1, 12, 11},
      /* no cut */
      {0, 1, 12, -1, -1, 12}, {0, 0, 11, -1, 12, 11},
  };
  size_t i;
  for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
    const row *r = &rows[i];
    sg_upd_outcome out;
    fresh_world();
    out = run_device(r->cut, r->up);
    if (out != SG_UPD_DONE || w.values.confirmed != r->confirmed || w.values.trying != r->trying ||
        w.values.last_failed != r->last_failed || w.slot_counter[w.running] != r->running) {
      failed++;
      printf("FAIL cut %d %s: outcome %d, confirmed %lld trying %lld lastFailed %lld running %lld\n", r->cut,
             r->up ? "up" : "fallback", (int)out, (long long)w.values.confirmed, (long long)w.values.trying,
             (long long)w.values.last_failed, (long long)w.slot_counter[w.running]);
    }
    checked++;
  }
  /* The uncut runs, step by step: the steps are the ones the table counts. */
  fresh_world();
  w.cut = 0;
  w.outcome_up = 1;
  CHECK_I(run_device(0, 1), SG_UPD_DONE);
  CHECK_I(w.steps, 9);
  CHECK(strcmp(w.session.last_result, "installed") == 0);
  CHECK(!w.have_marker);
  /* The installer is told the counter of the release judged, so that it refuses a file carrying another. */
  CHECK_I(w.install_counter, 12);
  fresh_world();
  CHECK_I(run_device(0, 0), SG_UPD_DONE);
  CHECK_I(w.steps, 8);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  CHECK(!w.have_marker);
}

/* ---- the start-up rule's evidence, row by row ---- */

static void start_with(int64_t trying, int have_marker, const char *marker_slot, int64_t marker_counter) {
  fresh_world();
  w.hint = -1;
  w.values.trying = trying;
  w.have_marker = have_marker;
  if (have_marker) {
    snprintf(w.marker.slot, sizeof w.marker.slot, "%s", marker_slot);
    w.marker.counter = marker_counter;
  }
}

static void evidence(void) {
  sg_upd_device d;
  /* A marker for another counter is not evidence. */
  start_with(12, 1, "rootfs.1", 10);
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, -1);
  CHECK(strcmp(w.session.last_result, "none") == 0);
  /* A marker naming the running slot is not evidence. */
  start_with(12, 1, "rootfs.0", 12);
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, -1);
  /* The marker for this counter on the other slot is. */
  start_with(12, 1, "rootfs.1", 12);
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.last_failed, 12);
  CHECK(!w.have_marker);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  /* trying empty with a marker left over: nothing changes. */
  start_with(-1, 1, "rootfs.1", 11);
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.last_failed, -1);
  /* The rule runs once per device start: a second run in the same boot infers nothing from the marker. */
  start_with(12, 1, "rootfs.1", 12);
  w.session.start_done = 1;
  d = device();
  run1(&d);
  CHECK_I(w.values.last_failed, -1);
  CHECK_I(w.values.trying, 12);
  /* First start: confirmed is the image's own counter. */
  fresh_world();
  w.have_values = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, -1);
  /* A hand flash raises confirmed and clears a lower lastFailed; a lower image never lowers it. */
  fresh_world();
  w.hint = -1;
  w.values.confirmed = 8;
  w.values.last_failed = 10;
  d = device();
  run1(&d);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.last_failed, -1);
  fresh_world();
  w.hint = -1;
  w.values.confirmed = 15;
  d = device();
  run1(&d);
  CHECK_I(w.values.confirmed, 15);
  /* Storage that cannot be read is a fault, never a first start. */
  fresh_world();
  w.values_fault = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.release_calls, 0);
}

/* ---- attempts ---- */

static void boot_target_fails(void) {
  sg_upd_device d;
  fresh_world();
  w.fail_boot_target = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, -1);
  CHECK(!w.have_marker);
  CHECK(!w.restarted);
  CHECK(strcmp(w.session.last_result, "none") == 0);
  CHECK(strstr(w.last_report, "\"lastResult\":\"none\"") != NULL);
  /* The attempt ended without an installation: the same counter waits 60 minutes. */
  CHECK_I(w.release_calls, 1);
  w.now += SG_UPD_SAME_HINT_WAIT_S - 1;
  run1(&d);
  CHECK_I(w.release_calls, 1);
  w.now += 1;
  run1(&d);
  CHECK_I(w.release_calls, 2);
}

static void hint_rules(void) {
  sg_upd_device d;
  /* On trial nothing is asked: every envelope would be busy. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[0] = 11;
  w.online = 0;
  w.hint = 13;
  w.session.start_done = 1; /* the rule already ran in this boot */
  d = device();
  d.trial_s = 0;
  run1(&d);
  CHECK_I(w.release_calls, 0);
  {
    sg_release_device rd = {"gosterge", "rpi-display", "rauc-bundle", 11, 12, -1};
    sg_release_manifest m;
    CHECK_I(sg_release_check((const uint8_t *)ENVELOPE_12, strlen(ENVELOPE_12), &rd, keys, 2, &m), SG_REL_BUSY);
  }
  /* A hint not above confirmed, or at or below lastFailed, asks nothing. */
  fresh_world();
  w.hint = 11;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 0);
  fresh_world();
  w.values.last_failed = 12;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 0);
  /* A 204 ends the attempt; the same counter waits, another counter is asked about at once. */
  fresh_world();
  w.release_default = 204;
  w.hint_during_attempt = 13; /* seen during the attempt: it starts nothing until the attempt ends */
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 2); /* 12, then 13 once the first ended; then 13 waits as well */
  CHECK_I(w.session.wait_counter[0], 12);
  CHECK_I(w.session.wait_counter[1], 13);
  CHECK_I(w.slept_total, 0);
}

static void not_now(void) {
  sg_upd_device d;
  /* 429, 503, anything else or no answer keep the attempt open: asked again after 60, 120, 240, 480, 600 s. */
  fresh_world();
  w.release_status[0] = 429;
  w.release_status[1] = 503;
  w.release_status[2] = 500;
  w.release_status[3] = 0;
  w.release_status[4] = 429;
  w.release_status[5] = 429;
  w.release_count = 6;
  w.release_default = 204;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 7);
  CHECK_I(w.sleep_count, 6);
  CHECK_I(w.sleeps[0], 60);
  CHECK_I(w.sleeps[1], 120);
  CHECK_I(w.sleeps[2], 240);
  CHECK_I(w.sleeps[3], 480);
  CHECK_I(w.sleeps[4], 600);
  CHECK_I(w.sleeps[5], 600);
  /* 401 and 404 end it. */
  fresh_world();
  w.release_status[0] = 401;
  w.release_count = 1;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 1);
  CHECK_I(w.values.trying, -1);
}

static void download(void) {
  sg_upd_device d;
  /* A cut transfer goes on from the first byte not held; a 206 is checked; the file is checked when it is whole. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    w.art[0] = a0;
    w.art_count = 1;
  }
  w.outcome_up = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.art_calls, 2);
  CHECK_I(w.asked[0], -1);
  CHECK_I(w.asked[1], 20);
  CHECK_I(w.values.trying, 12);
  /* A 206 whose total is not the size is bad_artifact, and the file goes. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 44, "bytes 20-64/65", 20, 64, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  CHECK_I(w.part_len, 0);
  CHECK_I(w.values.trying, -1);
  /* A 206 without Content-Range, or one that cannot be read, is bad_artifact. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 44, NULL, 20, 64, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  run1(&d);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 44, "bytes 20-63", 20, 64, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  run1(&d);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  /* A start other than asked: discard and start from 0; twice in a row is bad_artifact. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 54, "bytes 10-63/64", 10, 64, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.asked[2], -1);
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 54, "bytes 10-63/64", 10, 64, 0};
    art_answer a2 = {206, 54, "bytes 10-63/64", 10, 64, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art[2] = a2;
    w.art_count = 3;
  }
  d = device();
  run1(&d);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  /* A 200 without a Content-Length equal to the size, a 416, or more bytes than the size: bad_artifact. */
  {
    static const art_answer bad[] = {{200, -1, NULL, 0, SIZE_12, 0}, {200, SIZE_12 + 1, NULL, 0, SIZE_12 + 1, 0},
                                     {416, -1, "bytes */64", 0, 0, 0}, {200, SIZE_12, NULL, 0, SIZE_12 + 1, 0}};
    size_t i;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
      fresh_world();
      w.art[0] = bad[i];
      w.art_count = 1;
      d = device();
      run1(&d);
      CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
      CHECK_I(w.values.trying, -1);
    }
  }
  /* A whole answer shorter than the size is bad_artifact; the same bytes cut short are continued. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 0};
    w.art[0] = a0;
    w.art_count = 1;
  }
  d = device();
  run1(&d);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  /* A file already whole is checked before any request. */
  fresh_world();
  snprintf(w.part_name, sizeof w.part_name, "%s", SHA_12);
  memset(w.part, 0x5a, SIZE_12);
  w.part_len = SIZE_12;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.art_calls, 0);
  /* A whole file with other bytes is bad_artifact, and no request is made for it either. */
  fresh_world();
  snprintf(w.part_name, sizeof w.part_name, "%s", SHA_12);
  memset(w.part, 0x5b, SIZE_12);
  w.part_len = SIZE_12;
  d = device();
  run1(&d);
  CHECK_I(w.art_calls, 0);
  CHECK(strcmp(w.session.last_result, "bad_artifact") == 0);
  /* A 200 to a Range request replaces what was held. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {200, SIZE_12, NULL, 0, SIZE_12, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.part_len, 0); /* handed to the installer, then removed */
  /* 401 or 404 abandons the download: no result, the attempt ends. */
  fresh_world();
  {
    art_answer a0 = {404, -1, NULL, 0, 0, 0};
    w.art[0] = a0;
    w.art_count = 1;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK(strcmp(w.session.last_result, "ok") == 0);
  CHECK_I(w.values.trying, -1);
  /* 503 or no answer: wait and continue. */
  fresh_world();
  {
    art_answer a0 = {503, -1, NULL, 0, 0, 0};
    art_answer a1 = {0, -1, NULL, 0, 0, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art_count = 2;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.sleep_count, 2);
  CHECK_I(w.sleeps[0], 60);
  CHECK_I(w.sleeps[1], 120);
}

static void trial(void) {
  sg_upd_device d;
  /* A release on trial that cannot read a status within the trial time asks for a restart; the platform falls back. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK(w.now >= 600 && w.now < 600 + SG_UPD_TRIAL_RETRY_MAX_S);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.primary, 0);
  /* Read in time: confirmed, reported as installed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.primary, 1);
  CHECK(strcmp(w.last_report,
               "{\"confirmed\":12,\"family\":\"gosterge\",\"lastFailed\":null,\"lastResult\":\"installed\","
               "\"model\":\"rpi-display\",\"trying\":null,\"version\":\"1.4.0\"}") == 0);
}

static void reports(void) {
  sg_upd_device d;
  /* Sent after the first status answer, then only when one of the seven values changes. */
  fresh_world();
  w.hint = -1;
  d = device();
  run1(&d);
  CHECK_I(w.reports, 1);
  CHECK(strcmp(w.last_report,
               "{\"confirmed\":11,\"family\":\"gosterge\",\"lastFailed\":null,\"lastResult\":\"none\","
               "\"model\":\"rpi-display\",\"trying\":null,\"version\":\"1.3.0\"}") == 0);
  run1(&d);
  CHECK_I(w.reports, 1);
  /* No status answer since the start: no report. */
  fresh_world();
  w.hint = -1;
  w.online = 0;
  d = device();
  run1(&d);
  CHECK_I(w.reports, 0);
}

/* ---- the session must be kept where it guards a decision ---- */

static void session_saves(void) {
  sg_upd_device d;
  /* The start-up rule's "done in this boot" cannot be kept: nothing more is decided, nothing is asked. */
  fresh_world();
  w.save_fault = SAVE_FAILS_START_DONE;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.release_calls, 0);
  CHECK(w.save_failures > 0);
  /* "Switching" cannot be kept before the boot-target call: the call is not made, trying is emptied, no marker. */
  fresh_world();
  w.save_fault = SAVE_FAILS_SWITCHING;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.boot_target_calls, 0);
  CHECK_I(w.values.trying, -1);
  CHECK(!w.have_marker);
  CHECK_I(w.oneshot, -1);
  CHECK(!w.restarted);
  /* ... and a second run in the same boot records no failed trial. */
  w.save_fault = SAVE_OK;
  w.hint = -1;
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.last_failed, -1);
  CHECK_I(w.values.confirmed, 11);
  /* The boot-target call failed and "switching" cannot be cleared: a fault, trying already emptied. */
  fresh_world();
  w.fail_boot_target = 1;
  w.save_fault = SAVE_FAILS_CLEARING;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.values.trying, -1);
  CHECK(!w.have_marker);
  /* "Switching" is kept before the boot-target call: a run killed right after it asks for the restart, and the marker
   * rule (not this run) decides at the next start. */
  fresh_world();
  w.session.start_done = 1;
  w.session.restart_pending = 1;
  w.values.trying = 12;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK(w.restarted);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.values.last_failed, -1);
}

/* ---- what the run cannot do is said, and nothing is started ---- */

static void cannot_ask(void) {
  sg_upd_device d;
  /* No identity or no hub address: a hint starts no attempt, and that is said. */
  fresh_world();
  d = device();
  d.can_ask = 0;
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.release_calls, 0);
  CHECK(w.logs >= 1);
  CHECK_I(w.session.wait_counter[0], -1);
  /* The marker results that are not acted on are logged: here a marker that cannot be written. */
}

static int f_write_marker_fails(void *c, const sg_upd_marker *m) { (void)c; (void)m; step(); return -1; }

static void marker_logged(void) {
  sg_upd_ops failing = ops;
  sg_upd_device d;
  sg_upd_session s;
  fresh_world();
  failing.write_marker = f_write_marker_fails;
  d = device();
  s = w.session;
  CHECK_I(sg_upd_run(&failing, &d, &s), SG_UPD_RESTARTED);
  CHECK(w.logs >= 1 && strstr(w.last_log, "marker") != NULL);
}

static void space_and_backoff(void) {
  sg_upd_device d;
  /* Not enough room for the file: no request for it, the download is abandoned and said so. */
  fresh_world();
  w.room = 0;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.art_calls, 0);
  CHECK_I(w.values.trying, -1);
  CHECK(w.logs >= 1);
  /* Bytes added reset the wait: a cut that made progress waits 60 s again; one that made none doubles. */
  fresh_world();
  {
    art_answer a0 = {200, SIZE_12, NULL, 0, 20, 1};
    art_answer a1 = {206, 44, "bytes 20-63/64", 20, 40, 1};
    art_answer a2 = {503, -1, NULL, 0, 0, 0};
    w.art[0] = a0;
    w.art[1] = a1;
    w.art[2] = a2;
    w.art_count = 3;
  }
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.sleep_count, 3);
  CHECK_I(w.sleeps[0], 60);
  CHECK_I(w.sleeps[1], 60);
  CHECK_I(w.sleeps[2], 120);
}

/* ---- round 2: the trial deadline at the answer, and the wait per counter ---- */

static void late_confirm(void) {
  sg_upd_device d;
  /* The status request starts before the deadline and its 200 is read after it: the trial has failed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.status_takes = 30;
  d = device();
  d.trial_s = 600;
  w.now = 590;
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.primary, 0); /* never marked good */
  /* Read in time it confirms. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.status_takes = 5;
  d = device();
  w.now = 590;
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 12);
}

static void alternating_hints(void) {
  sg_upd_device d;
  /* 12, then 13, then 12 again within 60 minutes: the second 12 asks nothing. */
  fresh_world();
  w.release_default = 204;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 1);
  w.hint = 13;
  w.now += 60;
  run1(&d);
  CHECK_I(w.release_calls, 2);
  w.hint = 12;
  w.now += 60;
  run1(&d);
  CHECK_I(w.release_calls, 2);
  w.hint = 13;
  run1(&d);
  CHECK_I(w.release_calls, 2);
  /* Each counter's own 60 minutes: 12 waits until its own end. */
  w.hint = 12;
  w.now = SG_UPD_SAME_HINT_WAIT_S + 1;
  run1(&d);
  CHECK_I(w.release_calls, 3);
  /* Many counters in turn: at most SG_UPD_WAIT_SLOTS are asked about within an hour, whatever the hub hints. */
  fresh_world();
  w.release_default = 204;
  d = device();
  {
    int64_t c;
    int round;
    for (round = 0; round < 3; round++)
      for (c = 12; c < 12 + 2 * SG_UPD_WAIT_SLOTS; c++) {
        w.hint = c;
        w.now += 1;
        run1(&d);
      }
  }
  CHECK_I(w.release_calls, SG_UPD_WAIT_SLOTS);
}

/* ---- round 3: replies lost on the way back, a program stopped between two writes ---- */

static void lost_replies(void) {
  sg_upd_device d;
  /* The boot-target call took effect and its reply was lost: the platform names the new slot, so the switch happened,
   * the marker is written and the device starts again; the new image confirms. */
  fresh_world();
  w.boot_target_lost = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.values.trying, 12);
  CHECK(w.have_marker && w.marker.counter == 12 && strcmp(w.marker.slot, "rootfs.1") == 0);
  CHECK(w.restarted);
  w.hint = -1;
  w.outcome_up = 1;
  boot();
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 12);
  CHECK(strcmp(w.session.last_result, "installed") == 0);
  /* ... and when that image falls back, it is recorded as a failed trial. */
  fresh_world();
  w.boot_target_lost = 1;
  d = device();
  run1(&d);
  w.hint = -1;
  w.outcome_up = 0;
  boot();
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.last_failed, 12);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  /* No reply, and the platform cannot say: trying stays, no marker, the restart decides. Whichever image then starts,
   * nothing is confirmed without a status answer and no failed trial is recorded. */
  {
    int took;
    for (took = 1; took <= 2; took++) {
      fresh_world();
      w.boot_target_lost = took;
      w.readback_fails = 1;
      d = device();
      CHECK_I(run1(&d), SG_UPD_RESTARTED);
      CHECK_I(w.values.trying, 12);
      CHECK(!w.have_marker);
      CHECK(w.restarted);
      w.readback_fails = 0;
      w.hint = -1;
      w.outcome_up = 1;
      boot();
      d = device();
      CHECK_I(run1(&d), SG_UPD_DONE);
      CHECK_I(w.values.trying, -1);
      CHECK_I(w.values.last_failed, -1);
      CHECK_I(w.values.confirmed, took == 1 ? 12 : 11);
      CHECK(strcmp(w.session.last_result, took == 1 ? "installed" : "none") == 0);
    }
  }
  /* A refusal the platform answered, and the slot not named: given up as before, no restart. */
  fresh_world();
  w.fail_boot_target = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK(!w.restarted);
  CHECK_I(w.values.trying, -1);
  /* Mark good took effect and its reply was lost: nothing is concluded from the slot reading good. The call is made
   * again without a new status answer, and the confirmation is finished only once a call returns success. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.mark_good_lost_first = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.mark_good_calls, 2);
  CHECK_I(w.values.confirmed, 12);
  CHECK(strcmp(w.session.last_result, "installed") == 0);
  /* Every reply lost, the slot reading good all along (a boot path that reads a trial slot good): never confirmed;
   * the trial time runs out and the device restarts. */
  {
    int took;
    for (took = 1; took <= 2; took++) {
      fresh_world();
      w.values.trying = 12;
      w.slot_counter[1] = 12;
      w.running = 1;
      w.hint = -1;
      w.platform_says_good = 1;
      w.mark_good_lost = took;
      d = device();
      /* A call that took effect made the platform start this slot next: the device rolls back itself (the previous
       * slot good and the boot target), records the failed trial, then restarts. One that did not: the restart alone
       * returns to the previous image, and the start-up rule records it there. Never confirmed. */
      CHECK_I(run1(&d), SG_UPD_RESTARTED);
      CHECK(w.restarted);
      CHECK_I(w.roll_backs, took == 1 ? 1 : 0);
      CHECK_I(w.values.confirmed, 11);
      CHECK(w.mark_good_calls > 1);
      if (took == 1) {
        CHECK_I(w.values.trying, -1);
        CHECK_I(w.values.last_failed, 12);
        CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
        CHECK(!w.have_marker && w.confirming == 12 && w.confirming_marked == SG_UPD_MARK_ROLLED_BACK);
        CHECK_I(w.primary, 0);
      } else {
        CHECK_I(w.values.trying, 12);
      }
      /* The next start is the previous image, which stays: 11 confirmed, 12 failed. */
      w.hint = -1;
      boot();
      d = device();
      CHECK_I(run1(&d), SG_UPD_DONE);
      CHECK_I(w.slot_counter[w.running], 11);
      CHECK_I(w.values.confirmed, 11);
      CHECK_I(w.values.last_failed, took == 1 ? 12 : -1);
      /* The result reaches the hub after the restart, the session being new: the rollback record carried it. */
      if (took == 1) {
        CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
        CHECK(strstr(w.last_report, "\"lastResult\":\"rolled_back\"") != NULL && strstr(w.last_report, "\"lastFailed\":12") != NULL);
        CHECK_I(w.confirming, -1);
      }
    }
  }
  /* The rollback refused at first: asked again after a wait, and the restart comes only once it went through. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.mark_good_lost = 1;
  w.fail_roll_back = 2;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.roll_backs, 3);
  CHECK_I(w.values.last_failed, 12);
  CHECK_I(w.primary, 0);
  /* Refused every time: no restart into the trial image, nothing confirmed, a fault (the next run asks again); never
   * a quiet end with the trial unconfirmed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.mark_good_lost = 1;
  w.fail_roll_back = 1000;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK(!w.restarted);
  CHECK_I(w.roll_backs, 5);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.values.confirmed, 11);
  CHECK(w.logs >= 1 && strstr(w.last_log, "rollback") != NULL);
}

static void confirm_from_platform(void) {
  sg_upd_device d;
  /* Power lost after mark good and before confirmed was stored (cut 8), and no status answer ever again: the next
   * start finishes the confirmation from the slot's good state. */
  fresh_world();
  w.offline_after_cut = 1;
  CHECK_I(run_device(8, 1), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.values.trying, -1);
  CHECK(!w.have_marker);
  CHECK(strcmp(w.session.last_result, "installed") == 0);
  CHECK_I(w.slot_counter[w.running], 12);
  /* A slot on trial that is not good is never confirmed that way: without an answer it restarts at the trial's end. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.values.trying, 12);
}

/* The program stopped (not the power) at every durable step and run again in the same boot: the values and lastResult
 * end as an uncut run leaves them, so a report never carries a result the values do not go with. */
static void killed_between_writes(void) {
  int cut, up;
  for (up = 0; up <= 1; up++) {
    for (cut = 1; cut <= 9; cut++) {
      sg_upd_outcome out;
      /* Stopped at storing trying (3: "restart due" is kept before it) or at the boot-target call (4) the switch never
       * happened; stopped before the marker (5), a fall back is the
       * accepted unrecorded trial: both end with nothing changed and lastResult none. */
      int nothing = cut == 3 || cut == 4 || (cut == 5 && !up);
      const char *result = nothing ? "none" : up ? "installed" : "rolled_back";
      char said[48];
      snprintf(said, sizeof said, "\"lastResult\":\"%s\"", result);
      fresh_world();
      w.kill_only = 1;
      out = run_device(cut, up);
      if (out != SG_UPD_DONE || w.values.confirmed != (up && !nothing ? 12 : 11) || w.values.trying != -1 ||
          w.values.last_failed != (up || nothing ? -1 : 12) || strcmp(w.session.last_result, result) != 0 ||
          strstr(w.last_report, said) == NULL) {
        failed++;
        printf("FAIL killed at %d %s: outcome %d, confirmed %lld trying %lld lastFailed %lld lastResult %s report %s\n", cut,
               up ? "up" : "fallback", (int)out, (long long)w.values.confirmed, (long long)w.values.trying,
               (long long)w.values.last_failed, w.session.last_result, w.last_report);
      }
      checked++;
    }
  }
}

static void lost_values(void) {
  sg_upd_device d;
  /* The values disappear after this boot's start-up rule ran: a fault, never a first start that would lower confirmed. */
  fresh_world();
  w.values.confirmed = 15;
  w.session.start_done = 1;
  w.have_values = 0;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK(!w.have_values);
  CHECK_I(w.release_calls, 0);
}

/* The confirming mark lets a run skip a new status answer, never a mark-good call that returned success: confirmed is
 * stored only after such a call, in this run or in one recorded as `marked-good`. The slot reading good is never read. */
static void confirming_mark(void) {
  sg_upd_device d;
  /* The slot reads good, no mark: a status answer is still needed; without one the trial ends in a restart. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.mark_good_calls, 0);
  /* ... and with an answer it confirms as usual; the mark is written before the call and removed after. */
  w.online = 1;
  boot();
  w.running = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.confirming, -1);
  /* Killed after the mark was written and before (or during) the call: the next run calls mark-good again with no new
   * answer, and finishes on its success. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.confirming = 12;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.mark_good_calls, 1);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.confirming, -1);
  CHECK(strcmp(w.session.last_result, "installed") == 0);
  /* ... and with that call's reply lost every time, the slot reading good: never confirmed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.mark_good_lost = 1;
  w.confirming = 12;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.roll_backs, 1);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.last_failed, 12);
  /* `marked-good` for this counter: the call returned success in an earlier run; finished with no call and no answer. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.primary = 1;
  w.confirming = 12;
  w.confirming_marked = 1;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.mark_good_calls, 0);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.confirming, -1);
  /* A mark (either form) for another counter is ignored: a status answer is needed. */
  {
    int m;
    for (m = 0; m <= 1; m++) {
      fresh_world();
      w.values.trying = 12;
      w.slot_counter[1] = 12;
      w.running = 1;
      w.platform_says_good = 1;
      w.confirming = 10;
      w.confirming_marked = m;
      w.online = 0;
      w.hint = -1;
      d = device();
      CHECK_I(run1(&d), SG_UPD_RESTARTED);
      CHECK_I(w.values.confirmed, 11);
      CHECK_I(w.mark_good_calls, 0);
    }
  }
  /* Killed after a refused call (the mark still `confirming`): the next run's call is refused again, the mark goes, and
   * only a new status answer leads to another call. Offline, nothing is confirmed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.fail_mark_good = 1;
  w.confirming = 12;
  w.online = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.mark_good_calls, 1);
  CHECK_I(w.confirming, -1);
  CHECK_I(w.values.confirmed, 11);
  /* A refused call after a status answer, the slot reading good: nothing is confirmed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.fail_mark_good = 1;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.trying, 12);
  /* The read-backs failing and then working change nothing: they are not consulted to confirm. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.platform_says_good = 1;
  w.readback_fails = 1;
  w.mark_good_lost = 1;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.roll_backs, 1);
  w.readback_fails = 0;
  boot();
  w.running = 1; /* the boot path started the trial image again all the same */
  d = device();
  /* Never confirmed: rolled back again, the record kept while that image runs. */
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.roll_backs, 2);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.last_failed, 12);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  CHECK(w.confirming == 12 && w.confirming_marked == SG_UPD_MARK_ROLLED_BACK);
  /* An install removes a mark left over. */
  fresh_world();
  w.confirming = 9;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.confirming, -1);
}

/* A session that cannot be kept from the boot-target step on: the call is not made and trying is still emptied on the
 * disk, so the device is not left on trial with a boot target that never changed. */
static void session_store_dies(void) {
  sg_upd_device d;
  fresh_world();
  w.save_fault = SAVE_FAILS_FROM_SWITCHING;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.boot_target_calls, 0);
  CHECK_I(w.values.trying, -1);
  CHECK(!w.have_marker);
}

/* ---- round 4 ---- */

/* Stopped at the save that keeps "restart due", with the install done: nothing was stored as on trial, and a run in
 * the same boot goes on (before, `trying` was stored first and such a stop left the device asking for nothing until
 * something else restarted it). */
static void stopped_before_switching(void) {
  fresh_world();
  w.kill_only = 1;
  w.kill_on_switching_save = 1;
  CHECK_I(run_device(0, 1), SG_UPD_DONE);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.confirmed, 12);
  CHECK_I(w.slot_counter[w.running], 12);
}

/* The confirming mark cannot be written: the slot is not marked good (a stop after the call would leave no record that
 * an answer was read in time); the next turn writes it and calls. */
static void confirming_write_fails(void) {
  sg_upd_device d;
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.fail_write_confirming = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.mark_good_calls, 1);
  CHECK_I(w.values.confirmed, 12);
  CHECK(w.sleep_count >= 1);
  /* Never written within the trial time: never called, never confirmed. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.fail_write_confirming = 1000;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.mark_good_calls, 0);
  CHECK_I(w.values.confirmed, 11);
}

/* Stopped around `marked-good`: before it is written the next run calls mark-good again; after, it only stores. */
static void stopped_around_marked_good(void) {
  int when;
  for (when = 1; when <= 2; when++) {
    fresh_world();
    w.values.trying = 12;
    w.slot_counter[1] = 12;
    w.running = 1;
    w.hint = -1;
    w.kill_only = 1;
    w.kill_at_marked = when;
    CHECK_I(run_device(0, 1), SG_UPD_DONE);
    CHECK_I(w.mark_good_calls, when == 1 ? 2 : 1);
    CHECK_I(w.values.confirmed, 12);
    CHECK_I(w.confirming, -1);
  }
}

/* A report that is not acknowledged: one try in a run, and its body no longer counts as recorded. */
static void unacknowledged_reports(void) {
  sg_upd_device d;
  /* Acknowledged with lastResult none; then a body with another result gets 503 (the hub may still have kept it);
   * back at the acknowledged values, the report is sent again. */
  fresh_world();
  w.hint = -1;
  d = device();
  run1(&d);
  CHECK_I(w.reports, 1);
  snprintf(w.session.last_result, sizeof w.session.last_result, "%s", "malformed");
  w.report_fail = 1;
  run1(&d);
  CHECK_I(w.reports, 2);
  snprintf(w.session.last_result, sizeof w.session.last_result, "%s", "none");
  run1(&d);
  CHECK_I(w.reports, 3);
  CHECK(strstr(w.last_report, "\"lastResult\":\"none\"") != NULL);
  /* Reports refused for a whole run of several attempts: tried once in that run. */
  fresh_world();
  w.release_default = 204;
  w.hint_during_attempt = 13;
  w.report_fail = 100;
  d = device();
  run1(&d);
  CHECK_I(w.release_calls, 2);
  CHECK_I(w.reports, 1);
}

/* ---- round 5 ---- */

static void rollback_when_unknown(void) {
  sg_upd_device d;
  /* The boot target cannot be read at the end of the trial: no plain restart, the rollback is made. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.online = 0;
  w.readback_fails = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK_I(w.roll_backs, 1);
  CHECK_I(w.values.last_failed, 12);
  /* ... and when it gets no answer either (a dead bus): no restart at all, a fault; the trial watchdog is left. */
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.online = 0;
  w.readback_fails = 1;
  w.roll_back_lost = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK(!w.restarted);
  CHECK_I(w.roll_backs, 5);
  CHECK_I(w.values.trying, 12);
  CHECK_I(w.values.confirmed, 11);
}

/* Stopped right before the rollback's values are written: "restart due" was kept first, so the next run restarts, and
 * the start-up rule on the previous image records the failed trial from the rollback record; the report says so. */
static void stopped_in_rollback(void) {
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.hint = -1;
  w.online = 0;
  w.primary = 1; /* the platform names the trial slot as the next start */
  w.kill_only = 1;
  w.kill_at_rollback_values = 1;
  w.outcome_up = 0;
  {
    sg_upd_device d = device();
    if (setjmp(w.power) == 0) run1(&d);
  }
  CHECK_I(w.values.trying, 12);
  CHECK(w.session.restart_pending);
  CHECK(w.confirming == 12 && w.confirming_marked == SG_UPD_MARK_ROLLED_BACK);
  {
    sg_upd_device d = device();
    CHECK_I(run1(&d), SG_UPD_RESTARTED);
  }
  w.online = 1;
  boot();
  {
    sg_upd_device d = device();
    CHECK_I(run1(&d), SG_UPD_DONE);
  }
  CHECK_I(w.slot_counter[w.running], 11);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, 12);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  CHECK(strstr(w.last_report, "\"lastResult\":\"rolled_back\"") != NULL);
  CHECK_I(w.confirming, -1);
}

/* ---- round 6 ---- */

/* A trial that ran out on a platform naming the trial slot next: the state a run starts from. */
static void trial_named_next(void) {
  fresh_world();
  w.values.trying = 12;
  w.slot_counter[1] = 12;
  w.running = 1;
  w.primary = 1;
  w.online = 0;
  w.hint = -1;
  w.have_marker = 1;
  snprintf(w.marker.slot, sizeof w.marker.slot, "%s", "rootfs.1");
  w.marker.counter = 12;
}

static void rollback_record_rules(void) {
  sg_upd_device d;
  /* The record cannot be written: nothing rolled back, trying and the marker kept, a fault, no restart. */
  trial_named_next();
  w.fail_write_rolled = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.roll_backs, 0);
  CHECK_I(w.values.trying, 12);
  CHECK(w.have_marker);
  CHECK(!w.restarted);
  /* A stale confirming mark for this counter is written over by the record: no run confirms after the rollback
   * began, even with a status answer and a mark-good that would succeed. */
  trial_named_next();
  w.confirming = 12;
  w.confirming_marked = SG_UPD_MARK_CONFIRMING;
  d = device();
  w.now = 600;
  CHECK_I(run1(&d), SG_UPD_RESTARTED);
  CHECK(w.confirming == 12 && w.confirming_marked == SG_UPD_MARK_ROLLED_BACK);
  CHECK_I(w.mark_good_calls, 0);
  CHECK_I(w.values.confirmed, 11);
  /* The mark file cannot be read in confirm: a fault, never "no mark". */
  trial_named_next();
  w.session.start_done = 1;
  w.confirming_fault = 1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK_I(w.mark_good_calls, 0);
}

/* A power cut at every durable step of the rollback (the record, the platform's calls, the values, the marker, the
 * restart), the platform's state as it was left, and no hub ever answering: whatever the cut, the end is the previous
 * image running, 12 failed, never confirmed, the record gone and lastResult rolled_back. */
static void rollback_every_cut(void) {
  /* Volatile: kept across the longjmp of a cut (gcc -Wclobbered). Cut 0 is the control: no cut at all. The five durable
   * steps are the record, the platform's calls (one step in this fake: their order is update_slots_test's), the
   * values, the marker and the restart; each cut is checked to have happened. */
  volatile int cut;
  for (cut = 0; cut <= 5; cut++) {
    volatile sg_upd_outcome out;
    trial_named_next();
    w.cut = cut;
    w.outcome_up = 0;
    {
      volatile int starts;
      out = SG_UPD_DONE;
      for (starts = 0; starts < 8; starts++) {
        sg_upd_device d = device();
        if (setjmp(w.power) == 0) {
          out = run1(&d);
          if (out != SG_UPD_RESTARTED) break;
        }
        boot();
      }
    }
    if (out != SG_UPD_DONE || w.slot_counter[w.running] != 11 || w.values.confirmed != 11 || w.values.last_failed != 12 ||
        w.values.trying != -1 || w.confirming != -1 || strcmp(w.session.last_result, "rolled_back") != 0 || w.cut_fired != (cut > 0)) {
      failed++;
      printf("FAIL rollback cut %d (fired %d): outcome %d running %lld confirmed %lld lastFailed %lld trying %lld mark %lld/%d\n", cut, w.cut_fired, (int)out,
             (long long)w.slot_counter[w.running], (long long)w.values.confirmed, (long long)w.values.last_failed,
             (long long)w.values.trying, (long long)w.confirming, w.confirming_marked);
    }
    checked++;
  }
}

/* After a rollback: a hand-flashed image above lastFailed is confirmed and the record goes; one at lastFailed (12, with
 * no record left) is never confirmed by the hand-flash rule. */
static void hand_flash_after_rollback(void) {
  sg_upd_device d;
  fresh_world();
  w.values.last_failed = 12;
  w.confirming = 12;
  w.confirming_marked = SG_UPD_MARK_ROLLED_BACK;
  w.slot_counter[0] = 13;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 13);
  CHECK_I(w.values.last_failed, -1);
  CHECK_I(w.confirming, -1);
  fresh_world();
  w.values.last_failed = 12;
  w.slot_counter[0] = 12;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 11);
  CHECK_I(w.values.last_failed, 12);
}

/* ---- round 7 ---- */

static void round7(void) {
  sg_upd_device d;
  /* A body refused with 400 is never sent again, even after a later uncertain send forgot the recorded one. */
  fresh_world();
  w.hint = -1;
  w.report_400 = 1;
  d = device();
  run1(&d);
  CHECK_I(w.reports, 1);
  snprintf(w.session.last_result, sizeof w.session.last_result, "%s", "malformed");
  w.report_fail = 1;
  run1(&d);
  CHECK_I(w.reports, 2);
  snprintf(w.session.last_result, sizeof w.session.last_result, "%s", "none");
  run1(&d);
  CHECK_I(w.reports, 2);
  /* The values gone, a rollback record there: a fault, never a first start from the running image (12). */
  fresh_world();
  w.have_values = 0;
  w.confirming = 12;
  w.confirming_marked = SG_UPD_MARK_ROLLED_BACK;
  w.slot_counter[0] = 12;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK(!w.have_values);
  /* trying 12 and the record for 12 on the previous image, the platform unable to say which slot runs: the record is
   * the evidence, the rollback is recorded. */
  fresh_world();
  w.values.trying = 12;
  w.confirming = 12;
  w.confirming_marked = SG_UPD_MARK_ROLLED_BACK;
  w.running_slot_fails = 1;
  w.have_marker = 1;
  snprintf(w.marker.slot, sizeof w.marker.slot, "%s", "rootfs.1");
  w.marker.counter = 12;
  w.hint = -1;
  w.online = 0;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.values.last_failed, 12);
  CHECK(strcmp(w.session.last_result, "rolled_back") == 0);
  /* trying cannot be stored and plainly was not: no restart due, no boot-target call, the counter waits. */
  fresh_world();
  w.fail_trying_write = 1;
  w.release_default = 200;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK(!w.session.restart_pending);
  CHECK(!w.restarted);
  CHECK_I(w.boot_target_calls, 0);
  CHECK_I(w.values.trying, -1);
  CHECK_I(w.release_calls, 1);
  CHECK_I(w.session.wait_counter[0], 12);
}

/* ---- round 8 ---- */

/* The values gone with the switch marker still there (naming the running slot, or the other one): a fault, never a
 * first start that could confirm an unverified trial image or drop lastFailed. */
static void lost_values_with_marker(void) {
  sg_upd_device d;
  int other;
  for (other = 0; other <= 1; other++) {
    fresh_world();
    w.have_values = 0;
    w.have_marker = 1;
    w.running = 1;
    w.slot_counter[1] = 12;
    snprintf(w.marker.slot, sizeof w.marker.slot, "%s", other ? "rootfs.0" : "rootfs.1");
    w.marker.counter = 12;
    w.hint = -1;
    d = device();
    CHECK_I(run1(&d), SG_UPD_FAULT);
    CHECK(!w.have_values);
  }
  /* A marker that cannot be read is a fault too. */
  fresh_world();
  w.have_values = 0;
  w.marker_fault = 1;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_FAULT);
  CHECK(!w.have_values);
  /* Neither values, mark nor marker: a first start, as before. */
  fresh_world();
  w.have_values = 0;
  w.hint = -1;
  d = device();
  CHECK_I(run1(&d), SG_UPD_DONE);
  CHECK_I(w.values.confirmed, 11);
}

int main(void) {
  key_of(&keys[0], "test-release-primary", "A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg");
  key_of(&keys[1], "test-release-backup", "Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc");
  every_cut();
  evidence();
  boot_target_fails();
  hint_rules();
  not_now();
  download();
  trial();
  reports();
  session_saves();
  cannot_ask();
  marker_logged();
  space_and_backoff();
  late_confirm();
  alternating_hints();
  lost_replies();
  confirm_from_platform();
  killed_between_writes();
  lost_values();
  confirming_mark();
  session_store_dies();
  stopped_before_switching();
  confirming_write_fails();
  stopped_around_marked_good();
  unacknowledged_reports();
  rollback_when_unknown();
  stopped_in_rollback();
  rollback_record_rules();
  rollback_every_cut();
  hand_flash_after_rollback();
  round7();
  lost_values_with_marker();
  printf("%d/%d checks passed\n", checked - failed, checked);
  return failed ? 1 : 0;
}
