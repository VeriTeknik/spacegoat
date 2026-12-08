/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Which slot RAUC wrote. The updater never assumes it: it reads RAUC's slot status before and after an install and
 * takes the one root slot whose install record changed (images/README.md, "The updater and RAUC"). Pure, so that it is
 * tested without a bus (tests/update_slots_test.c); update_rauc.c fills the lists from GetSlotStatus.
 */
#ifndef SG_UPDATE_SLOTS_H
#define SG_UPDATE_SLOTS_H

#include <stddef.h>
#include <stdint.h>

#include "update_flow.h"

#define SG_UPD_SLOTS_MAX 8
#define SG_UPD_STAMP_MAX 40

typedef struct {
  char name[SG_UPD_SLOT_MAX];
  int rootfs;  /* class "rootfs" */
  int booted;  /* state "booted" */
  int has_count;
  uint32_t count;                  /* "installed.count": how many times RAUC has written this slot */
  char stamp[SG_UPD_STAMP_MAX];    /* "installed.timestamp", empty when RAUC has none */
  int good;                        /* "boot-status": 1 "good", 0 "bad", -1 not said */
} sg_upd_slot_seen;

/*
 * The slot an install wrote: the one root slot, not the booted one, whose install count or time differs between
 * `before` and `after` (a slot that had no record and now has one counts as changed). 0 with the name in `out`; -1 when
 * no slot changed, when more than one did, when the booted slot changed, when a changed slot has no count after the
 * install, or when the two lists do not name the same slots.
 */
int sg_upd_written_slot(const sg_upd_slot_seen *before, size_t n_before, const sg_upd_slot_seen *after, size_t n_after,
                        char out[SG_UPD_SLOT_MAX]);

/* The rollback of a trial that ran out (update.md section 5, rolling back), as three marks through `mark` (RAUC's Mark,
 * 0 done, -1 refused, 1 no answer): the slot that is not booted good, then active, then the booted one bad. All three
 * are made whatever an earlier one returned (a lost reply on one never skips the next); 0 only when all three returned
 * 0, else -1 when one was refused, else 1. */
int sg_upd_roll_back_marks(int (*mark)(void *ctx, const char *state, const char *slot), void *ctx);
#endif
