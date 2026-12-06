/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-cards: takes cards from programs on this machine and hands them to the display.
 *   sg-cards [runtime-dir] [display-user] [state-dir]
 * A process of its own, under a user of its own, so that whatever reads bytes other programs send is not the
 * program that holds the device key. It listens on two sockets in its runtime directory:
 *   cards.sock    for senders: any member of this program's group (the socket file's permission is the gate);
 *   display.sock  for the display alone: the kernel says who connected, and only the display's user is let in.
 * The display connects here; it listens to nothing. Nothing about the device, its company or its status ever
 * comes this way: all the display says on this connection is one of four commands about cards from the network
 * (cards_net.h), given by a person at the device.
 *
 * A sender says:        set <id> <json>      clear <id>          and is answered  ok | refused | full
 * The display is told:  set <id> <seconds left> <json>      clear <id>
 *                       state on|off <sender ids>          secret <id> <hex>   (once, when a sender is made)
 * The display says:     net on | net off | sender new | sender del <id>
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "cards_net.h"
#include "sg/core.h"

#define SENDERS 8
#define LINE_MAX_BYTES (SG_CARD_BODY_MAX + SG_CARD_ID_MAX + 16)
#define SENDER_IDLE_S 5
#define ACCEPTS_PER_TURN 16

typedef struct {
  int fd; /* -1: free */
  uint64_t since; /* on a clock that does not jump: a wall clock set backwards would keep a silent sender for ever */
  size_t used;
  char line[LINE_MAX_BYTES + 1];
} sender;

static sender senders[SENDERS];
static int display_fd = -1;
static char display_line[48]; /* what the display is saying; its commands are short */
static size_t display_used;
static sg_cards table;
/* The body of each card as it was sent, to give to a display that connects later. */
static char bodies[SG_CARDS_MAX][SG_CARD_BODY_MAX + 1];
static char body_ids[SG_CARDS_MAX][SG_CARD_ID_MAX + 1];

static uint64_t now_s(void) {
  struct timespec ts;
#ifdef CLOCK_BOOTTIME
  clock_gettime(CLOCK_BOOTTIME, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec;
}

static int listen_on(const char *dir, const char *name, mode_t mode) {
  struct sockaddr_un addr;
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0) return -1;
  memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  if ((size_t)snprintf(addr.sun_path, sizeof addr.sun_path, "%s/%s", dir, name) >= sizeof addr.sun_path) { close(fd); return -1; }
  unlink(addr.sun_path);
  /* Made closed, then opened to whom it is for: never a moment with the default permissions. */
  {
    mode_t old = umask(0777);
    int bound = bind(fd, (const struct sockaddr *)&addr, sizeof addr);
    umask(old);
    if (bound != 0 || chmod(addr.sun_path, mode) != 0 || listen(fd, 8) != 0) { close(fd); return -1; }
  }
  return fd;
}

/* All of it or nothing; a display that does not read is dropped, not waited for. */
static int send_all(int fd, const char *text, size_t len) {
  while (len) {
    ssize_t n = send(fd, text, len, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return -1;
    text += n;
    len -= (size_t)n;
  }
  return 0;
}

/* `left_s`: how much of the card's life is left; it is handed on with the card, so that a display that connects
 * late, or again, does not give the card its whole life anew. */
static void to_display(const char *verb, const char *id, uint64_t left_s, const char *body) {
  char line[LINE_MAX_BYTES + 32];
  int n;
  if (display_fd < 0) return;
  n = body ? snprintf(line, sizeof line, "%s %s %llu %s\n", verb, id, (unsigned long long)left_s, body) : snprintf(line, sizeof line, "%s %s\n", verb, id);
  if (n <= 0 || (size_t)n >= sizeof line || send_all(display_fd, line, (size_t)n) != 0) {
    close(display_fd);
    display_fd = -1;
  }
}

/* A line that is not a card: the state of the network door, or a new sender's secret. */
static void tell_display(const char *text) {
  char line[160];
  int n;
  if (display_fd < 0) return;
  n = snprintf(line, sizeof line, "%s\n", text);
  if (n <= 0 || (size_t)n >= sizeof line || send_all(display_fd, line, (size_t)n) != 0) {
    close(display_fd);
    display_fd = -1;
  }
  sg_wipe(line, sizeof line);
}

static void tell_state(void) {
  char state[96];
  sg_net_state_line(state, sizeof state);
  tell_display(state);
}

static int body_slot(const char *id) {
  int i;
  for (i = 0; i < SG_CARDS_MAX; i++) if (strcmp(body_ids[i], id) == 0) return i;
  return -1;
}

static void forget_body(const char *id) {
  int i = body_slot(id);
  if (i < 0) return;
  sg_wipe(bodies[i], sizeof bodies[i]);
  sg_wipe(body_ids[i], sizeof body_ids[i]);
}

/* Cards that have had their time at `now` are taken back from the display too. */
static void expire_at(uint64_t now) {
  int i;
  for (i = 0; i < SG_CARDS_MAX; i++) {
    int k, alive = 0;
    if (!body_ids[i][0]) continue;
    for (k = 0; k < table.count; k++) if (strcmp(table.cards[k].id, body_ids[i]) == 0 && now < table.cards[k].expires_s) alive = 1;
    if (!alive) {
      to_display("clear", body_ids[i], 0, NULL);
      forget_body(body_ids[i]);
    }
  }
  sg_cards_expire(&table, now);
}

static void expire(void) { expire_at(now_s()); }

/* A card that passed whoever brought it: from a local sender, or believed from the network. */
static sg_net_result take(const char *id, const char *body) {
  sg_card card;
  uint64_t now = now_s();
  if (!sg_card_id_ok(id) || sg_card_parse(body, strlen(body), &card) != 0) return SG_NET_NOT_A_CARD;
  /* The table forgets cards that have had their time when a card is set; what is kept beside the table is brought
   * to the same moment first, the very same one, so that the two never disagree about which places are free. */
  expire_at(now);
  switch (sg_cards_set(&table, id, &card, now)) {
    case SG_CARDS_OK: {
      int slot = body_slot(id), i;
      for (i = 0; slot < 0 && i < SG_CARDS_MAX; i++) if (!body_ids[i][0]) slot = i;
      if (slot < 0) return SG_NET_FULL; /* cannot happen: the table and the bodies have the same room */
      snprintf(body_ids[slot], sizeof body_ids[slot], "%s", id);
      snprintf(bodies[slot], sizeof bodies[slot], "%s", body);
      to_display("set", id, card.ttl_s, body);
      return SG_NET_TAKEN;
    }
    case SG_CARDS_FULL: return SG_NET_FULL;
    default: return SG_NET_NOT_A_CARD;
  }
}

static void untake(const char *id) {
  if (!sg_card_id_ok(id)) return;
  if (sg_cards_clear(&table, id)) {
    forget_body(id);
    to_display("clear", id, 0, NULL);
  }
}

/* One line from a local sender. Returns the answer. */
static const char *handle(char *line) {
  char *id, *body;
  if (strncmp(line, "clear ", 6) == 0) {
    if (!sg_card_id_ok(line + 6)) return "refused\n";
    untake(line + 6);
    return "ok\n";
  }
  if (strncmp(line, "set ", 4) != 0) return "refused\n";
  id = line + 4;
  body = strchr(id, ' ');
  if (!body) return "refused\n";
  *body++ = 0;
  switch (take(id, body)) {
    case SG_NET_TAKEN: return "ok\n";
    case SG_NET_FULL: return "full\n";
    default: return "refused\n";
  }
}

static void drop(sender *s) {
  close(s->fd);
  s->fd = -1;
  s->used = 0;
  sg_wipe(s->line, sizeof s->line);
}

static void read_sender(sender *s) {
  ssize_t n = recv(s->fd, s->line + s->used, LINE_MAX_BYTES - s->used, MSG_DONTWAIT);
  char *end;
  if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) { drop(s); return; }
  if (n < 0) return;
  s->used += (size_t)n;
  s->line[s->used] = 0;
  /* A byte that ends the text early would hide what follows it from the checks. */
  if (memchr(s->line, 0, s->used)) { drop(s); return; }
  while ((end = strchr(s->line, '\n')) != NULL) {
    const char *answer;
    size_t rest;
    *end = 0;
    answer = handle(s->line);
    if (send_all(s->fd, answer, strlen(answer)) != 0) { drop(s); return; }
    rest = s->used - (size_t)(end + 1 - s->line);
    memmove(s->line, end + 1, rest);
    s->used = rest;
    s->line[s->used] = 0;
    s->since = now_s();
  }
  /* A line longer than any card is not a card. */
  if (s->used >= LINE_MAX_BYTES) {
    (void)send_all(s->fd, "refused\n", 8);
    drop(s);
  }
}

int main(int argc, char **argv) {
  const char *dir = argc > 1 ? argv[1] : getenv("RUNTIME_DIRECTORY"), *display_user = argc > 2 ? argv[2] : "spacegoat-display";
  const char *state = argc > 3 ? argv[3] : getenv("STATE_DIRECTORY");
  static const sg_net_sink sink = {take, untake};
  struct passwd *pw;
  uid_t display_uid;
  int cards_listen, display_listen, i;

  if (!dir || !dir[0] || strchr(dir, ':')) dir = "/run/spacegoat";
  pw = getpwnam(display_user);
  if (!pw) {
    fprintf(stderr, "sg-cards: there is no user %s\n", display_user);
    return 2;
  }
  display_uid = pw->pw_uid;
  signal(SIGPIPE, SIG_IGN);
  for (i = 0; i < SENDERS; i++) senders[i].fd = -1;
  sg_cards_init(&table);
  cards_listen = listen_on(dir, "cards.sock", 0660);
  display_listen = listen_on(dir, "display.sock", 0666); /* anyone may knock; only the display's user is let in */
  if (cards_listen < 0 || display_listen < 0) {
    fprintf(stderr, "sg-cards: cannot listen in %s\n", dir);
    return 2;
  }
  fprintf(stderr, "sg-cards: ready in %s\n", dir);
  sg_net_start(state && state[0] && !strchr(state, ':') ? state : NULL, &sink);

  for (;;) {
    struct pollfd fds[3 + SENDERS + 1 + SG_NET_CONNS];
    nfds_t count = 0;
    uint64_t now;
    int accepted;
    fds[count].fd = cards_listen;
    fds[count++].events = POLLIN;
    fds[count].fd = display_listen;
    fds[count++].events = POLLIN;
    if (display_fd >= 0) {
      fds[count].fd = display_fd;
      fds[count++].events = POLLIN;
    }
    for (i = 0; i < SENDERS; i++) {
      if (senders[i].fd < 0) continue;
      fds[count].fd = senders[i].fd;
      fds[count++].events = POLLIN;
    }
    count += (nfds_t)sg_net_poll_fds(fds + count);
    (void)poll(fds, count, 1000);
    now = now_s();
    expire();
    if (sg_net_turn(display_fd >= 0)) tell_state(); /* the door opened or closed: the screen says so */

    /* Senders: those who are waiting, so that the queue does not stay full; but only so many in one turn, so that
     * someone who keeps knocking cannot keep this program at its door. */
    for (accepted = 0; accepted < ACCEPTS_PER_TURN; accepted++) {
      int fd = accept4(cards_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (fd < 0) break;
      {
        sender *s = NULL;
        for (i = 0; i < SENDERS; i++) if (senders[i].fd < 0) { s = &senders[i]; break; }
        if (!s) close(fd); /* all places taken: this one is turned away */
        else {
          s->fd = fd;
          s->used = 0;
          s->since = now;
        }
      }
    }
    /* The display: those who knocked are looked at, and all but the display are turned away at once. */
    for (accepted = 0; accepted < ACCEPTS_PER_TURN; accepted++) {
      int fd = accept4(display_listen, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
      if (fd < 0) break;
      {
        struct ucred peer;
        socklen_t len = sizeof peer;
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &len) != 0 || peer.uid != display_uid) {
          close(fd);
        } else {
          if (display_fd >= 0) close(display_fd); /* the display started again: the new connection is the one */
          display_fd = fd;
          display_used = 0;
          tell_state();
          for (i = 0; i < SG_CARDS_MAX; i++) {
            int k;
            uint64_t at = now_s();
            if (!body_ids[i][0]) continue;
            for (k = 0; k < table.count; k++) {
              if (strcmp(table.cards[k].id, body_ids[i]) == 0 && table.cards[k].expires_s > at) to_display("set", body_ids[i], table.cards[k].expires_s - at, bodies[i]);
            }
          }
        }
      }
    }
    /* The display: a command or nothing. When it goes, it is gone. */
    if (display_fd >= 0) {
      ssize_t n = recv(display_fd, display_line + display_used, sizeof display_line - 1 - display_used, MSG_DONTWAIT);
      if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
        close(display_fd);
        display_fd = -1;
        display_used = 0;
      } else if (n > 0) {
        char *end;
        display_used += (size_t)n;
        display_line[display_used] = 0;
        while (display_fd >= 0 && (end = strchr(display_line, '\n')) != NULL) {
          char secret[80];
          size_t rest;
          *end = 0;
          if (sg_net_command(display_line, secret, sizeof secret)) {
            if (secret[0]) tell_display(secret);
            tell_state();
          } else {
            tell_state(); /* nothing changed; the display is told how things stand */
          }
          sg_wipe(secret, sizeof secret);
          rest = display_used - (size_t)(end + 1 - display_line);
          memmove(display_line, end + 1, rest);
          display_used = rest;
          display_line[display_used] = 0;
        }
        /* Longer than any command: not the display's language. */
        if (display_fd >= 0 && display_used >= sizeof display_line - 1) {
          close(display_fd);
          display_fd = -1;
          display_used = 0;
        }
      }
    }
    for (i = 0; i < SENDERS; i++) {
      if (senders[i].fd < 0) continue;
      read_sender(&senders[i]);
      /* A sender that says nothing for a while gives its place up. */
      if (senders[i].fd >= 0 && now - senders[i].since > SENDER_IDLE_S) drop(&senders[i]);
    }
  }
}
