/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-setup: the setup network of a Linux display device (spec/device.md section 5).
 *
 * A program of its own, under its own user, never root. It has a small root unit (deploy/setup-ap) open a short-
 * lived WPA2 network, serves the one form on that network's own address, and has NetworkManager (through nmcli)
 * join and save the network a person entered. It holds no device key and cannot read one.
 *
 * It opens the network only when the display says `open`, and only while the display is connected: a network whose
 * password no screen shows is not opened. What it would open by itself (no saved network and no cable) it asks
 * the display for (`want`).
 *
 *   sg-setup [runtime-dir] [display-user] [nmcli] [ok-file] [systemctl] [address]
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "setup_form.h"

#define AP_UNIT "spacegoat-setup-ap.service"
#define NEW_PROFILE "spacegoat-wifi-new"
#define KEPT_PROFILE "spacegoat-wifi"
/* The access point profile of an earlier version of this program, which opened the setup network through
 * NetworkManager. It may still be saved on a machine that was upgraded; it is not a network to be on. */
#define LEGACY_AP_PROFILE "spacegoat-setup"
#define CONNS 4
#define REQUEST_MS 5000u
#define JOIN_WAIT_S 30
#define SAVED_WIFI_WAIT_S 300u
#define ACCEPTS_PER_TURN 8

typedef struct {
  int fd;
  uint64_t since_ms;
  size_t used;
  char buf[SG_SETUP_HEAD_MAX + SG_SETUP_BODY_MAX + 1];
} conn;

static const char *nmcli = "/usr/bin/nmcli";
static const char *systemctl = "/usr/bin/systemctl";
/* The setup network's own address on this machine; the root unit that opens the network gives it this one. */
static const char *address = "10.97.83.1";
/* Written by the root unit that opens the access point, once its rules stand around the setup network and the
 * network is up; removed by it when the network goes. */
static const char *hook_file = "/run/spacegoat-setup-ap/ok";
static const char *run_dir;
static sg_setup_state state;
static char token[SG_SETUP_TOKEN_LEN + 1], own[INET_ADDRSTRLEN], wifi_dev[32];
static char networks[SG_SETUP_NETWORKS][SG_SETUP_SSID_MAX + 1];
static int network_count;
static int display_fd = -1, http_fd = -1, auto_done;
static uint64_t deadline_ms, started_ms;
static conn conns[CONNS];
static sg_setup_entry pending;
static int have_pending;
static uint64_t pending_at_ms;

static void wipe(void *p, size_t n) {
  volatile unsigned char *b = p;
  while (n--) *b++ = 0;
}

static uint64_t mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- NetworkManager ---- */

/*
 * Runs nmcli with exactly these arguments (no shell) and waits for it, at most `timeout_s`. What it printed goes
 * to `out` when given. Returns its exit status, or -1. Nothing a person typed is ever part of a command line that
 * carries a secret: passwords go in a file only this user can read (see `secret_file`).
 */
static int run_tool(const char *tool, const char *const args[], char *out, size_t cap, unsigned timeout_s) {
  const char *argv[40];
  char *const env[] = {"LC_ALL=C", "PATH=/usr/bin:/bin", NULL};
  int pipefd[2], status = -1, n = 0, i;
  size_t used = 0;
  uint64_t until = mono_ms() + (uint64_t)timeout_s * 1000u;
  pid_t pid;
  if (out && cap) out[0] = 0;
  argv[n++] = tool;
  for (i = 0; args[i]; i++) {
    if (n >= 39) return -1; /* never a command with its end cut off */
    argv[n++] = args[i];
  }
  argv[n] = NULL;
  if (pipe2(pipefd, O_CLOEXEC) != 0) return -1;
  pid = fork();
  if (pid < 0) {
    close(pipefd[0]);
    close(pipefd[1]);
    return -1;
  }
  if (pid == 0) {
    int null = open("/dev/null", O_RDWR);
    dup2(null, 0);
    dup2(pipefd[1], 1);
    dup2(null, 2); /* what nmcli complains about may name a network; it is not logged */
    execve(tool, (char *const *)argv, env);
    _exit(127);
  }
  close(pipefd[1]);
  fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
  for (;;) {
    struct pollfd p = {pipefd[0], POLLIN, 0};
    char scrap[256];
    ssize_t got;
    pid_t done = waitpid(pid, &status, WNOHANG);
    while ((got = read(pipefd[0], out && used + 1 < cap ? out + used : scrap, out && used + 1 < cap ? cap - 1 - used : sizeof scrap)) > 0) {
      if (out && used + 1 < cap) {
        used += (size_t)got;
        out[used] = 0;
      }
    }
    if (done == pid) break;
    if (mono_ms() >= until) {
      kill(pid, SIGKILL);
      waitpid(pid, &status, 0);
      status = -1;
      break;
    }
    (void)poll(&p, 1, 100);
  }
  close(pipefd[0]);
  return status == -1 ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int nm(const char *const args[], char *out, size_t cap, unsigned timeout_s) { return run_tool(nmcli, args, out, cap, timeout_s); }

/* A file only this user can read, holding one secret in the form nmcli's `passwd-file` takes. */
static int secret_file(char *path, size_t cap, const char *secret) {
  int fd, ok;
  if ((size_t)snprintf(path, cap, "%s/secret", run_dir) >= cap) return -1;
  unlink(path);
  fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  /* Every byte in octal: nmcli takes spaces off the ends of a value written plainly and reads a backslash as the
   * start of something else, and a password is the bytes a person typed. */
  ok = dprintf(fd, "802-11-wireless-security.psk:") > 0;
  for (; ok && *secret; secret++) ok = dprintf(fd, "\\%03o", (unsigned char)*secret) > 0;
  ok = ok && dprintf(fd, "\n") > 0;
  close(fd);
  if (!ok) unlink(path);
  return ok ? 0 : -1;
}

/* The radio this machine has, by NetworkManager's account. */
static int find_wifi(void) {
  static const char *const args[] = {"-t", "-f", "DEVICE,TYPE", "device", NULL};
  char out[1024], *line, *next;
  wifi_dev[0] = 0;
  if (nm(args, out, sizeof out, SG_SETUP_FIND_S) != 0) return -1;
  for (line = out; line && *line; line = next) {
    char *colon;
    next = strchr(line, '\n');
    if (next) *next++ = 0;
    colon = strchr(line, ':');
    if (colon && strcmp(colon + 1, "wifi") == 0 && (size_t)(colon - line) < sizeof wifi_dev) {
      memcpy(wifi_dev, line, (size_t)(colon - line));
      wifi_dev[colon - line] = 0;
      return 0;
    }
  }
  return -1;
}

/* 1 when the machine is on a network already (a cable, or a WiFi it joined); 2 when a cable is getting its address;
 * 3 when a WiFi is being joined and no cable is on its way; 0 when it is on none; -1 when that is not known. */
static int online(void) {
  static const char *const args[] = {"-t", "-f", "TYPE,STATE", "device", NULL};
  char out[1024];
  if (nm(args, out, sizeof out, 10) != 0) return -1;
  if (strstr(out, "ethernet:connected") || strstr(out, "wifi:connected")) return 1;
  if (strstr(out, "ethernet:connecting")) return 2;
  return strstr(out, "wifi:connecting") ? 3 : 0;
}

static int has_saved_wifi(void) {
  static const char *const args[] = {"-t", "-f", "TYPE,NAME", "connection", "show", NULL};
  char out[4096], *line, *next;
  if (nm(args, out, sizeof out, 10) != 0) return -1;
  for (line = out; line && *line; line = next) {
    next = strchr(line, '\n');
    if (next) *next++ = 0;
    if (strncmp(line, "802-11-wireless:", 16) == 0 && strcmp(line + 16, NEW_PROFILE) != 0 && strcmp(line + 16, LEGACY_AP_PROFILE) != 0) return 1;
  }
  return 0;
}

/* The names seen nearby, as suggestions for the form. Looked for before the setup network takes the radio. */
static void scan(void) {
  const char *args[] = {"-t", "-f", "SSID", "device", "wifi", "list", "ifname", wifi_dev, "--rescan", "auto", NULL};
  static char out[4096];
  char *line, *next;
  int i;
  network_count = 0;
  if (nm(args, out, sizeof out, SG_SETUP_SCAN_S) != 0) return;
  for (line = out; line && *line && network_count < SG_SETUP_NETWORKS; line = next) {
    size_t o = 0;
    char name[SG_SETUP_SSID_MAX + 1];
    const char *p;
    int seen = 0, bad = 0;
    next = strchr(line, '\n');
    if (next) *next++ = 0;
    /* nmcli writes ':' and '\' with a backslash before them. */
    for (p = line; *p && !bad; p++) {
      if (*p == '\\' && p[1]) p++;
      if (o + 1 >= sizeof name || (unsigned char)*p < 0x20 || *p == 0x7f) bad = 1;
      else name[o++] = *p;
    }
    name[o] = 0;
    if (bad || o == 0) continue;
    for (i = 0; i < network_count; i++) if (strcmp(networks[i], name) == 0) seen = 1;
    if (!seen) memcpy(networks[network_count++], name, o + 1);
  }
}

static void forget(const char *profile) {
  const char *args[] = {"connection", "delete", "id", profile, NULL};
  (void)nm(args, NULL, 0, 10);
}

/* ---- the setup network ---- */

static void tell(void) {
  char line[96];
  size_t n;
  if (display_fd < 0) return;
  if (state.phase == SG_SETUP_OPEN) {
    uint64_t now = mono_ms();
    state.left_s = deadline_ms > now ? (unsigned)((deadline_ms - now + 999u) / 1000u) : 0;
  }
  n = sg_setup_state_line(line, sizeof line, &state);
  if (n == 0 || send(display_fd, line, n + 1, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)(n + 1)) {
    close(display_fd);
    display_fd = -1;
  }
  wipe(line, sizeof line);
}

static void drop(conn *c) {
  if (c->fd >= 0) close(c->fd);
  c->fd = -1;
  c->used = 0;
  wipe(c->buf, sizeof c->buf);
}

static void http_close(void) {
  int i;
  if (http_fd >= 0) close(http_fd);
  http_fd = -1;
  for (i = 0; i < CONNS; i++) drop(&conns[i]);
}

/* Takes the setup network down. NetworkManager goes back to the network it knew by itself. */
/*
 * The access point itself is opened by a unit that runs as root (deploy/setup-ap): hostapd, a fence of packet
 * rules, addresses and name resolution for what joins. This program hands it the network's name and password in a
 * file only the two of them read, starts it, and stops it; it never touches the radio itself.
 */
static void ap_down(void) {
  const char *args[] = {"stop", AP_UNIT, NULL};
  char path[128];
  int tries;
  http_close();
  /* Asked again when it did not stop; if it still has not, it ends by itself (RuntimeMaxSec), and the setup network
   * is not opened over it before then (ap_up). */
  for (tries = 0; tries < 3 && run_tool(systemctl, args, NULL, 0, 30) != 0; tries++) {}
  if (tries == 3) fprintf(stderr, "sg-setup: the access point's unit did not stop\n");
  if ((size_t)snprintf(path, sizeof path, "%s/ap-request", run_dir) < sizeof path) unlink(path);
  own[0] = 0;
}

static int ap_up(void) {
  const char *args[] = {"start", AP_UNIT, NULL};
  char path[128];
  struct sockaddr_in addr;
  int fd, yes = 1, ok;
  uint64_t until;
  if ((size_t)snprintf(path, sizeof path, "%s/ap-request", run_dir) >= sizeof path) return -1;
  /* A unit that is still up is one this opening did not start: its network has the password of an earlier opening,
   * and "start" would leave it as it is. Nothing is served over it. */
  if (access(hook_file, F_OK) == 0) {
    ap_down();
    if (access(hook_file, F_OK) == 0) {
      fprintf(stderr, "sg-setup: the access point of an earlier opening is still up; nothing was opened\n");
      return -1;
    }
  }
  unlink(path);
  fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  /* This user and its group, which the access point's unit is given and nothing else is in: that unit reads the
   * request as a member, not by a privilege that reads every file on the machine. */
  ok = fchmod(fd, 0640) == 0 && dprintf(fd, "%s\n%s\n", state.name, state.password) > 0;
  close(fd);
  if (!ok || run_tool(systemctl, args, NULL, 0, SG_SETUP_UNIT_S) != 0) {
    ap_down();
    return -1;
  }
  /* Not open until the unit says its rules stand and the network is up: without that word nothing is served, and
   * the unit is stopped again. */
  until = mono_ms() + SG_SETUP_UP_S * 1000u;
  while (access(hook_file, F_OK) != 0) {
    struct timespec nap = {0, 100000000};
    if (mono_ms() >= until) {
      ap_down();
      fprintf(stderr, "sg-setup: the setup network did not come up with its rules in place; it was not opened\n");
      return -1;
    }
    nanosleep(&nap, NULL);
  }
  snprintf(own, sizeof own, "%s", address);
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(80);
  fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  /* On the setup network's own address and nowhere else: a cable this machine may also have does not see it. */
  if (fd < 0 || inet_pton(AF_INET, own, &addr.sin_addr) != 1 || setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes) != 0 ||
      bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 8) != 0) {
    if (fd >= 0) close(fd);
    ap_down();
    return -1;
  }
  http_fd = fd;
  return 0;
}

/* After the access point is gone the radio goes back to NetworkManager; a network can be joined once it has it. The
 * radio the network will be joined with, not any: another one that is free says nothing of this one. 0 when
 * NetworkManager has it, -1 when it did not get it back within RADIO_WAIT_S. */
#define RADIO_WAIT_S 30u
static int wait_for_radio(void) {
  static const char *const args[] = {"-t", "-f", "DEVICE,STATE", "device", NULL};
  uint64_t until = mono_ms() + RADIO_WAIT_S * 1000u;
  char out[1024];
  for (;;) {
    struct timespec nap = {0, 500000000};
    if (nm(args, out, sizeof out, 10) == 0) {
      char *line, *next;
      size_t len = strlen(wifi_dev);
      for (line = out; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        if (strncmp(line, wifi_dev, len) == 0 && line[len] == ':' && strncmp(line + len + 1, "unmanaged", 9) != 0 &&
            strncmp(line + len + 1, "unavailable", 11) != 0)
          return 0;
      }
    }
    if (mono_ms() >= until) return -1;
    nanosleep(&nap, NULL);
  }
}

static int random_text(char *out, size_t len, const char *alphabet, unsigned usable);
/* The setup network's password: a new one each time it opens, never one an earlier opening showed. 31 characters,
 * none that is taken for another on a screen; 248 is the largest multiple of 31 in a byte. */
static int new_password(void) { return random_text(state.password, SG_SETUP_AP_PASS_LEN, "abcdefghjkmnpqrstuvwxyz23456789", 248); }

static int random_text(char *out, size_t len, const char *alphabet, unsigned usable) {
  size_t i;
  size_t count = strlen(alphabet);
  for (i = 0; i < len; i++) {
    unsigned char b;
    do {
      if (getrandom(&b, 1, 0) != 1) return -1;
    } while (b >= usable); /* the bytes above a multiple of the alphabet are not used: every character is as likely */
    out[i] = alphabet[b % count];
  }
  out[len] = 0;
  return 0;
}

static void close_setup(sg_setup_phase to) {
  if (state.phase == SG_SETUP_OPEN || state.phase == SG_SETUP_TRYING) ap_down();
  wipe(&state, sizeof state);
  wipe(token, sizeof token);
  wipe(&pending, sizeof pending);
  have_pending = 0;
  state.phase = to;
  if (to != SG_SETUP_JOINED) tell(); /* "joined" is said by the one who knows the network's name */
}

/* `suffix`: the last four characters of the device's key fingerprint, from the display: it tells two devices on
 * one desk apart. */
static void open_setup(const char *suffix) {
  if (state.phase == SG_SETUP_OPEN || state.phase == SG_SETUP_TRYING) return;
  auto_done = 1;
  wipe(&state, sizeof state);
  snprintf(state.name, sizeof state.name, "SpaceGoat-%.4s", suffix);
  if (find_wifi() != 0 || new_password() != 0 ||
      random_text(token, SG_SETUP_TOKEN_LEN, "0123456789abcdef", 256) != 0) {
    fprintf(stderr, "sg-setup: NetworkManager names no wireless device (or could not be asked): nothing was opened\n");
    close_setup(SG_SETUP_UNAVAILABLE);
    return;
  }
  scan();
  if (ap_up() != 0) {
    fprintf(stderr, "sg-setup: the setup network could not be opened\n");
    close_setup(SG_SETUP_UNAVAILABLE);
    return;
  }
  deadline_ms = mono_ms() + (uint64_t)SG_SETUP_WINDOW_S * 1000u;
  state.phase = SG_SETUP_OPEN;
  fprintf(stderr, "sg-setup: the setup network is open\n"); /* never its name or password */
  tell();
}

/* The id NetworkManager gave the profile it just added: "Connection 'x' (<uuid>) successfully added." */
static int added_uuid(const char *said, char uuid[40]) {
  const char *open = strrchr(said, '('), *close = open ? strchr(open, ')') : NULL;
  size_t i, len = close ? (size_t)(close - open - 1) : 0;
  uuid[0] = 0;
  if (len != 36) return -1;
  for (i = 0; i < len; i++) {
    char c = open[1 + i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-')) return -1;
  }
  memcpy(uuid, open + 1, len);
  uuid[len] = 0;
  return 0;
}

static int forget_uuid(const char *uuid) {
  const char *args[] = {"connection", "delete", "uuid", uuid, NULL};
  return uuid[0] ? nm(args, NULL, 0, 10) : 0;
}

/* 1 while the display is there to show what happens next. */
static int display_there(void) {
  char byte;
  ssize_t n;
  if (display_fd < 0) return 0;
  n = recv(display_fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
  return n > 0 || (n < 0 && (errno == EAGAIN || errno == EINTR));
}

/*
 * A form was taken: the setup network closes and the network it named is tried.
 *
 * The try is a profile of its own that the device would never join by itself, and it is only ever deleted by the
 * id NetworkManager gave it: a try can take nothing with it but itself. It becomes the saved network in one step
 * (its name, and "join by itself"), after it was joined; the network saved before goes after that, never before.
 * A try that was joined but could not be made the saved network is not called joined: it is deleted, and what was
 * saved before is as it was.
 */
static void join(void) {
  /* The last two places stay empty, or say the network is hidden (below). */
  const char *add_open[] = {"connection", "add", "type", "wifi", "ifname", wifi_dev, "con-name", NEW_PROFILE, "autoconnect", "no",
                            "802-11-wireless.ssid", pending.ssid, NULL, NULL, NULL};
  const char *add_psk[] = {"connection", "add", "type", "wifi", "ifname", wifi_dev, "con-name", NEW_PROFILE, "autoconnect", "no",
                           "802-11-wireless.ssid", pending.ssid, "wifi-sec.key-mgmt", "wpa-psk", NULL, NULL, NULL};
  static const char *const list[] = {"-t", "-f", "UUID,NAME", "connection", "show", NULL};
  /* As many old ones as a listing of 8 KB can name (45 bytes a line): every one, not the first few. */
  char path[128] = "", uuid[40] = "", said[256], before[8192], old[160][40];
  const char *up_open[] = {"--wait", "30", "connection", "up", "uuid", uuid, NULL};
  const char *up_psk[] = {"--wait", "30", "connection", "up", "uuid", uuid, "passwd-file", path, NULL};
  const char *keep[] = {"connection", "modify", "uuid", uuid, "connection.id", KEPT_PROFILE, "connection.autoconnect", "yes", NULL};
  int has_pass = pending.pass[0] != 0, joined = 0, old_count = 0, i, seen = 0;
  /* A name that was not among the networks seen nearby may be a network that does not say its name: it is asked for
   * by name (hidden), which a network that does say its name does not need, and the saved network keeps asking so. */
  for (i = 0; i < network_count; i++) if (strcmp(networks[i], pending.ssid) == 0) seen = 1;
  if (!seen) {
    add_open[12] = add_psk[14] = "802-11-wireless.hidden";
    add_open[13] = add_psk[15] = "yes";
  }
  state.phase = SG_SETUP_TRYING;
  tell();
  ap_down();
  /* A radio NetworkManager did not get back cannot join anything: nothing is tried on it, and the person is told the
   * network was not joined (it was not), on a setup network that opens again. */
  if (wait_for_radio() != 0) fprintf(stderr, "sg-setup: the radio did not come back to NetworkManager; nothing was tried\n");
  else if (nm(has_pass ? add_psk : add_open, said, sizeof said, 15) == 0 && added_uuid(said, uuid) == 0 &&
      (!has_pass || secret_file(path, sizeof path, pending.pass) == 0)) {
    joined = nm(has_pass ? up_psk : up_open, NULL, 0, JOIN_WAIT_S + 5) == 0;
  }
  if (path[0]) unlink(path);
  if (joined) {
    /* What this program saved before, by id, read before the new one takes its name. */
    char *line, *next;
    joined = nm(list, before, sizeof before, 10) == 0;
    for (line = before; joined && line && *line; line = next) {
      next = strchr(line, '\n');
      if (next) *next++ = 0;
      if (strlen(line) > 37 && line[36] == ':' && strcmp(line + 37, KEPT_PROFILE) == 0 && old_count < (int)(sizeof old / sizeof old[0])) {
        memcpy(old[old_count], line, 36);
        old[old_count++][36] = 0;
      }
    }
    joined = joined && nm(keep, NULL, 0, 10) == 0;
  }
  if (joined) {
    /* The new one is saved and joined whatever becomes of these; one that could not be deleted is said in the
     * journal, as it is still a network NetworkManager may choose. */
    for (i = 0; i < old_count; i++)
      if (forget_uuid(old[i]) != 0) fprintf(stderr, "sg-setup: a network an earlier setup saved could not be removed\n");
    snprintf(state.joined, sizeof state.joined, "%s", pending.ssid);
    wipe(&pending, sizeof pending);
    have_pending = 0;
    fprintf(stderr, "sg-setup: a network was joined and saved\n");
    {
      char name[sizeof state.joined];
      memcpy(name, state.joined, sizeof name);
      close_setup(SG_SETUP_JOINED);
      memcpy(state.joined, name, sizeof name);
      tell(); /* with its name, so that whoever is at the device sees which network it was */
      wipe(state.joined, sizeof state.joined);
      wipe(name, sizeof name);
    }
    return;
  }
  wipe(&pending, sizeof pending);
  have_pending = 0;
  /* Nothing of a network that could not be joined is kept. The setup network opens again, with a new password (as
   * every opening has) and what is left of its time, and its form says so; but only if there is still a screen to
   * show it on. */
  forget_uuid(uuid);
  fprintf(stderr, "sg-setup: the network could not be joined\n");
  if (mono_ms() >= deadline_ms || !display_there() || new_password() != 0 || ap_up() != 0) {
    close_setup(SG_SETUP_CLOSED);
    return;
  }
  state.phase = SG_SETUP_OPEN;
  state.failed = 1;
  tell();
}

/* ---- the form ---- */

static void answer(conn *c, const char *text, size_t len) {
  char unread[512];
  if (len) (void)send(c->fd, text, len, MSG_NOSIGNAL | MSG_DONTWAIT);
  while (recv(c->fd, unread, sizeof unread, MSG_DONTWAIT) > 0) {}
  drop(c);
}

static void serve(conn *c, uint64_t now) {
  static char out[8192];
  const char *names[SG_SETUP_NETWORKS];
  size_t head_len, body_len, n;
  ssize_t got = recv(c->fd, c->buf + c->used, sizeof c->buf - 1 - c->used, MSG_DONTWAIT);
  int i;
  if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR)) {
    drop(c);
    return;
  }
  if (got > 0) c->used += (size_t)got;
  switch (sg_setup_parse_head(c->buf, c->used, own, &head_len, &body_len)) {
    case SG_SETUP_REQ_MORE: break;
    case SG_SETUP_REQ_BAD:
      n = sg_setup_refusal(out, sizeof out);
      answer(c, out, n);
      return;
    case SG_SETUP_REQ_ELSEWHERE:
      n = sg_setup_redirect(out, sizeof out, own);
      answer(c, out, n);
      return;
    case SG_SETUP_REQ_PAGE:
      for (i = 0; i < network_count; i++) names[i] = networks[i];
      n = sg_setup_page(out, sizeof out, token, state.failed, names, network_count);
      answer(c, out, n);
      return;
    case SG_SETUP_REQ_SAVE:
      if (c->used < head_len + body_len) break;
      if (c->used > head_len + body_len || have_pending || sg_setup_parse_save(c->buf + head_len, body_len, token, &pending) != 0) {
        n = sg_setup_refusal(out, sizeof out);
        answer(c, out, n);
        return;
      }
      have_pending = 1;
      pending_at_ms = now;
      n = sg_setup_saved(out, sizeof out);
      answer(c, out, n);
      fprintf(stderr, "sg-setup: a network was submitted\n"); /* never its name or password */
      return;
  }
  if (now - c->since_ms > REQUEST_MS || c->used >= sizeof c->buf - 1) drop(c);
}

/* Only from the setup network itself: the same /24 as this machine's address on it. */
static int from_setup_network(const struct sockaddr_in *peer) {
  struct in_addr mine;
  /* And not this machine itself: a program on the device is not a phone that joined the setup network, and has
   * not read the password off the screen. */
  return inet_pton(AF_INET, own, &mine) == 1 && peer->sin_addr.s_addr != mine.s_addr &&
         (ntohl(peer->sin_addr.s_addr) & 0xffffff00u) == (ntohl(mine.s_addr) & 0xffffff00u);
}

/* ---- the display ---- */

static int listen_on(const char *dir, const char *name) {
  struct sockaddr_un addr;
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), bound;
  mode_t old;
  if (fd < 0) return -1;
  memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  if ((size_t)snprintf(addr.sun_path, sizeof addr.sun_path, "%s/%s", dir, name) >= sizeof addr.sun_path) { close(fd); return -1; }
  unlink(addr.sun_path);
  /* Anyone may knock; only the display's user is let in (the peer's user is asked of the kernel). */
  old = umask(0777);
  bound = bind(fd, (const struct sockaddr *)&addr, sizeof addr);
  umask(old);
  if (bound != 0 || chmod(addr.sun_path, 0666) != 0 || listen(fd, 4) != 0) { close(fd); return -1; }
  return fd;
}

static void display_says(const char *line) {
  if (strcmp(line, "close") == 0) {
    if (state.phase == SG_SETUP_OPEN) {
      fprintf(stderr, "sg-setup: closed at the device\n");
      close_setup(SG_SETUP_CLOSED);
    }
  } else if (strncmp(line, "open ", 5) == 0 && strlen(line) == 9) {
    int i;
    for (i = 5; i < 9; i++) {
      char ch = line[i];
      if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'))) return;
    }
    open_setup(line + 5);
  }
}

/* Would the device open its setup network by itself? Only when it has no network to be on: no cable, and either
 * no saved WiFi at all or a saved one that did not come up in five minutes. Asked once in this program's life. */
static void consider_wanting(uint64_t now) {
  static int looks;
  int on, saved;
  if (auto_done || state.phase != SG_SETUP_CLOSED || display_fd < 0) return;
  on = online();
  /* A saved WiFi that is still being joined after five minutes did not come up (spec/device.md, section 5): it is
   * no network, however long NetworkManager goes on trying it. A cable getting its address is waited for. */
  if (on == 3 && now - started_ms >= (uint64_t)SAVED_WIFI_WAIT_S * 1000u) on = 0;
  if (on != 0) {
    looks = 0;
    if (on == 1) auto_done = 1; /* it is on a network: there is nothing to set up */
    return;
  }
  /* "On no network" has to be seen four times in a row, ten seconds apart: a cable that is a moment from getting
   * its address is not a device without a network. */
  if (++looks < 4) return;
  saved = has_saved_wifi();
  if (saved < 0 || (saved == 1 && now - started_ms < (uint64_t)SAVED_WIFI_WAIT_S * 1000u)) return;
  state.phase = SG_SETUP_WANTED;
  tell();
  state.phase = SG_SETUP_CLOSED;
  /* Asked once it reached the display: a display that was gone by then (tell closed it) is asked again when it is
   * back. */
  if (display_fd >= 0) auto_done = 1;
}

int main(int argc, char **argv) {
  const char *display_user = argc > 2 ? argv[2] : "spacegoat-display";
  struct passwd *pw;
  char display_line[32];
  size_t display_used = 0;
  uint64_t next_look_ms = 0, next_tell_ms = 0;
  int display_listen, i;

  run_dir = argc > 1 ? argv[1] : getenv("RUNTIME_DIRECTORY");
  if (!run_dir || !run_dir[0] || strchr(run_dir, ':')) run_dir = "/run/spacegoat-setup";
  if (argc > 3) nmcli = argv[3];
  if (argc > 4) hook_file = argv[4];
  if (argc > 5) systemctl = argv[5];
  if (argc > 6) address = argv[6];
  pw = getpwnam(display_user);
  if (!pw) {
    fprintf(stderr, "sg-setup: there is no user %s\n", display_user);
    return 2;
  }
  if (geteuid() == 0) {
    fprintf(stderr, "sg-setup: not as root: it needs no more than its own user and NetworkManager's leave\n");
    return 2;
  }
  signal(SIGPIPE, SIG_IGN);
  umask(077);
  for (i = 0; i < CONNS; i++) conns[i].fd = -1;
  display_listen = listen_on(run_dir, "display.sock");
  if (display_listen < 0) {
    fprintf(stderr, "sg-setup: cannot listen in %s\n", run_dir);
    return 2;
  }
  /* Whatever an earlier life of this program left open is closed before anything else. */
  {
    const char *stop[] = {"stop", AP_UNIT, NULL};
    (void)run_tool(systemctl, stop, NULL, 0, 30);
  }
  forget(NEW_PROFILE);
  started_ms = mono_ms();
  state.phase = SG_SETUP_CLOSED;
  fprintf(stderr, "sg-setup: ready in %s\n", run_dir);

  for (;;) {
    struct pollfd fds[3 + CONNS];
    nfds_t count = 0;
    uint64_t now;
    int accepted;
    fds[count].fd = display_listen;
    fds[count++].events = POLLIN;
    if (display_fd >= 0) { fds[count].fd = display_fd; fds[count++].events = POLLIN; }
    if (http_fd >= 0) { fds[count].fd = http_fd; fds[count++].events = POLLIN; }
    for (i = 0; i < CONNS; i++) if (conns[i].fd >= 0) { fds[count].fd = conns[i].fd; fds[count++].events = POLLIN; }
    (void)poll(fds, count, 250);
    now = mono_ms();

    /* The display: the newest connection of the display's user is the one. */
    for (accepted = 0; accepted < ACCEPTS_PER_TURN; accepted++) {
      struct ucred peer;
      socklen_t len = sizeof peer;
      int fd = accept4(display_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (fd < 0) break;
      if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) != 0 || peer.uid != pw->pw_uid) {
        close(fd);
        continue;
      }
      if (display_fd >= 0) close(display_fd);
      display_fd = fd;
      display_used = 0;
      tell();
    }
    if (display_fd >= 0) {
      ssize_t n = recv(display_fd, display_line + display_used, sizeof display_line - 1 - display_used, MSG_DONTWAIT);
      if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close(display_fd);
        display_fd = -1;
      } else if (n > 0) {
        char *end;
        display_used += (size_t)n;
        display_line[display_used] = 0;
        while (display_fd >= 0 && (end = strchr(display_line, '\n')) != NULL) {
          *end = 0;
          display_says(display_line);
          display_used -= (size_t)(end + 1 - display_line);
          memmove(display_line, end + 1, display_used + 1);
        }
        if (display_fd >= 0 && (strlen(display_line) != display_used || display_used >= sizeof display_line - 1)) {
          close(display_fd);
          display_fd = -1;
        }
      }
    }
    /* No screen to show the password on: no setup network. */
    if (display_fd < 0 && (state.phase == SG_SETUP_OPEN || state.phase == SG_SETUP_TRYING)) {
      fprintf(stderr, "sg-setup: the display went away; the setup network closes\n");
      close_setup(SG_SETUP_CLOSED);
    }

    /* The access point's own word that it is up: when that is gone it has ended by itself (the radio was pulled,
     * hostapd died), and a screen is not left showing the password of a network that is not there. */
    if (state.phase == SG_SETUP_OPEN && access(hook_file, F_OK) != 0) {
      fprintf(stderr, "sg-setup: the access point ended by itself; the setup network closes\n");
      close_setup(SG_SETUP_UNAVAILABLE);
    }

    if (state.phase == SG_SETUP_OPEN) {
      for (accepted = 0; http_fd >= 0 && accepted < ACCEPTS_PER_TURN; accepted++) {
        struct sockaddr_in peer;
        socklen_t len = sizeof peer;
        conn *c = NULL;
        int fd = accept4(http_fd, (struct sockaddr *)&peer, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) break;
        if (len < sizeof peer || peer.sin_family != AF_INET || !from_setup_network(&peer)) {
          close(fd);
          continue;
        }
        /* With every place taken, the one that has waited longest gives way, unless it only just came: a phone in
         * the middle of sending its form is not cut off by four others that knock at the same moment. */
        for (i = 0; i < CONNS; i++) if (conns[i].fd < 0) { c = &conns[i]; break; }
        if (!c) {
          c = &conns[0];
          for (i = 1; i < CONNS; i++) if (conns[i].since_ms < c->since_ms) c = &conns[i];
          if (now - c->since_ms < 1000u) {
            close(fd);
            continue;
          }
        }
        drop(c);
        c->fd = fd;
        c->since_ms = now;
        serve(c, now);
      }
      for (i = 0; i < CONNS; i++) if (conns[i].fd >= 0) serve(&conns[i], now);
      /* The "saved" page is given a moment to reach the phone before its network goes away. */
      if (have_pending && now - pending_at_ms >= 1500u) join();
      else if (!have_pending && now >= deadline_ms) {
        fprintf(stderr, "sg-setup: fifteen minutes passed; the setup network closes\n");
        close_setup(SG_SETUP_CLOSED);
      } else if (now >= next_tell_ms) {
        next_tell_ms = now + 1000u;
        tell(); /* the time left */
      }
    } else if (state.phase == SG_SETUP_JOINED || state.phase == SG_SETUP_UNAVAILABLE) {
      wipe(state.joined, sizeof state.joined);
      /* Said once; from then on it is closed. */
      state.phase = SG_SETUP_CLOSED;
    } else if (now >= next_look_ms) {
      next_look_ms = now + 10000u;
      consider_wanting(now);
    }
  }
}
