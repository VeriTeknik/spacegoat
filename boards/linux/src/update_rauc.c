/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * RAUC over the system bus (de.pengutronix.rauc.Installer), and logind for the restart. A thin binding: what it does is
 * decided in update_flow.c; this file only says it to RAUC. It needs, from the image (images/common):
 *   - RAUC's system.conf with `activate-installed=false`: InstallBundle writes the other slot and changes no boot
 *     target; Mark("active", <slot>) is the boot-target call, made after `trying` is stored; when a Mark's reply is
 *     lost, GetPrimary says what it did (the boot-status of a slot is never taken as proof of a mark-good);
 *   - a bus that comes back: a connection lost in a call is opened again before the next one;
 *   - a D-Bus policy that lets only the updater's user call InstallBundle and Mark;
 *   - a polkit rule that lets the updater's user ask logind for a reboot;
 *   - an install-check that reads the judged counter this binding writes to its runtime directory before each install;
 *   - a status file RAUC can write (`data-directory` on the data partition): the slot an install wrote is read back
 *     from it (`installed.count`, `installed.timestamp`), never taken to be "the one that is not running".
 */
#include "update_rauc.h"
#include "update_slots.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define RAUC "de.pengutronix.rauc"
#define RAUC_PATH "/"
#define RAUC_INSTALLER "de.pengutronix.rauc.Installer"
/* A bundle of a few gigabytes on a slow card: RAUC is waited for this long before the install counts as failed. */
#define INSTALL_LIMIT_S (60 * 60)
/* The updater's runtime directory (spacegoat-update.service, RuntimeDirectory=) and the judged counter in it. */
#define JUDGED_DIR "/run/spacegoat-update"
#define JUDGED_NAME "installing"

typedef struct {
  sd_bus *bus;
  int completed, result;
  int dropped; /* the connection was lost: opened again before the next call */
} rauc;

static rauc the_rauc;

/* The bus for the next call. One that dropped (the bus daemon restarted, the connection reset) is opened again here,
 * once per drop, so that a moment without the bus does not fail every call left in the trial time. */
static sd_bus *bus(rauc *r) {
  if (r->dropped || !r->bus || sd_bus_is_open(r->bus) <= 0) {
    sd_bus *fresh = NULL;
    r->dropped = 0;
    if (sd_bus_open_system(&fresh) >= 0) {
      if (r->bus) sd_bus_flush_close_unref(r->bus);
      r->bus = fresh;
    }
  }
  return r->bus;
}

/* After a call: a lost connection is noted, and the next call opens the bus again. */
static void note_drop(rauc *r, int rc, const sd_bus_error *error) {
  if (rc == -ENOTCONN || rc == -ECONNRESET || rc == -EPIPE || sd_bus_error_has_name(error, SD_BUS_ERROR_DISCONNECTED)) r->dropped = 1;
}

/* RAUC's slot status, as the updater needs it: each slot's name, class, whether it runs, and its install record. */
static int read_slots(rauc *r, sg_upd_slot_seen out[SG_UPD_SLOTS_MAX], size_t *n_out) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  size_t n = 0;
  int ok = 0;
  int rc = sd_bus_call_method(bus(r), RAUC, RAUC_PATH, RAUC_INSTALLER, "GetSlotStatus", &error, &reply, "");
  note_drop(r, rc, &error);
  if (rc < 0) goto done;
  if (sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "(sa{sv})") < 0) goto done;
  while (sd_bus_message_enter_container(reply, SD_BUS_TYPE_STRUCT, "sa{sv}") > 0) {
    sg_upd_slot_seen *s;
    const char *name = NULL;
    if (n == SG_UPD_SLOTS_MAX) goto done;
    s = &out[n++];
    memset(s, 0, sizeof *s);
    if (sd_bus_message_read(reply, "s", &name) < 0 || !name || strlen(name) >= sizeof s->name) goto done;
    snprintf(s->name, sizeof s->name, "%s", name);
    s->good = -1;
    if (sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "{sv}") < 0) goto done;
    while (sd_bus_message_enter_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv") > 0) {
      const char *key = NULL, *value = NULL;
      uint32_t count = 0;
      if (sd_bus_message_read(reply, "s", &key) < 0) goto done;
      if ((strcmp(key, "class") == 0 || strcmp(key, "state") == 0 || strcmp(key, "installed.timestamp") == 0 ||
           strcmp(key, "boot-status") == 0) &&
          sd_bus_message_read(reply, "v", "s", &value) >= 0) {
        if (strcmp(key, "class") == 0) s->rootfs = strcmp(value, "rootfs") == 0;
        else if (strcmp(key, "state") == 0) s->booted = strcmp(value, "booted") == 0;
        else if (strcmp(key, "boot-status") == 0) s->good = strcmp(value, "good") == 0 ? 1 : strcmp(value, "bad") == 0 ? 0 : -1;
        else if (strlen(value) < sizeof s->stamp) snprintf(s->stamp, sizeof s->stamp, "%s", value);
        else goto done;
      } else if (strcmp(key, "installed.count") == 0 && sd_bus_message_read(reply, "v", "u", &count) >= 0) {
        s->has_count = 1;
        s->count = count;
      } else if (sd_bus_message_skip(reply, "v") < 0) {
        goto done;
      }
      if (sd_bus_message_exit_container(reply) < 0) goto done;
    }
    if (sd_bus_message_exit_container(reply) < 0 || sd_bus_message_exit_container(reply) < 0) goto done;
  }
  ok = n > 0;
done:
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  *n_out = n;
  return ok ? 0 : -1;
}

static int running_slot(void *ctx, char out[SG_UPD_SLOT_MAX]) {
  sg_upd_slot_seen slots[SG_UPD_SLOTS_MAX];
  size_t n, i, found = 0;
  if (read_slots(ctx, slots, &n) != 0) return -1;
  for (i = 0; i < n; i++) {
    if (slots[i].rootfs && slots[i].booted && sg_upd_slot_ok(slots[i].name)) {
      if (found++) return -1;
      memcpy(out, slots[i].name, SG_UPD_SLOT_MAX);
    }
  }
  return found == 1 ? 0 : -1;
}

static int on_completed(sd_bus_message *m, void *ctx, sd_bus_error *error) {
  rauc *r = ctx;
  int32_t result = -1;
  (void)error;
  if (sd_bus_message_read(m, "i", &result) >= 0) {
    r->result = result;
    r->completed = 1;
  }
  return 0;
}

static int install_bundle(rauc *r, const char *path, char slot_out[SG_UPD_SLOT_MAX]) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_slot *match = NULL;
  struct timespec start, now;
  sg_upd_slot_seen before[SG_UPD_SLOTS_MAX], after[SG_UPD_SLOTS_MAX];
  size_t n_before, n_after;
  int rc;
  /* What RAUC has written so far: the slot this install writes is the one whose record changes. */
  if (read_slots(r, before, &n_before) != 0) return -1;
  r->completed = 0;
  r->result = -1;
  /* Listened for before the call: a short install could otherwise end before anyone heard it. */
  if (sd_bus_match_signal(bus(r), &match, RAUC, RAUC_PATH, RAUC_INSTALLER, "Completed", on_completed, r) < 0) return -1;
  rc = sd_bus_call_method(r->bus, RAUC, RAUC_PATH, RAUC_INSTALLER, "InstallBundle", &error, NULL, "sa{sv}", path, 0);
  note_drop(r, rc, &error);
  sd_bus_error_free(&error);
  if (rc < 0) {
    sd_bus_slot_unref(match);
    return -1;
  }
  clock_gettime(CLOCK_MONOTONIC, &start);
  while (!r->completed) {
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (now.tv_sec - start.tv_sec > INSTALL_LIMIT_S) break;
    rc = sd_bus_process(r->bus, NULL);
    if (rc < 0) break;
    if (rc == 0 && sd_bus_wait(r->bus, 10ULL * 1000000ULL) < 0) break;
  }
  sd_bus_slot_unref(match);
  if (!r->completed || r->result != 0) return -1;
  /* Read back, never assumed: the one root slot, not the running one, that RAUC's own record says it just wrote. */
  if (read_slots(r, after, &n_after) != 0) return -1;
  return sg_upd_written_slot(before, n_before, after, n_after, slot_out);
}

/* The judged counter, for the image's install-check (images/common/rootfs/usr/lib/spacegoat/install-check): written
 * whole (a temporary file, then a rename) to this user's own runtime directory, 0600, before RAUC is called, and
 * removed after. RAUC refuses the bundle when the file is missing or names another counter. */
static int write_judged(int64_t counter) {
  char text[32];
  int dir, fd, n, ok;
  if (counter < 1) return -1;
  dir = open(JUDGED_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir < 0) return -1;
  n = snprintf(text, sizeof text, "%lld\n", (long long)counter);
  unlinkat(dir, JUDGED_NAME ".tmp", 0);
  fd = openat(dir, JUDGED_NAME ".tmp", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  ok = fd >= 0 && fchmod(fd, 0600) == 0 && write(fd, text, (size_t)n) == n;
  if (fd >= 0 && close(fd) != 0) ok = 0;
  ok = ok && renameat(dir, JUDGED_NAME ".tmp", dir, JUDGED_NAME) == 0;
  if (!ok) unlinkat(dir, JUDGED_NAME ".tmp", 0);
  close(dir);
  return ok ? 0 : -1;
}

static void remove_judged(void) {
  int dir = open(JUDGED_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dir < 0) return;
  unlinkat(dir, JUDGED_NAME, 0);
  close(dir);
}

static int install(void *ctx, const char *path, int64_t counter, char slot_out[SG_UPD_SLOT_MAX]) {
  int r;
  if (write_judged(counter) != 0) return -1;
  r = install_bundle(ctx, path, slot_out);
  remove_judged();
  return r;
}

/* 0 done; -1 RAUC (or the bus, refusing the call) answered with an error, so nothing was done; 1 no answer: a timeout,
 * a lost connection, or a failure on this side after the call may have gone out. Only an error reply that RAUC or the
 * bus sent is a refusal: the names sd-bus gives to its own failures are not. */
static int mark(rauc *r, const char *state, const char *slot) {
  static const char *no_answer[] = {SD_BUS_ERROR_NO_REPLY, SD_BUS_ERROR_TIMEOUT, SD_BUS_ERROR_TIMED_OUT, SD_BUS_ERROR_DISCONNECTED,
                                    SD_BUS_ERROR_IO_ERROR, SD_BUS_ERROR_NO_MEMORY};
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  size_t i;
  int rc = sd_bus_call_method(bus(r), RAUC, RAUC_PATH, RAUC_INSTALLER, "Mark", &error, &reply, "ss", state, slot);
  int out = 0;
  note_drop(r, rc, &error);
  if (rc < 0) {
    out = sd_bus_error_is_set(&error) ? -1 : 1;
    for (i = 0; i < sizeof no_answer / sizeof no_answer[0]; i++)
      if (sd_bus_error_has_name(&error, no_answer[i])) out = 1;
    /* An errno of this side's own, as sd-bus names it. */
    if (error.name && strncmp(error.name, "System.Error.", 13) == 0) out = 1;
  }
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  return out;
}

static int set_boot_target(void *ctx, const char *slot) { return mark(ctx, "active", slot); }
/* RAUC's slot identifier "other": the slot that is not booted. Good first (so that the boot path starts it every time),
 * then active; the running slot marked bad last, its result not needed (the boot target is read back). */
static int roll_back(void *ctx) {
  int r = mark(ctx, "good", "other");
  if (r == 0) r = mark(ctx, "active", "other");
  if (r == 0) (void)mark(ctx, "bad", "booted");
  return r;
}
static int mark_good(void *ctx) { return mark(ctx, "good", "booted"); }

/* RAUC's primary slot: the one the boot path starts next (for a trial when it is not the good one). */
static int boot_target(void *ctx, char out[SG_UPD_SLOT_MAX]) {
  rauc *r = ctx;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  const char *primary = NULL;
  int rc = sd_bus_call_method(bus(r), RAUC, RAUC_PATH, RAUC_INSTALLER, "GetPrimary", &error, &reply, "");
  int ok = rc >= 0 && sd_bus_message_read(reply, "s", &primary) >= 0 && primary && sg_upd_slot_ok(primary);
  note_drop(r, rc, &error);
  if (ok) snprintf(out, SG_UPD_SLOT_MAX, "%s", primary);
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  return ok ? 0 : -1;
}

/* The running root slot's "boot-status", as RAUC reads it from the boot path. */
static int running_good(void *ctx) {
  sg_upd_slot_seen slots[SG_UPD_SLOTS_MAX];
  size_t n, i, found = 0;
  int good = -1;
  if (read_slots(ctx, slots, &n) != 0) return -1;
  for (i = 0; i < n; i++) {
    if (slots[i].rootfs && slots[i].booted) {
      found++;
      good = slots[i].good;
    }
  }
  return found == 1 ? good : -1;
}

static int restart(void *ctx) {
  rauc *r = ctx;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int rc = sd_bus_call_method(bus(r), "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Reboot",
                              &error, NULL, "b", 0);
  note_drop(r, rc, &error);
  sd_bus_error_free(&error);
  return rc < 0 ? -1 : 0;
}

int sg_upd_platform_open(sg_upd_platform *p, const char *where) {
  (void)where;
  memset(&the_rauc, 0, sizeof the_rauc);
  if (sd_bus_open_system(&the_rauc.bus) < 0) return -1;
  p->ctx = &the_rauc;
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

void sg_upd_platform_close(sg_upd_platform *p) {
  rauc *r = p->ctx;
  if (r && r->bus) sd_bus_flush_close_unref(r->bus);
  if (r) r->bus = NULL;
}
