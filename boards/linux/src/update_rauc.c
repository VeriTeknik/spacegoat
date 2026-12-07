/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * RAUC over the system bus (de.pengutronix.rauc.Installer), and logind for the restart. A thin binding: what it does is
 * decided in update_flow.c; this file only says it to RAUC. It needs, from the image (images/common):
 *   - RAUC's system.conf with `activate-installed=false`: InstallBundle writes the other slot and changes no boot
 *     target; Mark("active", <slot>) is the boot-target call, made after `trying` is stored;
 *   - a D-Bus policy that lets only the updater's user call InstallBundle and Mark;
 *   - a polkit rule that lets the updater's user ask logind for a reboot.
 */
#include "update_rauc.h"

#include <stdio.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define RAUC "de.pengutronix.rauc"
#define RAUC_PATH "/"
#define RAUC_INSTALLER "de.pengutronix.rauc.Installer"
/* A bundle of a few gigabytes on a slow card: RAUC is waited for this long before the install counts as failed. */
#define INSTALL_LIMIT_S (60 * 60)

typedef struct {
  sd_bus *bus;
  int completed, result;
} rauc;

static rauc the_rauc;

/* The rootfs slot whose state is `state` ("booted"), or, with `other` set, the rootfs slot whose state is not that. */
static int find_slot(rauc *r, const char *state, int other, char out[SG_UPD_SLOT_MAX]) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  int found = 0, rc;
  rc = sd_bus_call_method(r->bus, RAUC, RAUC_PATH, RAUC_INSTALLER, "GetSlotStatus", &error, &reply, "");
  if (rc < 0) goto done;
  if (sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "(sa{sv})") < 0) goto done;
  while (!found && sd_bus_message_enter_container(reply, SD_BUS_TYPE_STRUCT, "sa{sv}") > 0) {
    const char *name = NULL, *slot_class = "", *slot_state = "";
    if (sd_bus_message_read(reply, "s", &name) < 0 || sd_bus_message_enter_container(reply, SD_BUS_TYPE_ARRAY, "{sv}") < 0) goto done;
    while (sd_bus_message_enter_container(reply, SD_BUS_TYPE_DICT_ENTRY, "sv") > 0) {
      const char *key = NULL, *value = NULL;
      if (sd_bus_message_read(reply, "s", &key) < 0) goto done;
      if ((strcmp(key, "class") == 0 || strcmp(key, "state") == 0) && sd_bus_message_read(reply, "v", "s", &value) >= 0) {
        if (strcmp(key, "class") == 0) slot_class = value;
        else slot_state = value;
      } else if (sd_bus_message_skip(reply, "v") < 0) {
        goto done;
      }
      if (sd_bus_message_exit_container(reply) < 0) goto done;
    }
    if (sd_bus_message_exit_container(reply) < 0 || sd_bus_message_exit_container(reply) < 0) goto done;
    if (name && strcmp(slot_class, "rootfs") == 0 && (strcmp(slot_state, state) == 0) != other && sg_upd_slot_ok(name)) {
      snprintf(out, SG_UPD_SLOT_MAX, "%s", name);
      found = 1;
    }
  }
done:
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  return found ? 0 : -1;
}

static int running_slot(void *ctx, char out[SG_UPD_SLOT_MAX]) { return find_slot(ctx, "booted", 0, out); }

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

static int install(void *ctx, const char *path, char slot_out[SG_UPD_SLOT_MAX]) {
  rauc *r = ctx;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_slot *match = NULL;
  struct timespec start, now;
  int rc;
  if (find_slot(r, "booted", 1, slot_out) != 0) return -1;
  r->completed = 0;
  r->result = -1;
  /* Listened for before the call: a short install could otherwise end before anyone heard it. */
  if (sd_bus_match_signal(r->bus, &match, RAUC, RAUC_PATH, RAUC_INSTALLER, "Completed", on_completed, r) < 0) return -1;
  rc = sd_bus_call_method(r->bus, RAUC, RAUC_PATH, RAUC_INSTALLER, "InstallBundle", &error, NULL, "sa{sv}", path, 0);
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
  return r->completed && r->result == 0 ? 0 : -1;
}

static int mark(rauc *r, const char *state, const char *slot) {
  sd_bus_error error = SD_BUS_ERROR_NULL;
  sd_bus_message *reply = NULL;
  int rc = sd_bus_call_method(r->bus, RAUC, RAUC_PATH, RAUC_INSTALLER, "Mark", &error, &reply, "ss", state, slot);
  sd_bus_error_free(&error);
  sd_bus_message_unref(reply);
  return rc < 0 ? -1 : 0;
}

static int set_boot_target(void *ctx, const char *slot) { return mark(ctx, "active", slot); }
static int mark_good(void *ctx) { return mark(ctx, "good", "booted"); }

static int restart(void *ctx) {
  rauc *r = ctx;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  int rc = sd_bus_call_method(r->bus, "org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Reboot",
                              &error, NULL, "b", 0);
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
  p->restart = restart;
  return 0;
}

void sg_upd_platform_close(sg_upd_platform *p) {
  rauc *r = p->ctx;
  if (r && r->bus) sd_bus_flush_close_unref(r->bus);
  if (r) r->bus = NULL;
}
