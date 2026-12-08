/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-update: the device's software updater (spec/update.md). It runs as its own user, never the display's, started
 * at boot, when the display writes a hint, and by a timer; one run does what is due now and ends:
 *
 *   sg-update [--state DIR] [--run DIR] [--hint FILE] [--identity DIR] [--image FILE]
 *             [--config FILE | --hub https://host[:port] [--ca FILE]] [--trial-seconds N]
 *
 * --state     the updater's files on the data partition (`state`, `marker`, the file being downloaded); it must exist
 *             and be this user's alone to write. Default /data/spacegoat/update.
 * --run       what lasts until the device starts again (the session). Default /run/spacegoat-update.
 * --hint      the file the display writes the hint's counter into (update.md section 6). Default
 *             /run/spacegoat-hint/counter. It is read as untrusted: a small plain file of digits.
 * --identity  a directory holding the device's `seed` and `device_id`, read only; on a device systemd hands them over
 *             as credentials (LoadCredential=), so the display's own directory stays the display's. Without them the
 *             start-up rule still runs and nothing is asked of the hub service. Default $CREDENTIALS_DIRECTORY.
 * --image     what the running image is: `family=`, `model=`, `counter=`, `version=`, one per line. Default
 *             /etc/spacegoat/image, on the verified root.
 * --config    the display's configuration, for the hub address (owned by root, writable by no one else). Default
 *             /etc/spacegoat/display.conf. --hub and --ca name the hub instead.
 * --platform  (the tests' build only) the stand-in's directory.
 *
 * Exit status: 0 when the run did what was due (a restart asked for included), 1 for a fault (storage that could not be
 * read or written as the rules need, or a rollback the platform would not carry out), 2 for a wrong command line or a
 * missing image description.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <sys/random.h>
#include <unistd.h>

#include "config.h"
#include "hub.h"
#include "sg/core.h"
#include "sg/release.h"
#include "sg_release_keys.h"
#include "update_flow.h"
#include "update_rauc.h"
#include "update_state.h"

#define RELEASE_PATH "/api/ops/devices/release"
#define ARTIFACT_PATH "/api/ops/devices/artifact/"
#define REPORT_PATH "/api/ops/devices/software"
#define COUNTER_MAX 9007199254740991LL

static struct {
  sg_hub_config hub;
  sg_identity id;
  int have_identity;
  char device_id[37];
  char state_dir[256], run_dir[256], hint_path[256];
  int state_fd, run_fd, part_fd;
  char part_name[80];
  sg_upd_platform platform;
  uint64_t clock_base;
  char family[9], model[33], version[15];
  int64_t image_counter;
} u = {.state_fd = -1, .run_fd = -1, .part_fd = -1};

/* ---- small readers ---- */

/* A whole small file into `out` (NUL-terminated); its length, or -1. Not followed if a link, not waited for if a pipe;
 * with `own` set, refused unless it is this user's and no one else can write it. */
static ssize_t read_small_as(int dir_fd, const char *path, char *out, size_t cap, int own) {
  struct stat st;
  size_t got = 0;
  int fd = dir_fd >= 0 ? openat(dir_fd, path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC)
                       : open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return -1;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (size_t)st.st_size >= cap ||
      (own && (st.st_uid != geteuid() || (st.st_mode & 022) != 0))) {
    close(fd);
    return -1;
  }
  while (got < (size_t)st.st_size) {
    ssize_t n = read(fd, out + got, (size_t)st.st_size - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += (size_t)n;
  }
  close(fd);
  if (got != (size_t)st.st_size) return -1;
  out[got] = 0;
  return (ssize_t)got;
}

static ssize_t read_small(int dir_fd, const char *path, char *out, size_t cap) { return read_small_as(dir_fd, path, out, cap, 0); }

/* Digits only, no leading zero, `min` to 2^53 - 1. */
static int parse_counter(const char *s, size_t len, int64_t min, int64_t *out) {
  int64_t v = 0;
  size_t i;
  if (len == 0 || len > 16 || (s[0] == '0' && len > 1)) return -1;
  for (i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') return -1;
    v = v * 10 + (s[i] - '0');
  }
  if (v < min || v > COUNTER_MAX) return -1;
  *out = v;
  return 0;
}

static int matches(const char *s, const char *allowed, size_t min, size_t max) {
  size_t n = strlen(s), i;
  if (n < min || n > max) return 0;
  for (i = 0; i < n; i++) if (!strchr(allowed, s[i])) return 0;
  return 1;
}

/* The image description: four lines `key=value`, each once. */
static int read_image(const char *path) {
  char text[512], *line, *save = NULL;
  unsigned seen = 0;
  ssize_t n = read_small(-1, path, text, sizeof text);
  if (n < 0) return -1;
  for (line = strtok_r(text, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
    char *eq = strchr(line, '=');
    const char *value;
    if (!eq) return -1;
    *eq = 0;
    value = eq + 1;
    if (strcmp(line, "family") == 0 && !(seen & 1u) && (strcmp(value, "gosterge") == 0 || strcmp(value, "hub") == 0)) {
      snprintf(u.family, sizeof u.family, "%s", value);
      seen |= 1u;
    } else if (strcmp(line, "model") == 0 && !(seen & 2u) && matches(value, "abcdefghijklmnopqrstuvwxyz0123456789-", 2, 32) && value[0] != '-') {
      snprintf(u.model, sizeof u.model, "%s", value);
      seen |= 2u;
    } else if (strcmp(line, "counter") == 0 && !(seen & 4u) && parse_counter(value, strlen(value), 0, &u.image_counter) == 0) {
      seen |= 4u;
    } else if (strcmp(line, "version") == 0 && !(seen & 8u) && matches(value, "0123456789.", 5, 14)) {
      unsigned a, b, c;
      char rest;
      if (sscanf(value, "%4u.%4u.%4u%c", &a, &b, &c, &rest) != 3) return -1;
      snprintf(u.version, sizeof u.version, "%s", value);
      seen |= 8u;
    } else {
      return -1;
    }
  }
  return seen == 15u ? 0 : -1;
}

static int read_identity(const char *dir) {
  uint8_t seed[33];
  char device_id[40];
  int dfd;
  ssize_t n;
  if (!dir || !dir[0]) return -1;
  dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd < 0) return -1;
  n = read_small(dfd, "device_id", device_id, sizeof device_id);
  if (n != 36 || !sg_is_device_id(device_id)) {
    close(dfd);
    return -1;
  }
  n = read_small(dfd, "seed", (char *)seed, sizeof seed);
  close(dfd);
  if (n != 32) {
    sg_wipe(seed, sizeof seed);
    return -1;
  }
  sg_identity_from_seed(&u.id, seed);
  sg_wipe(seed, sizeof seed);
  memcpy(u.device_id, device_id, sizeof u.device_id);
  u.have_identity = 1;
  return 0;
}

static int read_display_config(const char *path) {
  struct stat st;
  char text[SG_CONFIG_MAX + 1];
  sg_settings parsed;
  size_t got = 0;
  int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  memset(&parsed, 0, sizeof parsed);
  /* It says which server the device trusts: believed only when root alone could have written it. */
  if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) != 0 || st.st_size > SG_CONFIG_MAX) {
    if (fd >= 0) close(fd);
    return -1;
  }
  while (got < sizeof text) {
    ssize_t n = read(fd, text + got, sizeof text - got);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) break;
    got += (size_t)n;
  }
  close(fd);
  /* The same rule as --hub: an origin the transport would refuse at every request is no hub address at all, so that
   * no attempt starts that could only wait on "not now" until the run's time is up. */
  if (sg_config_parse(text, got, &parsed) != 0 || sg_hub_origin_ok(parsed.hub.origin) != 0) return -1;
  u.hub = parsed.hub;
  return 0;
}

/* ---- the session, under --run ---- */

static int write_session(const sg_upd_session *s) {
  char text[2 * SG_UPD_REPORT_MAX + 512], waits[SG_UPD_WAIT_SLOTS * 44 + 1];
  size_t i, at = 0;
  int n;
  waits[0] = 0;
  for (i = 0; i < SG_UPD_WAIT_SLOTS; i++)
    at += (size_t)snprintf(waits + at, sizeof waits - at, " %lld %llu", (long long)s->wait_counter[i], (unsigned long long)s->wait_until_s[i]);
  n = snprintf(text, sizeof text, "start_done %d\nrestart_pending %d\nstatus_seen %d\nlast_result %s\nwait%s\nclock_base %llu\nrefused %s\nreported %s\n",
               s->start_done, s->restart_pending, s->status_seen, s->last_result, waits, (unsigned long long)u.clock_base, s->refused,
               s->reported);
  return n > 0 && (size_t)n < sizeof text && sg_upd_file_write(u.run_fd, "session", text, (size_t)n) == 0 ? 0 : -1;
}

static int save_session(void *ctx, const sg_upd_session *s) {
  (void)ctx;
  return write_session(s);
}

static void log_line(void *ctx, const char *line) {
  (void)ctx;
  fprintf(stderr, "sg-update: %s\n", line);
}

/* Room on the state's file system for this user. */
static int room_for(void *ctx, uint64_t bytes) {
  struct statvfs fs;
  (void)ctx;
  if (fstatvfs(u.state_fd, &fs) != 0) return 0;
  return (uint64_t)fs.f_bavail >= bytes / (fs.f_frsize ? fs.f_frsize : 1) + 1;
}

/* 0 read, 1 absent (a new start), -1 unreadable. */
static int load_session(sg_upd_session *s) {
  char text[2 * SG_UPD_REPORT_MAX + 512], last[24];
  unsigned long long base;
  const char *rep, *p;
  ssize_t n;
  int a, b, c, used = -1;
  size_t i;
  struct stat st;
  sg_upd_session_init(s);
  /* Absent only when there is no such name at all: anything else that cannot be read is not a new start. */
  if (fstatat(u.run_fd, "session", &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT ? 1 : -1;
  n = read_small_as(u.run_fd, "session", text, sizeof text, 1);
  if (n < 0) return -1;
  /* `used` is set only when the scan reaches its end: a session cut short before it is not one this program wrote. */
  if (sscanf(text, "start_done %d\nrestart_pending %d\nstatus_seen %d\nlast_result %23s\nwait%n", &a, &b, &c, last, &used) != 4 ||
      used < 0)
    return -1;
  /* Each flag is 0 or 1, as written: any other number is not a session this program wrote. */
  if ((a != 0 && a != 1) || (b != 0 && b != 1) || (c != 0 && c != 1)) return -1;
  p = text + used;
  for (i = 0; i < SG_UPD_WAIT_SLOTS; i++) {
    long long counter;
    unsigned long long until;
    used = -1;
    if (sscanf(p, " %lld %llu%n", &counter, &until, &used) != 2 || used < 0 || counter < -1) return -1;
    s->wait_counter[i] = counter;
    s->wait_until_s[i] = until;
    p += used;
  }
  if (sscanf(p, "\nclock_base %llu\n", &base) != 1) return -1;
  {
    /* `refused <body>` then `reported <body>`, each one line. */
    const char *ref = strstr(p, "\nrefused "), *end;
    if (!ref) return -1;
    ref += 9;
    end = strstr(ref, "\nreported ");
    if (!end || (size_t)(end - ref) > SG_UPD_REPORT_MAX || memchr(ref, '\n', (size_t)(end - ref)) != NULL) return -1;
    memcpy(s->refused, ref, (size_t)(end - ref));
    s->refused[end - ref] = 0;
    p = end;
  }
  rep = strstr(p, "\nreported ");
  if (!rep) return -1;
  rep += 10;
  if (strlen(rep) == 0 || rep[strlen(rep) - 1] != '\n' || strlen(rep) - 1 > SG_UPD_REPORT_MAX) return -1;
  memcpy(s->reported, rep, strlen(rep) - 1);
  s->reported[strlen(rep) - 1] = 0;
  s->start_done = a;
  s->restart_pending = b;
  s->status_seen = c;
  snprintf(s->last_result, sizeof s->last_result, "%s", last);
  u.clock_base = base;
  return 0;
}

/* ---- the clock ---- */

static uint64_t boot_clock(void) {
  struct timespec ts;
#ifdef CLOCK_BOOTTIME
  clock_gettime(CLOCK_BOOTTIME, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec;
}

static uint64_t now_s(void *ctx) {
  (void)ctx;
  return boot_clock() - u.clock_base;
}

static void sleep_s(void *ctx, uint32_t seconds) {
  struct timespec left;
  (void)ctx;
#ifdef SG_UPDATE_STANDIN
  /* The tests' build waits a hundredth of every wait: the waits' lengths are update_flow_test.c's to check. */
  left.tv_sec = (time_t)(seconds / 100u);
  left.tv_nsec = (long)(seconds % 100u) * 10000000L;
#else
  left.tv_sec = (time_t)seconds;
  left.tv_nsec = 0;
#endif
  while (nanosleep(&left, &left) != 0 && errno == EINTR) {}
}

static uint32_t random32(void *ctx) {
  uint32_t r = 0;
  (void)ctx;
#ifdef __linux__
  if (getrandom(&r, sizeof r, 0) != (ssize_t)sizeof r) r = 0;
#else
  if (getentropy(&r, sizeof r) != 0) r = 0;
#endif
  return r;
}

/* The display's hint: a plain file of a counter in digits, a line end allowed after it. -1 for anything else. */
static int64_t hint(void *ctx) {
  char text[24];
  int64_t v;
  ssize_t n;
  (void)ctx;
  n = read_small(-1, u.hint_path, text, sizeof text);
  if (n <= 0) return -1;
  if (text[n - 1] == '\n') n--;
  return parse_counter(text, (size_t)n, 1, &v) == 0 ? v : -1;
}

/* ---- storage ---- */

static int read_values(void *ctx, sg_upd_values *v) { (void)ctx; return sg_upd_state_read(v); }
static int write_values(void *ctx, const sg_upd_values *v) { (void)ctx; return sg_upd_state_write(v); }
static int read_marker(void *ctx, sg_upd_marker *m) { (void)ctx; return sg_upd_marker_read(m); }
static int write_marker(void *ctx, const sg_upd_marker *m) { (void)ctx; return sg_upd_marker_write(m); }
static int remove_marker(void *ctx) { (void)ctx; return sg_upd_marker_remove(); }
static int read_confirming(void *ctx, int64_t *c, int *marked) { (void)ctx; return sg_upd_confirming_read(c, marked); }
static int write_confirming(void *ctx, int64_t c, int marked) { (void)ctx; return sg_upd_confirming_write(c, marked); }
static int remove_confirming(void *ctx) { (void)ctx; return sg_upd_confirming_remove(); }

/* ---- the platform ---- */

static int running_slot(void *ctx, char out[SG_UPD_SLOT_MAX]) { (void)ctx; return u.platform.running_slot(u.platform.ctx, out); }
static int set_boot_target(void *ctx, const char *slot) { (void)ctx; return u.platform.set_boot_target(u.platform.ctx, slot); }
static int mark_good(void *ctx) { (void)ctx; return u.platform.mark_good(u.platform.ctx); }
static int boot_target(void *ctx, char out[SG_UPD_SLOT_MAX]) { (void)ctx; return u.platform.boot_target(u.platform.ctx, out); }
static int roll_back(void *ctx) { (void)ctx; return u.platform.roll_back(u.platform.ctx); }
static int restart(void *ctx) { (void)ctx; return u.platform.restart(u.platform.ctx); }
static int install(void *ctx, int64_t counter, char slot_out[SG_UPD_SLOT_MAX]) {
  char path[sizeof u.state_dir + sizeof u.part_name + 2];
  (void)ctx;
  if (u.part_fd < 0) return -1;
  /* The whole file is on the disk before it is handed on. */
  if (fsync(u.part_fd) != 0) return -1;
  snprintf(path, sizeof path, "%s/%s", u.state_dir, u.part_name);
  return u.platform.install(u.platform.ctx, path, counter, slot_out);
}

/* ---- the hub service ---- */

static int status(void *ctx) {
  static char body[SG_STATUS_BODY_MAX + 2];
  sg_status_reply reply;
  sg_status_body parsed;
  (void)ctx;
  if (!u.have_identity) return 0;
  sg_hub_status(&u.hub, &u.id, u.device_id, &reply, body);
  return reply.transport == SG_TRANSPORT_OK && reply.http_status == 200 && sg_status_parse(reply.body, reply.body_len, &parsed) == SG_PARSE_OK;
}

static sg_upd_answer release(void *ctx, uint8_t *buf, size_t cap) {
  static char body[SG_RELEASE_ENVELOPE_MAX + 2];
  sg_upd_answer a = {0, 0};
  (void)ctx;
  if (!u.have_identity || cap > SG_RELEASE_ENVELOPE_MAX) return a;
  sg_hub_get(&u.hub, &u.id, u.device_id, RELEASE_PATH, body, cap, &a.http_status, &a.body_len);
  memcpy(buf, body, a.body_len);
  return a;
}

static sg_upd_answer report(void *ctx, const char *body, size_t len) {
  sg_upd_answer a = {0, 0};
  (void)ctx;
  if (!u.have_identity) return a;
  sg_hub_post(&u.hub, &u.id, u.device_id, REPORT_PATH, body, len, &a.http_status);
  return a;
}

static int artifact(void *ctx, const char *sha, int64_t start, const sg_upd_sink *sink, void *sink_ctx) {
  char path[sizeof ARTIFACT_PATH + 65];
  sg_hub_stream stream;
  (void)ctx;
  if (!u.have_identity) return 0;
  stream.head = sink->head;
  stream.body = sink->body;
  snprintf(path, sizeof path, "%s%s", ARTIFACT_PATH, sha);
  return sg_hub_stream_get(&u.hub, &u.id, u.device_id, path, start, &stream, sink_ctx);
}

/* ---- the downloaded file, `<sha256>.part` under --state ---- */

static void drop_other_parts(const char *keep) {
  int fd = dup(u.state_fd);
  DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
  struct dirent *e;
  if (!d) {
    if (fd >= 0) close(fd);
    return;
  }
  rewinddir(d);
  while ((e = readdir(d)) != NULL) {
    size_t n = strlen(e->d_name);
    if (n > 5 && strcmp(e->d_name + n - 5, ".part") == 0 && (!keep || strcmp(e->d_name, keep) != 0)) unlinkat(u.state_fd, e->d_name, 0);
  }
  closedir(d);
}

static int part_open(void *ctx, const char *sha, uint64_t *held) {
  struct stat st;
  (void)ctx;
  if (u.part_fd >= 0) close(u.part_fd);
  snprintf(u.part_name, sizeof u.part_name, "%s.part", sha);
  /* A file of another release is never continued into this one. */
  drop_other_parts(u.part_name);
  /* One left from an earlier run is continued only when it is a plain file of this user's alone, mode 0600, with no
   * other name: anything else is removed and the download starts again. */
  u.part_fd = openat(u.state_fd, u.part_name, O_RDWR | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (u.part_fd >= 0 && (fstat(u.part_fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 07777) != 0600 ||
                         st.st_nlink != 1)) {
    close(u.part_fd);
    u.part_fd = -1;
    fprintf(stderr, "sg-update: a downloaded file that is not this user's alone was removed\n");
    if (unlinkat(u.state_fd, u.part_name, 0) != 0) return -1;
  } else if (u.part_fd < 0 && errno != ENOENT) {
    /* A link or something that cannot be opened: removed, never followed. */
    if (unlinkat(u.state_fd, u.part_name, 0) != 0 && unlinkat(u.state_fd, u.part_name, AT_REMOVEDIR) != 0) return -1;
  }
  if (u.part_fd < 0) u.part_fd = openat(u.state_fd, u.part_name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (u.part_fd < 0 || fstat(u.part_fd, &st) != 0 || !S_ISREG(st.st_mode) || lseek(u.part_fd, 0, SEEK_END) < 0) return -1;
  *held = (uint64_t)st.st_size;
  return 0;
}

static int part_reset(void *ctx) {
  (void)ctx;
  return u.part_fd >= 0 && ftruncate(u.part_fd, 0) == 0 && lseek(u.part_fd, 0, SEEK_SET) == 0 ? 0 : -1;
}

static int part_append(void *ctx, const uint8_t *data, size_t len) {
  size_t put = 0;
  (void)ctx;
  while (put < len) {
    ssize_t n = write(u.part_fd, data + put, len - put);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    put += (size_t)n;
  }
  return 0;
}

/* The digest of the file as it is on the disk, read again from its start. */
static int part_sha256(void *ctx, uint8_t out[32]) {
  struct stat st;
  void *map;
  (void)ctx;
  if (u.part_fd < 0 || fstat(u.part_fd, &st) != 0 || st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)SIZE_MAX) return -1;
  if (st.st_size == 0) {
    sg_sha256(NULL, 0, out);
    return 0;
  }
  map = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, u.part_fd, 0);
  if (map == MAP_FAILED) return -1;
  sg_sha256(map, (size_t)st.st_size, out);
  munmap(map, (size_t)st.st_size);
  return 0;
}

static void part_remove(void *ctx) {
  (void)ctx;
  if (u.part_fd >= 0) close(u.part_fd);
  u.part_fd = -1;
  if (u.part_name[0]) unlinkat(u.state_fd, u.part_name, 0);
  u.part_name[0] = 0;
}

static int usage(const char *self) {
  fprintf(stderr, "usage: %s [--state DIR] [--run DIR] [--hint FILE] [--identity DIR] [--image FILE] [--config FILE | --hub URL [--ca FILE]] [--trial-seconds N]%s\n",
          self,
#ifdef SG_UPDATE_STANDIN
          " --platform DIR"
#else
          ""
#endif
  );
  return 2;
}

int main(int argc, char **argv) {
  static const sg_upd_ops ops = {NULL, read_values, write_values, read_marker, write_marker, remove_marker, read_confirming, write_confirming, remove_confirming,
                                 save_session, running_slot,
                                 install, set_boot_target, mark_good, boot_target, roll_back, restart, status, release, report, artifact, part_open, part_reset,
                                 part_append, part_sha256, part_remove, now_s, sleep_s, random32, hint, room_for, log_line};
  const char *image = "/etc/spacegoat/image", *config = "/etc/spacegoat/display.conf", *identity = getenv("CREDENTIALS_DIRECTORY");
  const char *hub = NULL, *ca = NULL, *platform = NULL;
  sg_upd_session session;
  sg_upd_device dev;
  sg_upd_outcome out;
  long trial_s = 600;
  int i, r;
  snprintf(u.state_dir, sizeof u.state_dir, "%s", "/data/spacegoat/update");
  snprintf(u.run_dir, sizeof u.run_dir, "%s", "/run/spacegoat-update");
  snprintf(u.hint_path, sizeof u.hint_path, "%s", "/run/spacegoat-hint/counter");
  for (i = 1; i + 1 < argc; i += 2) {
    const char *k = argv[i], *v = argv[i + 1];
    if (strlen(v) >= 200) return usage(argv[0]);
    if (strcmp(k, "--state") == 0) snprintf(u.state_dir, sizeof u.state_dir, "%s", v);
    else if (strcmp(k, "--run") == 0) snprintf(u.run_dir, sizeof u.run_dir, "%s", v);
    else if (strcmp(k, "--hint") == 0) snprintf(u.hint_path, sizeof u.hint_path, "%s", v);
    else if (strcmp(k, "--identity") == 0) identity = v;
    else if (strcmp(k, "--image") == 0) image = v;
    else if (strcmp(k, "--config") == 0) config = v;
    else if (strcmp(k, "--hub") == 0) hub = v;
    else if (strcmp(k, "--ca") == 0) ca = v;
    else if (strcmp(k, "--trial-seconds") == 0) {
      char *end = NULL;
      errno = 0;
      trial_s = strtol(v, &end, 10);
      if (errno != 0 || end == v || *end != 0) return usage(argv[0]);
    }
#ifdef SG_UPDATE_STANDIN
    else if (strcmp(k, "--platform") == 0) platform = v;
#endif
    else return usage(argv[0]);
  }
  if (i != argc || trial_s < 60 || trial_s > 86400) return usage(argv[0]);
  if (read_image(image) != 0) {
    fprintf(stderr, "sg-update: %s does not describe this image (family=, model=, counter=, version=)\n", image);
    return 2;
  }
  if (sg_hub_global_init() != 0) return 1;
  if (hub) {
    if (sg_hub_origin_ok(hub) != 0 || strlen(hub) >= sizeof u.hub.origin || (ca && strlen(ca) >= sizeof u.hub.ca_file)) return usage(argv[0]);
    snprintf(u.hub.origin, sizeof u.hub.origin, "%s", hub);
    if (ca) snprintf(u.hub.ca_file, sizeof u.hub.ca_file, "%s", ca);
  } else if (read_display_config(config) != 0) {
    fprintf(stderr, "sg-update: %s gives no hub address that may be believed; nothing is asked of a hub service\n", config);
  }
  /* Not paired yet, or the credentials were not handed over: no request is made, the start-up rule still runs. */
  if (read_identity(identity) != 0) fprintf(stderr, "sg-update: no device identity; nothing is asked of the hub service\n");
  if (sg_upd_state_open(u.state_dir) != 0) {
    fprintf(stderr, "sg-update: %s is missing or not this user's alone to write\n", u.state_dir);
    return 1;
  }
  /* The directory as it was checked, for everything kept in it. */
  u.state_fd = sg_upd_state_dir_fd();
  /* One run at a time: a second one finds the first in its attempt and leaves (update.md section 6). */
  if (flock(u.state_fd, LOCK_EX | LOCK_NB) != 0) return 0;
  {
    struct stat st;
    u.run_fd = open(u.run_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (u.run_fd < 0 || fstat(u.run_fd, &st) != 0 || st.st_uid != geteuid() || (st.st_mode & 022) != 0) {
      fprintf(stderr, "sg-update: %s is missing or not this user's alone to write\n", u.run_dir);
      return 1;
    }
  }
  r = load_session(&session);
  if (r < 0) {
    fprintf(stderr, "sg-update: the session under %s cannot be read\n", u.run_dir);
    return 1;
  }
  if (r == 1) {
#ifdef SG_UPDATE_STANDIN
    /* The tests start the device many times on one machine: its boot clock starts at the first run of each start. */
    u.clock_base = boot_clock();
#else
    u.clock_base = 0;
#endif
    /* What lasts until the next start must be kept from the first run on: without it a second run in the same boot
     * would take the switch it made for a failed trial. */
    if (write_session(&session) != 0) {
      fprintf(stderr, "sg-update: the session under %s cannot be written\n", u.run_dir);
      return 1;
    }
  }
  fprintf(stderr, "sg-update: release keys: the %s set (%s, %s)\n", SG_RELEASE_KEYS_TEST ? "TEST" : "release", sg_release_keys[0].key_id,
          sg_release_keys[1].key_id);
  if (sg_upd_platform_open(&u.platform, platform) != 0) {
    fprintf(stderr, "sg-update: the platform cannot be reached\n");
    return 1;
  }
  dev.family = u.family;
  dev.model = u.model;
  dev.format = "rauc-bundle";
  dev.version = u.version;
  dev.image_counter = u.image_counter;
  dev.keys = sg_release_keys;
  dev.key_count = 2;
  dev.trial_s = (uint32_t)trial_s;
  dev.can_ask = u.have_identity && u.hub.origin[0] != 0;
  out = sg_upd_run(&ops, &dev, &session);
  if (write_session(&session) != 0) fprintf(stderr, "sg-update: the session could not be kept at the end of the run\n");
  if (u.part_fd >= 0) close(u.part_fd);
  sg_upd_platform_close(&u.platform);
  sg_identity_wipe(&u.id);
  sg_upd_state_close();
  /* A fault is storage that could not be read or written as the rules need, or a rollback the platform would not carry
   * out: the lines before this one say which. */
  fprintf(stderr, "sg-update: %s, lastResult %s\n", out == SG_UPD_DONE ? "done" : out == SG_UPD_RESTARTED ? "restart" : "fault",
          session.last_result);
  return out == SG_UPD_FAULT ? 1 : 0;
}
