/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "update_state.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define COUNTER_MAX 9007199254740991LL
#define FILE_MAX 64

static int dir_fd = -1;

int sg_upd_state_open(const char *dir) {
  struct stat st;
  int fd;
  sg_upd_state_close();
  fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) return -1;
  if (fstat(fd, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 022) != 0) {
    close(fd);
    return -1;
  }
  dir_fd = fd;
  return 0;
}

int sg_upd_state_dir_fd(void) { return dir_fd; }

void sg_upd_state_close(void) {
  if (dir_fd >= 0) close(dir_fd);
  dir_fd = -1;
}

int sg_upd_file_write(int dfd, const char *name, const void *data, size_t len) {
  char fresh[64];
  size_t put = 0;
  int fd;
  if (dfd < 0 || strlen(name) + 5 > sizeof fresh) return -1;
  snprintf(fresh, sizeof fresh, "%s.tmp", name);
  /* Whatever an earlier, interrupted write left under this name is never built upon. */
  if (unlinkat(dfd, fresh, 0) != 0 && errno != ENOENT) return -1;
  fd = openat(dfd, fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
  if (fd < 0) return -1;
  while (put < len) {
    ssize_t n = write(fd, (const char *)data + put, len - put);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    put += (size_t)n;
  }
  if (put != len || fsync(fd) != 0) {
    close(fd);
    unlinkat(dfd, fresh, 0);
    return -1;
  }
  if (close(fd) != 0 || renameat(dfd, fresh, dfd, name) != 0) {
    unlinkat(dfd, fresh, 0);
    return -1;
  }
  /* The rename itself is on the disk only once the directory is. */
  return fsync(dfd) == 0 ? 0 : -1;
}

/* 0 found (`out` NUL-terminated, its length in `len`), 1 absent, -1 a fault. */
static int read_file(const char *name, char *out, size_t cap, size_t *len) {
  struct stat st;
  size_t got = 0;
  int fd;
  if (dir_fd < 0) return -1;
  fd = openat(dir_fd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  if (fd < 0) return errno == ENOENT ? 1 : -1;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || st.st_size < 0 || (size_t)st.st_size >= cap) {
    close(fd);
    return -1;
  }
  while (got < (size_t)st.st_size) {
    ssize_t n = read(fd, out + got, (size_t)st.st_size - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) {
      close(fd);
      return -1;
    }
    got += (size_t)n;
  }
  close(fd);
  out[got] = 0;
  *len = got;
  return 0;
}

/* A counter in digits, no leading zero, from `min` to 2^53 - 1; or "-" for empty (-1) when `empty_ok`. Advances `p`. */
static int read_counter(const char **p, const char *end, int64_t min, int empty_ok, int64_t *out) {
  const char *s = *p;
  int64_t v = 0;
  if (empty_ok && s < end && *s == '-') {
    *out = -1;
    *p = s + 1;
    return 1;
  }
  if (s >= end || *s < '0' || *s > '9' || (*s == '0' && s + 1 < end && s[1] >= '0' && s[1] <= '9')) return 0;
  while (s < end && *s >= '0' && *s <= '9') {
    int64_t d = *s - '0';
    /* Checked before it is added: v stays at most 2^53 - 1, never near the edge of int64_t. */
    if (v > (COUNTER_MAX - d) / 10) return 0;
    v = v * 10 + d;
    s++;
  }
  if (v < min) return 0;
  *out = v;
  *p = s;
  return 1;
}

size_t sg_upd_state_format(const sg_upd_values *v, char *out, size_t cap) {
  char t[24], l[24];
  int n;
  if (v->confirmed < 0 || v->confirmed > COUNTER_MAX || v->trying == 0 || v->trying > COUNTER_MAX || v->last_failed == 0 ||
      v->last_failed > COUNTER_MAX || v->trying < -1 || v->last_failed < -1)
    return 0;
  snprintf(t, sizeof t, "%lld", (long long)v->trying);
  snprintf(l, sizeof l, "%lld", (long long)v->last_failed);
  n = snprintf(out, cap, "%lld %s %s\n", (long long)v->confirmed, v->trying < 0 ? "-" : t, v->last_failed < 0 ? "-" : l);
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

int sg_upd_state_parse(const char *text, size_t len, sg_upd_values *v) {
  const char *p = text, *end = text + len;
  sg_upd_values r;
  if (!read_counter(&p, end, 0, 0, &r.confirmed) || p >= end || *p++ != ' ') return -1;
  if (!read_counter(&p, end, 1, 1, &r.trying) || p >= end || *p++ != ' ') return -1;
  if (!read_counter(&p, end, 1, 1, &r.last_failed) || p >= end || *p++ != '\n' || p != end) return -1;
  *v = r;
  return 0;
}

size_t sg_upd_marker_format(const sg_upd_marker *m, char *out, size_t cap) {
  int n;
  if (!sg_upd_slot_ok(m->slot) || m->counter < 1 || m->counter > COUNTER_MAX) return 0;
  n = snprintf(out, cap, "switchedTo %s %lld\n", m->slot, (long long)m->counter);
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

int sg_upd_marker_parse(const char *text, size_t len, sg_upd_marker *m) {
  const char *p = text, *end = text + len, *slot;
  sg_upd_marker r;
  size_t n;
  if (len < 11 || memcmp(p, "switchedTo ", 11) != 0) return -1;
  p += 11;
  slot = p;
  while (p < end && *p != ' ') p++;
  n = (size_t)(p - slot);
  /* A NUL inside the token would make a shorter, valid name of it as a C string: refused. */
  if (n == 0 || n >= sizeof r.slot || p >= end || memchr(slot, 0, n) != NULL) return -1;
  memcpy(r.slot, slot, n);
  r.slot[n] = 0;
  if (!sg_upd_slot_ok(r.slot)) return -1;
  p++;
  if (!read_counter(&p, end, 1, 0, &r.counter) || p >= end || *p++ != '\n' || p != end) return -1;
  *m = r;
  return 0;
}

size_t sg_upd_confirming_format(int64_t counter, int marked, char *out, size_t cap) {
  int n;
  if (counter < 1 || counter > COUNTER_MAX) return 0;
  if (marked < 0 || marked > 2) return 0;
  n = snprintf(out, cap, "%s %lld\n", marked == 2 ? "rolled-back" : marked ? "marked-good" : "confirming", (long long)counter);
  return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

int sg_upd_confirming_parse(const char *text, size_t len, int64_t *counter, int *marked) {
  const char *p = text, *end = text + len;
  int64_t c;
  int m;
  if (len >= 11 && memcmp(p, "confirming ", 11) == 0) {
    m = 0;
    p += 11;
  } else if (len >= 12 && memcmp(p, "marked-good ", 12) == 0) {
    m = 1;
    p += 12;
  } else if (len >= 12 && memcmp(p, "rolled-back ", 12) == 0) {
    m = 2;
    p += 12;
  } else {
    return -1;
  }
  if (!read_counter(&p, end, 1, 0, &c) || p >= end || *p++ != '\n' || p != end) return -1;
  *counter = c;
  *marked = m;
  return 0;
}

int sg_upd_confirming_read(int64_t *counter, int *marked) {
  char text[FILE_MAX];
  size_t len;
  int r = read_file("confirming", text, sizeof text, &len);
  if (r != 0) return r;
  return sg_upd_confirming_parse(text, len, counter, marked) == 0 ? 0 : -1;
}

int sg_upd_confirming_write(int64_t counter, int marked) {
  char text[FILE_MAX];
  size_t len = sg_upd_confirming_format(counter, marked, text, sizeof text);
  return len ? sg_upd_file_write(dir_fd, "confirming", text, len) : -1;
}

int sg_upd_confirming_remove(void) {
  if (dir_fd < 0) return -1;
  if (unlinkat(dir_fd, "confirming", 0) != 0 && errno != ENOENT) return -1;
  return fsync(dir_fd) == 0 ? 0 : -1;
}

int sg_upd_state_read(sg_upd_values *v) {
  char text[FILE_MAX];
  size_t len;
  int r = read_file("state", text, sizeof text, &len);
  if (r != 0) return r;
  return sg_upd_state_parse(text, len, v) == 0 ? 0 : -1;
}

int sg_upd_state_write(const sg_upd_values *v) {
  char text[FILE_MAX];
  size_t len = sg_upd_state_format(v, text, sizeof text);
  return len ? sg_upd_file_write(dir_fd, "state", text, len) : -1;
}

int sg_upd_marker_read(sg_upd_marker *m) {
  char text[FILE_MAX];
  size_t len;
  int r = read_file("marker", text, sizeof text, &len);
  if (r != 0) return r;
  return sg_upd_marker_parse(text, len, m) == 0 ? 0 : -1;
}

int sg_upd_marker_write(const sg_upd_marker *m) {
  char text[FILE_MAX];
  size_t len = sg_upd_marker_format(m, text, sizeof text);
  return len ? sg_upd_file_write(dir_fd, "marker", text, len) : -1;
}

int sg_upd_marker_remove(void) {
  if (dir_fd < 0) return -1;
  /* Gone already is not proof that its removal is on the disk (an earlier removal whose directory sync failed): the
   * directory is synced either way. */
  if (unlinkat(dir_fd, "marker", 0) != 0 && errno != ENOENT) return -1;
  return fsync(dir_fd) == 0 ? 0 : -1;
}
