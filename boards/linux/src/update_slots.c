/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "update_slots.h"

#include <string.h>

static int changed(const sg_upd_slot_seen *b, const sg_upd_slot_seen *a) {
  if (b->has_count != a->has_count) return 1;
  if (a->has_count && b->count != a->count) return 1;
  return strcmp(b->stamp, a->stamp) != 0;
}

int sg_upd_written_slot(const sg_upd_slot_seen *before, size_t n_before, const sg_upd_slot_seen *after, size_t n_after,
                        char out[SG_UPD_SLOT_MAX]) {
  size_t i, found = n_after;
  if (n_before == 0 || n_before != n_after || n_after > SG_UPD_SLOTS_MAX) return -1;
  for (i = 0; i < n_after; i++) {
    const sg_upd_slot_seen *b = &before[i], *a = &after[i];
    /* The same slots in the same order, each the same kind and the same one running. */
    if (strcmp(b->name, a->name) != 0 || b->rootfs != a->rootfs || b->booted != a->booted) return -1;
    if (!a->rootfs || !changed(b, a)) continue;
    if (a->booted || !a->has_count || found != n_after) return -1;
    found = i;
  }
  if (found == n_after || !sg_upd_slot_ok(after[found].name)) return -1;
  memcpy(out, after[found].name, SG_UPD_SLOT_MAX);
  return 0;
}

int sg_upd_roll_back_marks(int (*mark)(void *ctx, const char *state, const char *slot), void *ctx) {
  int r[3], i, out = 0;
  r[0] = mark(ctx, "good", "other");
  r[1] = mark(ctx, "active", "other");
  r[2] = mark(ctx, "bad", "booted");
  for (i = 0; i < 3; i++) {
    if (r[i] < 0) out = -1;
    else if (r[i] != 0 && out == 0) out = 1;
  }
  return out;
}
