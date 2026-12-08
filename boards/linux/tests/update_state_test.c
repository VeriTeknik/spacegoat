/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The updater's files: their text, whole replacement, and what a torn or foreign file is. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "update_state.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static char dir[256];

static void put_file(const char *name, const char *text) {
  char path[512];
  FILE *f;
  snprintf(path, sizeof path, "%s/%s", dir, name);
  f = fopen(path, "w");
  if (f) {
    fputs(text, f);
    fclose(f);
  }
}

static int exists(const char *name) {
  char path[512];
  snprintf(path, sizeof path, "%s/%s", dir, name);
  return access(path, F_OK) == 0;
}

static void text_forms(void) {
  sg_upd_values v;
  sg_upd_marker m;
  char buf[64];
  static const char *bad_states[] = {"", "12", "12 - -", "12 - - \n", " 12 - -\n", "012 - -\n", "12 0 -\n", "12 - 0\n",
                                     "-1 - -\n", "12 -- -\n", "12 - -\n\n", "9007199254740992 - -\n", "12  - -\n",
                                     "12 - -\r\n", "1e3 - -\n", "12 +1 -\n",
                                     /* far past 2^63: refused, never wrapped into a value in range */
                                     "18446744073709551627 - -\n", "12 92233720368547758079 -\n", "12 - 1000000000000000000000000000001\n"};
  static const char *bad_markers[] = {"switchedTo rootfs.1 12", "switchedTo  12\n", "switchedTo rootfs.1 0\n",
                                      "switchedTo: rootfs.1 12\n", "switchedTo root/fs 12\n", "switchedTo rootfs.1 012\n",
                                      "switchedTo rootfs.1 12 \n", "switchedto rootfs.1 12\n"};
  size_t i;
  sg_upd_values in = {12, 13, 9};
  sg_upd_marker mk = {"rootfs.1", 13};
  CHECK(sg_upd_state_format(&in, buf, sizeof buf) == strlen("12 13 9\n") && strcmp(buf, "12 13 9\n") == 0);
  in.trying = in.last_failed = -1;
  in.confirmed = 0;
  CHECK(sg_upd_state_format(&in, buf, sizeof buf) > 0 && strcmp(buf, "0 - -\n") == 0);
  CHECK(sg_upd_state_parse("0 - -\n", 6, &v) == 0 && v.confirmed == 0 && v.trying == -1 && v.last_failed == -1);
  CHECK(sg_upd_state_parse("9007199254740991 9007199254740991 1\n", 36, &v) == 0 && v.trying == 9007199254740991LL);
  for (i = 0; i < sizeof bad_states / sizeof bad_states[0]; i++) CHECK(sg_upd_state_parse(bad_states[i], strlen(bad_states[i]), &v) == -1);
  CHECK(sg_upd_marker_format(&mk, buf, sizeof buf) > 0 && strcmp(buf, "switchedTo rootfs.1 13\n") == 0);
  CHECK(sg_upd_marker_parse(buf, strlen(buf), &m) == 0 && strcmp(m.slot, "rootfs.1") == 0 && m.counter == 13);
  for (i = 0; i < sizeof bad_markers / sizeof bad_markers[0]; i++) CHECK(sg_upd_marker_parse(bad_markers[i], strlen(bad_markers[i]), &m) == -1);
  /* A NUL inside the slot token: the name would read as "rootfs" as a C string. */
  {
    static const char nul[] = "switchedTo rootfs\0.1 12\n";
    CHECK(sg_upd_marker_parse(nul, sizeof nul - 1, &m) == -1);
  }
  /* Nothing that would read back as something else is ever written. */
  in.confirmed = -1;
  CHECK(sg_upd_state_format(&in, buf, sizeof buf) == 0);
  snprintf(mk.slot, sizeof mk.slot, "%s", "a b");
  CHECK(sg_upd_marker_format(&mk, buf, sizeof buf) == 0);
}

/* Run with tests/fail_dirsync.c preloaded (every fsync of a directory fails) and SG_STATE_TEST_DIRSYNC_FAILS=1: a
 * removal of a file that is already gone still syncs the directory, so it fails here; gone is not on the disk yet. */
static int dirsync_fails(void) {
  snprintf(dir, sizeof dir, "/tmp/sg-update-state-dirsync-XXXXXX");
  if (!mkdtemp(dir)) return 2;
  CHECK(sg_upd_state_open(dir) == 0);
  CHECK(sg_upd_marker_remove() == -1);
  CHECK(sg_upd_confirming_remove() == -1);
  sg_upd_state_close();
  rmdir(dir);
  printf("%d/%d checks passed (directory syncs failing)\n", checked - failed, checked);
  return failed ? 1 : 0;
}

int main(void) {
  sg_upd_values v = {11, -1, -1}, got;
  sg_upd_marker m = {"rootfs.1", 12}, gm;
  char path[512];
  struct stat st;
  if (getenv("SG_STATE_TEST_DIRSYNC_FAILS")) return dirsync_fails();
  text_forms();

  snprintf(dir, sizeof dir, "/tmp/sg-update-state-test-XXXXXX");
  if (!mkdtemp(dir)) return 2;
  rmdir(dir);
  /* A directory that is not there is a fault: never made here. */
  CHECK(sg_upd_state_open(dir) == -1);
  CHECK(access(dir, F_OK) != 0);
  CHECK(mkdir(dir, 0700) == 0);
  /* One others can write is refused. */
  CHECK(chmod(dir, 0777) == 0);
  CHECK(sg_upd_state_open(dir) == -1);
  CHECK(chmod(dir, 0755) == 0);
  CHECK(sg_upd_state_open(dir) == 0);

  /* Absent is not a fault; a value comes back as written. */
  CHECK(sg_upd_state_read(&got) == 1);
  CHECK(sg_upd_marker_read(&gm) == 1);
  CHECK(sg_upd_state_write(&v) == 0);
  CHECK(sg_upd_state_read(&got) == 0 && got.confirmed == 11 && got.trying == -1 && got.last_failed == -1);
  v.trying = 12;
  CHECK(sg_upd_state_write(&v) == 0);
  CHECK(sg_upd_state_read(&got) == 0 && got.trying == 12);
  CHECK(!exists("state.tmp"));

  /* A torn temporary file left by a power cut is ignored when read, and never built upon when written. */
  put_file("state.tmp", "99 9");
  CHECK(sg_upd_state_read(&got) == 0 && got.confirmed == 11 && got.trying == 12);
  v.trying = -1;
  v.last_failed = 12;
  CHECK(sg_upd_state_write(&v) == 0);
  CHECK(sg_upd_state_read(&got) == 0 && got.trying == -1 && got.last_failed == 12);
  CHECK(!exists("state.tmp"));
  /* A temporary file that is not a file (a directory where one should be) makes the write fail, and the old value
   * stays. */
  snprintf(path, sizeof path, "%s/state.tmp", dir);
  CHECK(mkdir(path, 0700) == 0);
  v.confirmed = 30;
  CHECK(sg_upd_state_write(&v) == -1);
  CHECK(sg_upd_state_read(&got) == 0 && got.confirmed == 11);
  CHECK(rmdir(path) == 0);

  /* A state file that is not of the form is a fault, never a first start; so is one that is not a plain file. */
  put_file("state", "11 - -");
  CHECK(sg_upd_state_read(&got) == -1);
  put_file("state", "");
  CHECK(sg_upd_state_read(&got) == -1);
  snprintf(path, sizeof path, "%s/state", dir);
  CHECK(unlink(path) == 0);
  CHECK(symlink("/etc/hostname", path) == 0);
  CHECK(sg_upd_state_read(&got) == -1);
  CHECK(unlink(path) == 0);
  CHECK(mkdir(path, 0700) == 0);
  CHECK(sg_upd_state_read(&got) == -1);
  CHECK(rmdir(path) == 0);

  /* The marker: written whole, read back, removed (twice is fine). */
  CHECK(sg_upd_marker_write(&m) == 0);
  CHECK(sg_upd_marker_read(&gm) == 0 && strcmp(gm.slot, "rootfs.1") == 0 && gm.counter == 12);
  snprintf(path, sizeof path, "%s/marker", dir);
  CHECK(stat(path, &st) == 0 && (st.st_mode & 022) == 0);
  CHECK(sg_upd_marker_remove() == 0);
  CHECK(sg_upd_marker_read(&gm) == 1);
  CHECK(sg_upd_marker_remove() == 0);
  put_file("marker", "switchedTo rootfs.1");
  CHECK(sg_upd_marker_read(&gm) == -1);
  CHECK(sg_upd_marker_remove() == 0);

  /* The confirming mark, `confirming <n>` or `marked-good <n>`: written whole, read back, removed; anything else is a
   * fault. */
  {
    int64_t c = 0;
    int marked = -1;
    static const char *bad[] = {"confirming 12", "confirming 0\n", "confirming 012\n", "confirming -\n", "confirming  12\n",
                                "Confirming 12\n", "confirming 9007199254740992\n", "confirming 12 \n", "marked-good 12",
                                "marked-good 0\n", "marked_good 12\n", "marked-good\n", "marked-good 12\nconfirming 12\n",
                                "rolled-back 0\n", "rolled_back 12\n", "rolled-back 12"};
    size_t i;
    CHECK(sg_upd_confirming_read(&c, &marked) == 1);
    CHECK(sg_upd_confirming_write(12, 0) == 0);
    CHECK(sg_upd_confirming_read(&c, &marked) == 0 && c == 12 && marked == 0);
    snprintf(path, sizeof path, "%s/confirming", dir);
    CHECK(stat(path, &st) == 0 && (st.st_mode & 022) == 0);
    CHECK(sg_upd_confirming_write(12, 1) == 0);
    CHECK(sg_upd_confirming_read(&c, &marked) == 0 && c == 12 && marked == 1);
    CHECK(sg_upd_confirming_write(12, 2) == 0);
    CHECK(sg_upd_confirming_read(&c, &marked) == 0 && c == 12 && marked == 2);
    CHECK(sg_upd_confirming_write(12, 3) == -1);
    CHECK(sg_upd_confirming_remove() == 0 && sg_upd_confirming_read(&c, &marked) == 1 && sg_upd_confirming_remove() == 0);
    CHECK(sg_upd_confirming_write(0, 0) == -1 && sg_upd_confirming_read(&c, &marked) == 1);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
      put_file("confirming", bad[i]);
      CHECK(sg_upd_confirming_read(&c, &marked) == -1);
    }
    CHECK(sg_upd_confirming_remove() == 0);
  }

  sg_upd_state_close();
  snprintf(path, sizeof path, "%s/state", dir);
  unlink(path);
  rmdir(dir);
  printf("%d/%d checks passed\n", checked - failed, checked);
  return failed ? 1 : 0;
}
