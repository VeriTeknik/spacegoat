/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The platform side of the updater: the device's two slots and its boot target. On a device it is RAUC over D-Bus
 * (update_rauc.c), with `activate-installed=false` in RAUC's system.conf, so that writing a slot and switching the
 * boot target are two calls and the updater stores `trying` between them (spec/update.md section 5, installing).
 * The tests link a stand-in that keeps the slots as files (tests/update_standin.c).
 */
#ifndef SG_UPDATE_RAUC_H
#define SG_UPDATE_RAUC_H

#include "update_flow.h"

typedef struct {
  void *ctx;
  /* The slot the device started from. */
  int (*running_slot)(void *ctx, char out[SG_UPD_SLOT_MAX]);
  /* Writes the bundle at `path` to the slot that is not running, leaves the boot target as it is, and says which slot.
   * `counter` is the judged release's: the installer refuses a bundle that carries another. */
  int (*install)(void *ctx, const char *path, int64_t counter, char slot_out[SG_UPD_SLOT_MAX]);
  /* That slot is started once, for a trial; a start that does not mark it good returns to the other. 0 done, -1 the
   * platform answered no, 1 no answer came (whether it took effect is not known). */
  int (*set_boot_target)(void *ctx, const char *slot);
  /* The running slot is good: the platform no longer returns to the other. 0 done, -1 answered no, 1 no answer. */
  int (*mark_good)(void *ctx);
  /* Read back: the slot the next start goes to (0, -1 unknown); whether the running slot reads good (1, 0, -1 unknown).
   * The second is for the QEMU test's probe only: the updater never takes a slot reading good as proof of anything. */
  int (*boot_target)(void *ctx, char out[SG_UPD_SLOT_MAX]);
  int (*running_good)(void *ctx);
  /* The previous slot good and the boot target again, the running one bad (a trial that ran out): 0, -1, 1 as above. */
  int (*roll_back)(void *ctx);
  /* The device starts again. */
  int (*restart)(void *ctx);
} sg_upd_platform;

/* `where`: for RAUC nothing (NULL); for the stand-in, its directory. 0 or -1. */
int sg_upd_platform_open(sg_upd_platform *p, const char *where);
void sg_upd_platform_close(sg_upd_platform *p);
#endif
