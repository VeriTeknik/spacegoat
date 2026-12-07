/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "store.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static char dir[256];
static void path_of(char *out, size_t cap, const char *name) { snprintf(out, cap, "%s/%s", dir, name); }

int main(void) {
  char buf[64], path[512];
  struct stat st;
  snprintf(dir, sizeof dir, "/tmp/sg-store-test-XXXXXX");
  if (!mkdtemp(dir)) return 2;
  rmdir(dir);

  /* A directory that is not there is a fault: making it would turn a volume that failed to mount into a new
   * device. Only the installer, or a person who asks for it, makes one. */
  CHECK(sg_store_open(dir, 0) == -1);
  CHECK(access(dir, F_OK) != 0);
  CHECK(sg_store_open(dir, 1) == 0);
  CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);

  /* Absent is not a fault. */
  CHECK(sg_store_get(SG_STORE_SEED, buf, sizeof buf) == SG_STORE_ABSENT);

  /* A value comes back whole, and its file is the owner's alone. */
  CHECK(sg_store_set(SG_STORE_DEVICE_ID, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", 36) == 0);
  CHECK(sg_store_get(SG_STORE_DEVICE_ID, buf, sizeof buf) == 36);
  CHECK(strcmp(buf, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9") == 0);
  path_of(path, sizeof path, "device_id");
  CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);

  /* Bytes, not only text: a key may hold a zero. */
  {
    unsigned char seed[32], back[33];
    int i;
    for (i = 0; i < 32; i++) seed[i] = (unsigned char)(i * 7);
    seed[5] = 0;
    CHECK(sg_store_set(SG_STORE_SEED, seed, 32) == 0);
    CHECK(sg_store_get(SG_STORE_SEED, back, sizeof back) == 32);
    CHECK(memcmp(seed, back, 32) == 0);
  }

  /* A value that does not fit is a fault, never a shorter value. */
  CHECK(sg_store_get(SG_STORE_DEVICE_ID, buf, 36) == SG_STORE_FAULT);
  CHECK(sg_store_get(SG_STORE_DEVICE_ID, buf, 37) == 36);

  /* Writing over a value leaves no temporary file behind, and the new value is whole. */
  CHECK(sg_store_set(SG_STORE_CODE, "ACDEFGHJ", 8) == 0);
  CHECK(sg_store_set(SG_STORE_CODE, "KLMNPQRT", 8) == 0);
  CHECK(sg_store_get(SG_STORE_CODE, buf, sizeof buf) == 8 && strcmp(buf, "KLMNPQRT") == 0);
  path_of(path, sizeof path, "code.new");
  CHECK(access(path, F_OK) != 0);

  /* A half-written file left by a power cut is not the value: the old one stands. */
  {
    int fd;
    path_of(path, sizeof path, "code.new");
    fd = open(path, O_WRONLY | O_CREAT, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, "ZZ", 2) == 2);
    close(fd);
    CHECK(sg_store_get(SG_STORE_CODE, buf, sizeof buf) == 8 && strcmp(buf, "KLMNPQRT") == 0);
    CHECK(sg_store_set(SG_STORE_CODE, "UVWXY346", 8) == 0);
    CHECK(sg_store_get(SG_STORE_CODE, buf, sizeof buf) == 8 && strcmp(buf, "UVWXY346") == 0);
  }

  /* Erasing what is not there is not a failure; erased is absent. */
  CHECK(sg_store_erase(SG_STORE_CONFIRMED) == 0);
  CHECK(sg_store_erase(SG_STORE_CODE) == 0);
  CHECK(sg_store_get(SG_STORE_CODE, buf, sizeof buf) == SG_STORE_ABSENT);

  /* What cannot be read is a fault, not "absent": a directory where the value should be, a file others may
   * write, a link to somewhere else. */
  path_of(path, sizeof path, "confirmed");
  CHECK(mkdir(path, 0700) == 0);
  CHECK(sg_store_get(SG_STORE_CONFIRMED, buf, sizeof buf) == SG_STORE_FAULT);
  CHECK(rmdir(path) == 0);
  {
    int fd = open(path, O_WRONLY | O_CREAT, 0666);
    CHECK(fd >= 0);
    CHECK(write(fd, "x", 1) == 1);
    close(fd);
    CHECK(chmod(path, 0666) == 0);
    CHECK(sg_store_get(SG_STORE_CONFIRMED, buf, sizeof buf) == SG_STORE_FAULT);
    CHECK(unlink(path) == 0);
  }
  {
    char target[512];
    path_of(target, sizeof target, "device_id");
    CHECK(symlink(target, path) == 0);
    CHECK(sg_store_get(SG_STORE_CONFIRMED, buf, sizeof buf) == SG_STORE_FAULT);
    CHECK(unlink(path) == 0);
  }

  /* Everything goes, the key included. */
  CHECK(sg_store_wipe() == 0);
  CHECK(sg_store_get(SG_STORE_SEED, buf, sizeof buf) == SG_STORE_ABSENT);
  CHECK(sg_store_get(SG_STORE_DEVICE_ID, buf, sizeof buf) == SG_STORE_ABSENT);

  /* The key goes first. A key that cannot be erased stops the wipe before anything else is touched: the device is
   * still the paired device it was, never the old key without its pairing (which a restart would pair again as the
   * old identity). Once the key is gone a wipe cut short is finished by the next start, which erases every pairing
   * value before it makes a new key. A directory with a file in it stands for a value that cannot be erased. */
  {
    char inner[600];
    CHECK(sg_store_set(SG_STORE_SEED, "0123456789abcdef0123456789abcdef", 32) == 0);
    CHECK(sg_store_set(SG_STORE_DEVICE_ID, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", 36) == 0);
    CHECK(sg_store_set(SG_STORE_CONFIRMED, "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9", 36) == 0);
    CHECK(sg_store_erase(SG_STORE_SEED) == 0);
    path_of(path, sizeof path, "seed");
    snprintf(inner, sizeof inner, "%s/x", path);
    CHECK(mkdir(path, 0700) == 0);
    CHECK(close(open(inner, O_WRONLY | O_CREAT, 0600)) == 0);
    CHECK(sg_store_wipe() == -1);
    CHECK(sg_store_get(SG_STORE_DEVICE_ID, buf, sizeof buf) == 36);
    CHECK(sg_store_get(SG_STORE_CONFIRMED, buf, sizeof buf) == 36);
    CHECK(unlink(inner) == 0 && rmdir(path) == 0);
    /* The key goes, a pairing value does not: the wipe says so, and the key stays gone. */
    CHECK(sg_store_set(SG_STORE_SEED, "0123456789abcdef0123456789abcdef", 32) == 0);
    path_of(path, sizeof path, "device_id");
    CHECK(unlink(path) == 0);
    snprintf(inner, sizeof inner, "%s/x", path);
    CHECK(mkdir(path, 0700) == 0);
    CHECK(close(open(inner, O_WRONLY | O_CREAT, 0600)) == 0);
    CHECK(sg_store_wipe() == -1);
    CHECK(sg_store_get(SG_STORE_SEED, buf, sizeof buf) == SG_STORE_ABSENT);
    CHECK(sg_store_get(SG_STORE_CONFIRMED, buf, sizeof buf) == SG_STORE_ABSENT);
    CHECK(unlink(inner) == 0 && rmdir(path) == 0);
  }

  /* A key outside the list is a fault, whatever its sign. */
  CHECK(sg_store_get((sg_store_key)-1, buf, sizeof buf) == SG_STORE_FAULT);
  CHECK(sg_store_set((sg_store_key)-1, "x", 1) == -1);
  CHECK(sg_store_erase((sg_store_key)-1) == -1);

  /* One process at a time: another process's opening of the same directory is refused while this one holds it, so
   * that two processes never make two keys for one device. */
  {
    pid_t child = fork();
    int status = 0;
    if (child == 0) _exit(sg_store_open(dir, 0) == -1 ? 0 : 1);
    CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 0);
  }

  /* A directory others can enter is refused. */
  CHECK(chmod(dir, 0755) == 0);
  CHECK(sg_store_open(dir, 0) == -1);
  CHECK(chmod(dir, 0700) == 0);
  CHECK(sg_store_open(dir, 0) == 0);
  /* Not a directory. */
  path_of(path, sizeof path, "file");
  {
    int fd = open(path, O_WRONLY | O_CREAT, 0600);
    close(fd);
    CHECK(sg_store_open(path, 0) == -1);
    unlink(path);
  }
  rmdir(dir);
  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
