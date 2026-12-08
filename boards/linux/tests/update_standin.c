/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * For the tests only, never on a device: a stand-in for RAUC that keeps the two slots as files in one directory, so
 * that tests/update_app_test.py can play the device's starts. `running` names the running slot (the test writes it
 * when it "starts" the device); install copies the bundle to `slot-<name>` of the other slot; the boot target goes to
 * `boot-target`; mark-good writes `good`; a restart writes `restart`. Every call is appended to `calls`, in order.
 * A file `fail-install` or `fail-boot-target` makes that call fail. As RAUC does, an install takes `good` from the slot
 * it writes; the read-backs say `boot-target` (else the good slot, else the running one) and whether `good` names the
 * running slot.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "update_rauc.h"

static char dir[256];

static void path_of(char *out, size_t cap, const char *name) { snprintf(out, cap, "%s/%s", dir, name); }

static void note(const char *what, const char *arg) {
  char path[512];
  FILE *f;
  path_of(path, sizeof path, "calls");
  f = fopen(path, "a");
  if (!f) return;
  fprintf(f, "%s%s%s\n", what, arg ? " " : "", arg ? arg : "");
  fclose(f);
}

static int present(const char *name) {
  char path[512];
  path_of(path, sizeof path, name);
  return access(path, F_OK) == 0;
}

static int put(const char *name, const char *text) {
  char path[512];
  FILE *f;
  path_of(path, sizeof path, name);
  f = fopen(path, "w");
  if (!f) return -1;
  fputs(text, f);
  return fclose(f) == 0 ? 0 : -1;
}

/* A file holding one slot name, read into `out`: 0, or -1 when it is missing or not a slot name. */
static int read_slot(const char *name, char out[SG_UPD_SLOT_MAX]) {
  char path[512];
  FILE *f;
  size_t n;
  path_of(path, sizeof path, name);
  f = fopen(path, "r");
  if (!f) return -1;
  n = fread(out, 1, SG_UPD_SLOT_MAX - 1, f);
  fclose(f);
  out[n] = 0;
  while (n && (out[n - 1] == '\n')) out[--n] = 0;
  return sg_upd_slot_ok(out) ? 0 : -1;
}

static int running_slot(void *ctx, char out[SG_UPD_SLOT_MAX]) {
  (void)ctx;
  return read_slot("running", out);
}

static int install(void *ctx, const char *source, int64_t counter, char slot_out[SG_UPD_SLOT_MAX]) {
  char running[SG_UPD_SLOT_MAX], path[512], buf[4096], target[64];
  FILE *in, *out;
  size_t n;
  if (running_slot(ctx, running) != 0) return -1;
  snprintf(slot_out, SG_UPD_SLOT_MAX, "%s", strcmp(running, "rootfs.0") == 0 ? "rootfs.1" : "rootfs.0");
  {
    /* The slot and the judged counter it was told: the app test sees the manifest's counter reach the installer. */
    char what[SG_UPD_SLOT_MAX + 24];
    snprintf(what, sizeof what, "%s %lld", slot_out, (long long)counter);
    note("install", what);
  }
  if (present("fail-install")) return -1;
  {
    char good[SG_UPD_SLOT_MAX];
    if (read_slot("good", good) == 0 && strcmp(good, slot_out) == 0) {
      path_of(path, sizeof path, "good");
      unlink(path);
    }
  }
  snprintf(target, sizeof target, "slot-%s", slot_out);
  path_of(path, sizeof path, target);
  in = fopen(source, "rb");
  out = fopen(path, "wb");
  if (!in || !out) {
    if (in) fclose(in);
    if (out) fclose(out);
    return -1;
  }
  {
    int ok = 1;
    /* Whole or a failure: a short write or a read error is never reported as an install. */
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0) ok = fwrite(buf, 1, n, out) == n;
    if (ferror(in)) ok = 0;
    fclose(in);
    if (fclose(out) != 0) ok = 0;
    return ok ? 0 : -1;
  }
}

static int set_boot_target(void *ctx, const char *slot) {
  (void)ctx;
  note("boot-target", slot);
  if (present("fail-boot-target")) return -1;
  return put("boot-target", slot);
}

static int mark_good(void *ctx) {
  char running[SG_UPD_SLOT_MAX];
  if (running_slot(ctx, running) != 0) return -1;
  note("mark-good", running);
  return put("good", running);
}

static int boot_target(void *ctx, char out[SG_UPD_SLOT_MAX]) {
  if (read_slot("boot-target", out) == 0 || read_slot("good", out) == 0) return 0;
  return running_slot(ctx, out);
}

static int running_good(void *ctx) {
  char running[SG_UPD_SLOT_MAX], good[SG_UPD_SLOT_MAX];
  if (running_slot(ctx, running) != 0) return -1;
  return read_slot("good", good) == 0 && strcmp(good, running) == 0;
}

/* The slot that is not running becomes the good one and the boot target. */
static int roll_back(void *ctx) {
  char running[SG_UPD_SLOT_MAX];
  const char *other;
  if (running_slot(ctx, running) != 0) return -1;
  other = strcmp(running, "rootfs.0") == 0 ? "rootfs.1" : "rootfs.0";
  note("roll-back", other);
  if (present("fail-roll-back")) return -1;
  return put("good", other) == 0 && put("boot-target", other) == 0 ? 0 : -1;
}

static int restart(void *ctx) {
  (void)ctx;
  note("restart", NULL);
  return put("restart", "");
}

int sg_upd_platform_open(sg_upd_platform *p, const char *where) {
  if (!where || strlen(where) >= sizeof dir) return -1;
  snprintf(dir, sizeof dir, "%s", where);
  p->ctx = NULL;
  p->running_slot = running_slot;
  p->install = install;
  p->set_boot_target = set_boot_target;
  p->mark_good = mark_good;
  p->boot_target = boot_target;
  p->running_good = running_good;
  p->roll_back = roll_back;
  p->restart = restart;
  return 0;
}

void sg_upd_platform_close(sg_upd_platform *p) { (void)p; }
