/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "cards_net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>

#include "sg/core.h"

#define REQUEST_MS 2000u      /* a request is whole within this, or it is dropped */
#define PER_MINUTE 30u        /* requests from one address */
#define ADDRESSES 32          /* addresses whose requests are counted at a time */
#define ACCEPTS_PER_TURN 16

typedef struct {
  char id[SG_CARDNET_SENDER_LEN + 1]; /* empty: free */
  uint8_t secret[SG_CARDNET_SECRET_LEN];
  uint64_t last_ms; /* the time of the last request taken from this sender */
} sender;

typedef struct {
  int fd; /* -1: free */
  uint64_t since_ms;
  uint8_t addr[16]; /* whose it is: an address holds one place */
  size_t used;
  char buf[SG_CARDNET_HEAD_MAX + SG_CARD_BODY_MAX + 1];
} conn;

typedef struct {
  uint8_t addr[16];
  uint64_t minute;
  unsigned count;
} counter;

static sender senders[SG_NET_SENDERS];
static conn conns[SG_NET_CONNS];
static counter counters[ADDRESSES];
static unsigned counter_next;
static sg_net_sink sink;
static int listen_fd = -1, is_open, state_fd = -1;
static int said_door_failed;
static int floor_set; /* every sender's last time is at least the moment this program first knew the time */

static uint64_t mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The wall clock in milliseconds, or 0 when the system does not say it is synchronised: then no request's time
 * can be judged, and none is taken. */
static uint64_t wall_ms(void) {
  struct timex tx;
  struct timespec ts;
  int state;
  memset(&tx, 0, sizeof tx);
  state = adjtimex(&tx);
  if (state == -1 || state == TIME_ERROR || (tx.status & STA_UNSYNC)) return 0;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* ---- what is kept: the senders and whether the door is open ---- */

/* 0: saved. -1: not saved, and the file kept is the old one. SAVE_NOT_PROVEN: the new file is in place, but its
 * directory could not be synced (tried twice), so a power cut may still bring the old one back: that is not saved,
 * and is never said to be; the change is in effect for this run. */
#define SAVE_NOT_PROVEN 1
static int save_file(const char *name, const char *text) {
  char fresh[32];
  size_t len = strlen(text);
  int fd;
  if (state_fd < 0) return -1;
  snprintf(fresh, sizeof fresh, "%s.new", name);
  (void)unlinkat(state_fd, fresh, 0);
  fd = openat(state_fd, fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) return -1;
  if (write(fd, text, len) != (ssize_t)len || fsync(fd) != 0) {
    close(fd);
    (void)unlinkat(state_fd, fresh, 0);
    return -1;
  }
  close(fd);
  if (renameat(state_fd, fresh, state_fd, name) != 0) {
    (void)unlinkat(state_fd, fresh, 0);
    return -1;
  }
  if (fsync(state_fd) == 0 || fsync(state_fd) == 0) return 0;
  fprintf(stderr, "sg-cards: %s: the new file is in place, but its directory could not be synced (%s): not proven saved\n", name, strerror(errno));
  return SAVE_NOT_PROVEN;
}

static int load_file(const char *name, char *out, size_t cap) {
  struct stat st;
  ssize_t n;
  int fd = state_fd < 0 ? -1 : openat(state_fd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
  out[0] = 0;
  if (fd < 0) return -1;
  if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077) != 0 || st.st_size <= 0 || (size_t)st.st_size >= cap) {
    close(fd);
    return -1;
  }
  n = read(fd, out, (size_t)st.st_size);
  close(fd);
  if (n != st.st_size) {
    sg_wipe(out, cap);
    return -1;
  }
  out[n] = 0;
  return 0;
}

static int save_senders(void) {
  char text[SG_NET_SENDERS * (SG_CARDNET_SENDER_LEN + 2 * SG_CARDNET_SECRET_LEN + 2) + 1], hex[2 * SG_CARDNET_SECRET_LEN + 1];
  size_t n = 0;
  int i, result;
  text[0] = 0;
  for (i = 0; i < SG_NET_SENDERS; i++) {
    if (!senders[i].id[0]) continue;
    sg_hex(hex, senders[i].secret, SG_CARDNET_SECRET_LEN);
    n += (size_t)snprintf(text + n, sizeof text - n, "%s %s\n", senders[i].id, hex);
  }
  result = save_file("senders", n ? text : "\n");
  sg_wipe(text, sizeof text);
  sg_wipe(hex, sizeof hex);
  return result;
}

static int hex_value(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

static void load_senders(void) {
  char text[SG_NET_SENDERS * (SG_CARDNET_SENDER_LEN + 2 * SG_CARDNET_SECRET_LEN + 2) + 8], *line = text, *end;
  int slot = 0, i;
  if (load_file("senders", text, sizeof text) != 0) return;
  while (slot < SG_NET_SENDERS && (end = strchr(line, '\n')) != NULL) {
    *end = 0;
    /* "<8 characters> <32 hex digits>"; a line that is anything else is not a sender. */
    if (strlen(line) == SG_CARDNET_SENDER_LEN + 1 + 2 * SG_CARDNET_SECRET_LEN && line[SG_CARDNET_SENDER_LEN] == ' ') {
      sender s;
      int ok = 1;
      memset(&s, 0, sizeof s);
      memcpy(s.id, line, SG_CARDNET_SENDER_LEN);
      for (i = 0; ok && i < SG_CARDNET_SECRET_LEN; i++) {
        int hi = hex_value(line[SG_CARDNET_SENDER_LEN + 1 + 2 * i]), lo = hex_value(line[SG_CARDNET_SENDER_LEN + 2 + 2 * i]);
        if (hi < 0 || lo < 0) ok = 0;
        else s.secret[i] = (uint8_t)(hi * 16 + lo);
      }
      /* An id already taken is not a second sender: the first line of it stands, as removing it removes one. */
      for (i = 0; ok && i < slot; i++) if (strcmp(senders[i].id, s.id) == 0) ok = 0;
      if (ok && sg_cardnet_sender_ok(s.id)) senders[slot++] = s;
      sg_wipe(&s, sizeof s);
    }
    line = end + 1;
  }
  sg_wipe(text, sizeof text);
}

/*
 * No request made before this program started is taken after it. What the program remembers of each sender's last
 * request is lost when it stops, so it starts from "now" for all of them. On a machine without a clock of its own
 * "now" is not known when the program starts: then nothing is taken at all (a request's time cannot be judged), and
 * the floor is laid at the first moment the time is known, before any request is looked at.
 */
static void set_floor(void) {
  uint64_t now = wall_ms();
  int i;
  if (floor_set || now == 0) return;
  for (i = 0; i < SG_NET_SENDERS; i++) if (senders[i].last_ms < now) senders[i].last_ms = now;
  floor_set = 1;
}

/* ---- the door ---- */

static void close_door(void) {
  int i;
  if (listen_fd >= 0) close(listen_fd);
  listen_fd = -1;
  for (i = 0; i < SG_NET_CONNS; i++) {
    if (conns[i].fd >= 0) close(conns[i].fd);
    conns[i].fd = -1;
    sg_wipe(conns[i].buf, sizeof conns[i].buf);
  }
}

static int open_door(void) {
  struct sockaddr_in6 addr;
  int fd, yes = 1, no = 0;
  if (listen_fd >= 0) return 0;
  fd = socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &no, sizeof no); /* both families on the one socket */
  memset(&addr, 0, sizeof addr);
  addr.sin6_family = AF_INET6;
  addr.sin6_port = htons(SG_NET_PORT);
  if (bind(fd, (const struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 8) != 0) {
    /* Tried again every turn; said once until it opens. */
    if (!said_door_failed) fprintf(stderr, "sg-cards: the port %d cannot be opened (%s); the door stays closed and is tried again\n", SG_NET_PORT, strerror(errno));
    said_door_failed = 1;
    close(fd);
    return -1;
  }
  said_door_failed = 0;
  listen_fd = fd;
  return 0;
}

/* Another machine on the same network, not the internet: private and link-local addresses, and this machine. */
static int is_local(const struct in6_addr *a) {
  const uint8_t *b = a->s6_addr;
  if (IN6_IS_ADDR_V4MAPPED(a)) {
    const uint8_t *v4 = b + 12;
    return v4[0] == 10 || v4[0] == 127 || (v4[0] == 172 && (v4[1] & 0xf0) == 16) || (v4[0] == 192 && v4[1] == 168) ||
           (v4[0] == 169 && v4[1] == 254);
  }
  return IN6_IS_ADDR_LOOPBACK(a) || IN6_IS_ADDR_LINKLOCAL(a) || (b[0] & 0xfe) == 0xfc;
}

/* 1 when this address may make one more request this minute. */
static int within_rate(const struct in6_addr *a, uint64_t now) {
  uint64_t minute = now / 60000u;
  unsigned i;
  for (i = 0; i < ADDRESSES; i++) {
    if (counters[i].minute == minute && memcmp(counters[i].addr, a->s6_addr, 16) == 0) return ++counters[i].count <= PER_MINUTE;
  }
  /* A new address this minute takes the place of the oldest note. When more addresses than there is room for
   * come in one minute, the oldest of them is forgotten and may ask again: the table is small on purpose, and
   * what protects the device is the signature, not this count. */
  memcpy(counters[counter_next].addr, a->s6_addr, 16);
  counters[counter_next].minute = minute;
  counters[counter_next].count = 1;
  counter_next = (counter_next + 1) % ADDRESSES;
  return 1;
}

static void drop(conn *c) {
  if (c->fd >= 0) close(c->fd);
  c->fd = -1;
  c->used = 0;
  sg_wipe(c->buf, sizeof c->buf);
}

/* A status line and nothing else: no body, ever, and the same few bytes whoever asks. */
static void say(int fd, int status) {
  static const char *const lines[] = {
    "HTTP/1.1 204 No Content\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 409 Conflict\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
    "HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
  };
  const char *text = lines[status == 204 ? 0 : status == 400 ? 1 : status == 409 ? 3 : status == 429 ? 4 : 2];
  char unread[512];
  int reads = 0;
  (void)send(fd, text, strlen(text), MSG_NOSIGNAL | MSG_DONTWAIT);
  /* What the other side already sent is taken off the line and thrown away: closed with it unread, the answer
   * would reach the other side as a reset instead of as these words. At most 32 reads (16 KB): a client that keeps
   * sending is not followed, and gets the reset. */
  while (reads++ < 32 && recv(fd, unread, sizeof unread, MSG_DONTWAIT) > 0) {}
}

static void answer(conn *c, int status) {
  say(c->fd, status);
  drop(c);
}

/* A whole request is in the buffer. */
static void serve(conn *c, const sg_card_request *request) {
  static const uint8_t nobody[SG_CARDNET_SECRET_LEN] = {0};
  const uint8_t *body = (const uint8_t *)c->buf + request->head_len;
  uint64_t now = wall_ms(), floor_ms = 0, *last = &floor_ms;
  const uint8_t *secret = nobody;
  char text[SG_CARD_BODY_MAX + 1];
  int i, known = 0;
  for (i = 0; i < SG_NET_SENDERS; i++) {
    if (senders[i].id[0] && strcmp(senders[i].id, request->sender) == 0) {
      secret = senders[i].secret;
      last = &senders[i].last_ms;
      known = 1;
    }
  }
  /* The same work whether the sender is known or not; a clock that is not set believes nobody. */
  if (sg_cardnet_verify(request, secret, body, now, last) != 0 || !known || now == 0 || !floor_set) {
    answer(c, 401);
    return;
  }
  if (request->is_delete) {
    sink.clear(request->id);
    answer(c, 204);
    return;
  }
  memcpy(text, body, request->body_len);
  text[request->body_len] = 0;
  /* A body with a zero byte in it would be cut short where it stands; it is not a card. */
  if (strlen(text) != request->body_len) {
    answer(c, 400);
    return;
  }
  switch (sink.set(request->id, text)) {
    case SG_NET_TAKEN: answer(c, 204); break;
    case SG_NET_FULL: answer(c, 409); break;
    default: answer(c, 400); break;
  }
  sg_wipe(text, sizeof text);
}

static void read_conn(conn *c, uint64_t now) {
  sg_card_request request;
  ssize_t n = recv(c->fd, c->buf + c->used, sizeof c->buf - 1 - c->used, MSG_DONTWAIT);
  if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
    drop(c);
    return;
  }
  if (n > 0) c->used += (size_t)n;
  switch (sg_cardnet_parse_head(c->buf, c->used, &request)) {
    case SG_REQ_BAD: answer(c, 401); return;
    case SG_REQ_OK:
      if (c->used >= request.head_len + request.body_len) {
        /* Exactly the request and not a byte more: what follows it was not asked for and is not read. */
        if (c->used > request.head_len + request.body_len) answer(c, 401);
        else serve(c, &request);
        return;
      }
      break;
    case SG_REQ_MORE: break;
  }
  /* Slow, or more than a request can be: dropped without a word. */
  if (now - c->since_ms > REQUEST_MS || c->used >= sizeof c->buf - 1) drop(c);
}

void sg_net_start(const char *state_dir, const sg_net_sink *to) {
  char setting[8];
  int i;
  sink = *to;
  for (i = 0; i < SG_NET_CONNS; i++) conns[i].fd = -1;
  if (!state_dir) return;
  state_fd = open(state_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (state_fd >= 0) {
    struct stat st;
    if (fstat(state_fd, &st) != 0 || st.st_uid != geteuid() || (st.st_mode & 077) != 0) {
      close(state_fd);
      state_fd = -1;
    }
  }
  if (state_fd < 0) {
    fprintf(stderr, "sg-cards: no state directory of its own: cards from the network stay closed\n");
    return;
  }
  load_senders();
  set_floor();
  /* What a person chose is remembered; the port itself opens only while a display is there to say it is open. */
  is_open = load_file("net", setting, sizeof setting) == 0 && strcmp(setting, "on\n") == 0;
  fprintf(stderr, "sg-cards: cards from the network are %s\n", is_open ? "open" : "closed");
}

int sg_net_poll_fds(struct pollfd *fds) {
  int n = 0, i;
  if (listen_fd >= 0) {
    fds[n].fd = listen_fd;
    fds[n++].events = POLLIN;
  }
  for (i = 0; i < SG_NET_CONNS; i++) {
    if (conns[i].fd < 0) continue;
    fds[n].fd = conns[i].fd;
    fds[n++].events = POLLIN;
  }
  return n;
}

int sg_net_turn(int display_present) {
  uint64_t now = mono_ms();
  int i, accepted, was_listening = listen_fd >= 0;
  set_floor();
  /* The door is open when a person opened it and a display is connected: an open door is one a screen says is
   * open, and has an item on it to close it. A door whose port cannot be opened is not left waiting to open by
   * itself later, when nobody chose it again and the screen said it was closed: it is closed, and a person opens it
   * again at the device. */
  if (is_open && display_present) {
    if (listen_fd < 0 && open_door() != 0) {
      is_open = 0;
      if (save_file("net", "off\n") < 0) fprintf(stderr, "sg-cards: the door's setting cannot be saved\n");
      fprintf(stderr, "sg-cards: cards from the network are closed: the port could not be opened\n");
    }
  } else if (listen_fd >= 0) {
    close_door();
  }
  for (accepted = 0; listen_fd >= 0 && accepted < ACCEPTS_PER_TURN; accepted++) {
    struct sockaddr_in6 peer;
    socklen_t len = sizeof peer;
    conn *c = NULL;
    int fd = accept4(listen_fd, (struct sockaddr *)&peer, &len, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) break;
    /* From outside the local network: not a word. */
    if (len < sizeof peer || peer.sin6_family != AF_INET6 || !is_local(&peer.sin6_addr)) {
      close(fd);
      continue;
    }
    /* Too many from this address: told so before anything it sent is looked at, and no place is taken. */
    if (!within_rate(&peer.sin6_addr, now)) {
      say(fd, 429);
      close(fd);
      continue;
    }
    /*
     * A place for it. An address holds one: its new connection takes the place of its old one. With every place
     * taken, the one that has waited longest goes: a connection that says nothing cannot keep the others out, it
     * can only be here until the next one comes. What protects a real request is that it is read at once, below.
     */
    for (i = 0; i < SG_NET_CONNS; i++) {
      if (conns[i].fd >= 0 && memcmp(conns[i].addr, peer.sin6_addr.s6_addr, 16) == 0) c = &conns[i];
    }
    for (i = 0; !c && i < SG_NET_CONNS; i++) if (conns[i].fd < 0) c = &conns[i];
    if (!c) {
      c = &conns[0];
      for (i = 1; i < SG_NET_CONNS; i++) if (conns[i].since_ms < c->since_ms) c = &conns[i];
    }
    drop(c);
    c->fd = fd;
    c->since_ms = now;
    memcpy(c->addr, peer.sin6_addr.s6_addr, 16);
    read_conn(c, now);
  }
  for (i = 0; i < SG_NET_CONNS; i++) if (conns[i].fd >= 0) read_conn(&conns[i], now);
  return was_listening != (listen_fd >= 0);
}

void sg_net_state_line(char *out, size_t cap) {
  /* What is so, not what was chosen: a door that could not be opened is closed. */
  size_t n = (size_t)snprintf(out, cap, "state %s", listen_fd >= 0 ? "on" : "off");
  int i;
  for (i = 0; i < SG_NET_SENDERS && n < cap; i++) if (senders[i].id[0]) n += (size_t)snprintf(out + n, cap - n, " %s", senders[i].id);
}

int sg_net_command(const char *line, char *secret_line, size_t cap) {
  int i, saved;
  if (cap) secret_line[0] = 0;
  if (state_fd < 0) {
    fprintf(stderr, "sg-cards: no state directory of its own: the door and the senders cannot change\n");
    return 0;
  }
  if (strcmp(line, "net on") == 0 || strcmp(line, "net off") == 0) {
    int want = line[5] == 'n';
    /* Opened at once (the display that asked is there), and kept only when it opened: a port that cannot be
     * opened leaves the door closed, and the state the display is told next says so. */
    if (want && open_door() != 0) {
      fprintf(stderr, "sg-cards: the door was not opened: the port could not be opened\n");
      return 1;
    }
    /* Kept: a setting that could not be written does not take effect, so that what is on the disk and what is done
     * are the same after a restart. */
    saved = save_file("net", want ? "on\n" : "off\n");
    if (saved < 0) {
      fprintf(stderr, "sg-cards: the door could not be %s: its setting cannot be saved\n", want ? "opened" : "closed");
      if (want && !is_open) close_door();
      return 0;
    }
    is_open = want;
    if (!want) close_door();
    if (saved == SAVE_NOT_PROVEN) fprintf(stderr, "sg-cards: the door is %s for this run; not proven saved\n", is_open ? "open" : "closed");
    else fprintf(stderr, "sg-cards: cards from the network are %s\n", is_open ? "open" : "closed");
    return 1;
  }
  if (strcmp(line, "sender new") == 0) {
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    uint8_t random[SG_CARDNET_SENDER_LEN];
    char hex[2 * SG_CARDNET_SECRET_LEN + 1];
    sender *s = NULL;
    for (i = 0; i < SG_NET_SENDERS; i++) if (!senders[i].id[0]) { s = &senders[i]; break; }
    if (!s) return 0;
    if (getrandom(s->secret, sizeof s->secret, 0) != (ssize_t)sizeof s->secret || getrandom(random, sizeof random, 0) != (ssize_t)sizeof random) {
      sg_wipe(s, sizeof *s);
      return 0;
    }
    /* 36 divides 252: the bytes above it are not used, so that every character is as likely as any other. */
    for (i = 0; i < SG_CARDNET_SENDER_LEN; i++) {
      while (random[i] >= 252) if (getrandom(&random[i], 1, 0) != 1) { sg_wipe(s, sizeof *s); return 0; }
      s->id[i] = alphabet[random[i] % 36];
    }
    s->id[SG_CARDNET_SENDER_LEN] = 0;
    /* An id another sender has is not given twice (one in 36^8 per sender, but then a request would be checked
     * against one secret and a removal take the other): nothing is made, and the person may ask again. */
    for (i = 0; i < SG_NET_SENDERS; i++) {
      if (&senders[i] != s && strcmp(senders[i].id, s->id) == 0) {
        sg_wipe(s, sizeof *s);
        return 0;
      }
    }
    s->last_ms = wall_ms(); /* 0 when the time is not known yet: then nothing is taken, and the floor is laid when it is */
    if (s->last_ms == 0) floor_set = 0;
    saved = save_senders();
    if (saved < 0) {
      fprintf(stderr, "sg-cards: no sender was added: the senders cannot be saved\n");
      sg_wipe(s, sizeof *s);
      return 0;
    }
    sg_hex(hex, s->secret, SG_CARDNET_SECRET_LEN);
    snprintf(secret_line, cap, "secret %s %s", s->id, hex);
    sg_wipe(hex, sizeof hex);
    /* That a sender was made is said; its name and secret are not. */
    if (saved == SAVE_NOT_PROVEN) fprintf(stderr, "sg-cards: a sender is added for this run; not proven saved\n");
    else fprintf(stderr, "sg-cards: a sender was added\n");
    return 1;
  }
  if (strncmp(line, "sender del ", 11) == 0 && sg_cardnet_sender_ok(line + 11)) {
    for (i = 0; i < SG_NET_SENDERS; i++) {
      if (senders[i].id[0] && strcmp(senders[i].id, line + 11) == 0) {
        sender kept = senders[i];
        sg_wipe(&senders[i], sizeof senders[i]);
        saved = save_senders();
        if (saved < 0) {
          fprintf(stderr, "sg-cards: the sender was not removed: the senders cannot be saved\n");
          senders[i] = kept; /* not removed from the disk: not removed */
          sg_wipe(&kept, sizeof kept);
          return 0;
        }
        sg_wipe(&kept, sizeof kept);
        /* Gone for this run either way: a secret a person removed is not taken again by this program. */
        if (saved == SAVE_NOT_PROVEN) fprintf(stderr, "sg-cards: a sender is removed for this run; not proven saved\n");
        else fprintf(stderr, "sg-cards: a sender was removed\n");
        return 1;
      }
    }
  }
  return 0;
}
