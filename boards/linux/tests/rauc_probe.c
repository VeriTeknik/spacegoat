/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The updater's RAUC binding (src/update_rauc.c), driven by hand: for the QEMU test of the image layer
 * (images/qemu-test), never installed on a device. Each command is one call of the platform interface, run as whoever
 * starts it (the test runs it as sg-update and as another user):
 *   rauc_probe running            prints the slot the device started from
 *   rauc_probe install <bundle> <counter>   installs as the release of <counter> (the judged counter); prints the
 *                                 slot RAUC wrote, read back from its status
 *   rauc_probe active <slot>      makes <slot> the boot target for one trial start
 *   rauc_probe good               marks the running slot good
 *   rauc_probe rollback           makes the slot that is not running good and the boot target, the running one bad
 *   rauc_probe primary            prints the slot the next start goes to (RAUC's primary), read back
 *   rauc_probe is-good            prints 1 when the running slot is marked good, 0 when not (read back)
 *   rauc_probe restart            asks logind for a restart
 * `install` keeps the bundle open for writing while RAUC reads it, as sg-update does (the downloaded file stays open).
 * Exit 0 when the call succeeded, 1 when it failed, 2 for a wrong command line.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "update_rauc.h"

/* A counter as the updater takes one: digits only, no leading zero, 1 to 2^53 - 1. -1 otherwise. */
static long long counter_of(const char *s) {
  long long v = 0;
  size_t i, n = strlen(s);
  if (n == 0 || n > 16 || s[0] == '0') return -1;
  for (i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return -1;
    v = v * 10 + (s[i] - '0');
  }
  return v <= 9007199254740991LL ? v : -1;
}

int main(int argc, char **argv) {
  sg_upd_platform p;
  char slot[SG_UPD_SLOT_MAX] = "";
  int rc = -1, fd = -1;
  if (argc < 2) return 2;
  /* A counter that is not one is a wrong command line, found before the bus or the bundle is touched. */
  if (strcmp(argv[1], "install") == 0 && (argc != 4 || counter_of(argv[3]) < 0)) return 2;
  if (sg_upd_platform_open(&p, NULL) != 0) {
    fprintf(stderr, "rauc_probe: no system bus\n");
    return 1;
  }
  if (strcmp(argv[1], "running") == 0 && argc == 2) {
    rc = p.running_slot(p.ctx, slot);
  } else if (strcmp(argv[1], "install") == 0 && argc == 4) {
    fd = open(argv[2], O_RDWR | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) perror("rauc_probe: open");
    else rc = p.install(p.ctx, argv[2], counter_of(argv[3]), slot);
  } else if (strcmp(argv[1], "active") == 0 && argc == 3) {
    rc = p.set_boot_target(p.ctx, argv[2]);
  } else if (strcmp(argv[1], "good") == 0 && argc == 2) {
    rc = p.mark_good(p.ctx);
  } else if (strcmp(argv[1], "rollback") == 0 && argc == 2) {
    rc = p.roll_back(p.ctx);
  } else if (strcmp(argv[1], "primary") == 0 && argc == 2) {
    rc = p.boot_target(p.ctx, slot);
  } else if (strcmp(argv[1], "is-good") == 0 && argc == 2) {
    int good = p.running_good(p.ctx);
    if (good >= 0) printf("%d\n", good);
    rc = good >= 0 ? 0 : -1;
  } else if (strcmp(argv[1], "restart") == 0 && argc == 2) {
    rc = p.restart(p.ctx);
  } else {
    sg_upd_platform_close(&p);
    return 2;
  }
  if (rc == 0 && slot[0]) printf("%s\n", slot);
  printf("rauc_probe %s: %s\n", argv[1], rc == 0 ? "ok" : "failed");
  if (fd >= 0) close(fd);
  sg_upd_platform_close(&p);
  return rc == 0 ? 0 : 1;
}
