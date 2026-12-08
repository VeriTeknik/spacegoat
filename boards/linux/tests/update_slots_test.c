/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Which slot RAUC wrote: read from its slot status before and after, never assumed. */
#include <stdio.h>
#include <string.h>

#include "update_slots.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static sg_upd_slot_seen slot(const char *name, int rootfs, int booted, int has_count, unsigned count, const char *stamp) {
  sg_upd_slot_seen s;
  memset(&s, 0, sizeof s);
  snprintf(s.name, sizeof s.name, "%s", name);
  s.rootfs = rootfs;
  s.booted = booted;
  s.has_count = has_count;
  s.count = count;
  snprintf(s.stamp, sizeof s.stamp, "%s", stamp);
  return s;
}

/* A device of two root slots with a boot slot each; rootfs.0 is running. */
static void device(sg_upd_slot_seen s[4], unsigned c1, const char *t1, int has1) {
  s[0] = slot("rootfs.0", 1, 1, 1, 1, "2026-12-01T00:00:00Z");
  s[1] = slot("rootfs.1", 1, 0, has1, c1, t1);
  s[2] = slot("boot.0", 0, 0, 1, 1, "2026-12-01T00:00:00Z");
  s[3] = slot("boot.1", 0, 0, has1, c1, t1);
}

static struct {
  int ret[3], n;
  char said[3][24];
} marks;

static int fake_mark(void *ctx, const char *state, const char *slot) {
  (void)ctx;
  snprintf(marks.said[marks.n], sizeof marks.said[0], "%s %s", state, slot);
  return marks.ret[marks.n++];
}

int main(void) {
  sg_upd_slot_seen b[4], a[4];
  char out[SG_UPD_SLOT_MAX];

  /* The other slot was written: its count rose. */
  device(b, 3, "2026-12-02T10:00:00Z", 1);
  device(a, 4, "2026-12-07T10:00:00Z", 1);
  strcpy(out, "x");
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == 0 && strcmp(out, "rootfs.1") == 0);

  /* Written for the first time: no record before, one after. */
  device(b, 0, "", 0);
  device(a, 1, "2026-12-07T10:00:00Z", 1);
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == 0 && strcmp(out, "rootfs.1") == 0);

  /* Only the time changed (a count RAUC did not raise): still that slot. */
  device(b, 3, "2026-12-02T10:00:00Z", 1);
  device(a, 3, "2026-12-07T10:00:00Z", 1);
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == 0 && strcmp(out, "rootfs.1") == 0);

  /* Nothing changed: RAUC said it was done, but no slot shows it (a status file it could not write). */
  device(b, 3, "2026-12-02T10:00:00Z", 1);
  device(a, 3, "2026-12-02T10:00:00Z", 1);
  strcpy(out, "x");
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);
  CHECK(strcmp(out, "x") == 0);

  /* The running slot changed: never a slot to switch to. */
  device(b, 3, "2026-12-02T10:00:00Z", 1);
  device(a, 3, "2026-12-02T10:00:00Z", 1);
  a[0].count = 2;
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);

  /* Two root slots changed: which one is not known. */
  {
    sg_upd_slot_seen b3[3], a3[3];
    b3[0] = slot("rootfs.0", 1, 1, 1, 1, "t0");
    b3[1] = slot("rootfs.1", 1, 0, 1, 1, "t1");
    b3[2] = slot("rootfs.2", 1, 0, 1, 1, "t2");
    memcpy(a3, b3, sizeof a3);
    a3[1].count = 2;
    a3[2].count = 2;
    CHECK(sg_upd_written_slot(b3, 3, a3, 3, out) == -1);
    /* One of the three changed: that one. */
    a3[2].count = 1;
    CHECK(sg_upd_written_slot(b3, 3, a3, 3, out) == 0 && strcmp(out, "rootfs.1") == 0);
    a3[1].count = 1;
    a3[2].count = 2;
    CHECK(sg_upd_written_slot(b3, 3, a3, 3, out) == 0 && strcmp(out, "rootfs.2") == 0);
  }

  /* Only a boot slot changed: not a root slot, nothing to switch to. */
  device(b, 3, "t", 1);
  device(a, 3, "t", 1);
  a[3].count = 4;
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);

  /* A changed slot with no count after the install. */
  device(b, 3, "t", 1);
  device(a, 3, "u", 1);
  a[1].has_count = 0;
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);

  /* The lists name different slots, or a different number of them. */
  device(b, 3, "t", 1);
  device(a, 4, "u", 1);
  snprintf(a[1].name, sizeof a[1].name, "%s", "rootfs.9");
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);
  device(a, 4, "u", 1);
  CHECK(sg_upd_written_slot(b, 4, a, 3, out) == -1);
  CHECK(sg_upd_written_slot(b, 0, a, 0, out) == -1);

  /* The booted slot moved between the two reads (the device is not the one it was). */
  device(b, 3, "t", 1);
  device(a, 4, "u", 1);
  a[0].booted = 0;
  a[1].booted = 1;
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);

  /* A changed slot whose name the updater would not store. */
  device(b, 3, "t", 1);
  device(a, 4, "u", 1);
  snprintf(b[1].name, sizeof b[1].name, "%s", "root fs");
  snprintf(a[1].name, sizeof a[1].name, "%s", "root fs");
  CHECK(sg_upd_written_slot(b, 4, a, 4, out) == -1);

  /* The rollback's three marks: all made whatever an earlier one returned; 0 only when all three were done. */
  {
    static const int cases[][4] = {{0, 0, 0, 0}, {0, 1, 0, 1}, {1, 0, 0, 1}, {0, 0, 1, 1}, {0, -1, 0, -1}, {1, 1, -1, -1}, {0, 0, -1, -1}};
    size_t i;
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
      marks.n = 0;
      memcpy(marks.ret, cases[i], sizeof marks.ret);
      CHECK(sg_upd_roll_back_marks(fake_mark, &marks) == cases[i][3]);
      CHECK(marks.n == 3 && strcmp(marks.said[0], "good other") == 0 && strcmp(marks.said[1], "active other") == 0 &&
            strcmp(marks.said[2], "bad booted") == 0);
    }
  }

  printf("%d/%d checks passed\n", checked - failed, checked);
  return failed ? 1 : 0;
}
