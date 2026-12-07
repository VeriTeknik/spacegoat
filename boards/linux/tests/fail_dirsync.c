/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * For the tests only, never installed: loaded with LD_PRELOAD into the card service, it makes every fsync of a
 * directory fail (EIO), as a full or failing disk can. A file's own fsync is left as it is.
 * tests/cards_state_test.py uses it.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <sys/stat.h>
#include <unistd.h>

int fsync(int fd) {
  static int (*real)(int);
  struct stat st;
  if (fstat(fd, &st) == 0 && S_ISDIR(st.st_mode)) {
    errno = EIO;
    return -1;
  }
  if (!real) real = (int (*)(int))dlsym(RTLD_NEXT, "fsync");
  return real ? real(fd) : -1;
}
