/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sg/core.h"

static const char *const names[SG_STORE_KEYS] = {"seed", "device_id", "code", "confirmed"};
static int dir_fd = -1;

/* The directory itself is synced after a name in it changed: a rename is not on the disk until then. */
static int sync_dir(void) { return fsync(dir_fd) == 0 ? 0 : -1; }

int sg_store_open(const char *dir, int create) {
  struct stat st;
  int fd;
  if (dir_fd >= 0) {
    close(dir_fd);
    dir_fd = -1;
  }
  if (create && mkdir(dir, 0700) != 0 && errno != EEXIST) return -1;
  fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return -1;
  /* Asked of the open directory, not of its name: what was checked is what is used. */
  if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0) {
    close(fd);
    return -1;
  }
  /* One process at a time, for as long as it runs: two would each read no key and make one, and only the last
   * written would be on the disk. The lock goes with the process. */
  if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
    close(fd);
    return -1;
  }
  dir_fd = fd;
  return 0;
}

int sg_store_get(sg_store_key key, void *out, size_t cap) {
  struct stat st;
  ssize_t n;
  size_t got = 0;
  int fd;
  if (dir_fd < 0 || key >= SG_STORE_KEYS || cap == 0) return SG_STORE_FAULT;
  fd = openat(dir_fd, names[key], O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) return errno == ENOENT ? SG_STORE_ABSENT : SG_STORE_FAULT;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0 ||
      st.st_size < 0 || (size_t)st.st_size > cap - 1) {
    close(fd);
    return SG_STORE_FAULT;
  }
  while (got < (size_t)st.st_size) {
    n = read(fd, (char *)out + got, (size_t)st.st_size - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      close(fd);
      sg_wipe(out, cap);
      return SG_STORE_FAULT;
    }
    got += (size_t)n;
  }
  close(fd);
  ((char *)out)[got] = 0;
  return (int)got;
}

int sg_store_set(sg_store_key key, const void *value, size_t len) {
  char fresh[32];
  size_t put = 0;
  int fd;
  if (dir_fd < 0 || key >= SG_STORE_KEYS) return -1;
  snprintf(fresh, sizeof fresh, "%s.new", names[key]);
  /* Whatever an earlier, interrupted write left under this name is not built upon. */
  if (unlinkat(dir_fd, fresh, 0) != 0 && errno != ENOENT) return -1;
  fd = openat(dir_fd, fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  while (put < len) {
    ssize_t n = write(fd, (const char *)value + put, len - put);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    put += (size_t)n;
  }
  if (put != len || fsync(fd) != 0) {
    close(fd);
    unlinkat(dir_fd, fresh, 0);
    return -1;
  }
  if (close(fd) != 0) {
    unlinkat(dir_fd, fresh, 0);
    return -1;
  }
  if (renameat(dir_fd, fresh, dir_fd, names[key]) != 0) {
    unlinkat(dir_fd, fresh, 0);
    return -1;
  }
  return sync_dir();
}

int sg_store_erase(sg_store_key key) {
  char fresh[32];
  if (dir_fd < 0 || key >= SG_STORE_KEYS) return -1;
  snprintf(fresh, sizeof fresh, "%s.new", names[key]);
  if (unlinkat(dir_fd, fresh, 0) != 0 && errno != ENOENT) return -1;
  if (unlinkat(dir_fd, names[key], 0) != 0 && errno != ENOENT) return -1;
  return sync_dir();
}

int sg_store_wipe(void) {
  /* The key goes first, and its absence is what says a wipe was begun: the next start finds no key and erases every
   * pairing value before it makes a new one (load_identity in app.c), so the pairing of a wipe cut short by a power cut or
   * a failed erase goes there. Erasing the key last would let a cut leave the old key without its pairing, which a
   * restart pairs again as the old device. A key that cannot be erased stops the wipe with nothing touched. */
  static const sg_store_key order[] = {SG_STORE_CONFIRMED, SG_STORE_DEVICE_ID, SG_STORE_CODE};
  size_t i;
  int result = 0;
  if (sg_store_erase(SG_STORE_SEED) != 0) return -1;
  for (i = 0; i < sizeof order / sizeof order[0]; i++) if (sg_store_erase(order[i]) != 0) result = -1;
  return result;
}
