/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-card: puts a card on the display of this machine, or takes it off.
 *   sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS]
 *   sg-card clear <id>
 * To a display on another machine of the same network, whose owner opened that door at the device:
 *   sg-card --to HOST[:PORT] --sender ID --secret-file FILE set <id> ...      (or the secret in $SG_CARD_SECRET)
 * The secret is the 32 hex digits the device showed once. It is never given on the command line, where other users
 * of this machine could read it.
 * The id is 1 to 24 characters of a-z, 0-9 and '-', and not "status". A card lives for --ttl seconds (60 to
 * 86400; 900 when not given); send it again before then to keep it. The socket is $SG_CARDS_SOCKET, or /run/spacegoat/cards.sock; the
 * sender must be in the group that may write to it.
 * Exit: 0 the card service took the card (or cleared it), 1 refused (the reason is printed), 2 the card service
 * cannot be reached, 64 the command was not used as it should be. Taken is not shown: a card is on the screen only in turn, and only while the status is calm.
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "sg/core.h"

/* A text as a JSON string. Only what the card contract can carry: a quote and a backslash are escaped, anything
 * else below a space is refused here rather than there. */
static int quoted(char *out, size_t cap, const char *text) {
  size_t n = 0;
  if (cap < 3) return -1;
  out[n++] = '"';
  for (; *text; text++) {
    if ((unsigned char)*text < 0x20) return -1;
    if (n + 4 >= cap) return -1;
    if (*text == '"' || *text == '\\') out[n++] = '\\';
    out[n++] = *text;
  }
  out[n++] = '"';
  out[n] = 0;
  return 0;
}

/* 64 ("used wrongly") is apart from 1 ("refused"), so that a script can tell its own mistake from a full table. */
/* Sends one signed request and reads its status line. Returns the HTTP status; 0 when nothing came back, NO_HOST
 * when the name is not one, NO_CONNECTION when nothing there took the connection. */
#define NO_HOST (-1)
#define NO_CONNECTION (-2)
static int over_network(const char *to, const char *sender, const uint8_t *secret, const char *method, const char *id,
                        const char *body) {
  char host[128], port[8] = "8765", path[40], timestamp[24], signature[65], request[SG_CARD_BODY_MAX + 512], answer[64];
  struct addrinfo hints, *list = NULL, *it;
  struct timeval wait = {5, 0};
  struct timespec now;
  /* host, host:port, [v6]:port, or a bare IPv6 address (more than one colon and no brackets: all of it is the host). */
  const char *last = strrchr(to, ':');
  const char *colon = last && !strchr(last, ']') && (to[0] == '[' || strchr(to, ':') == last) ? last : NULL;
  size_t host_len = colon ? (size_t)(colon - to) : strlen(to), body_len = body ? strlen(body) : 0;
  ssize_t got;
  int fd = -1, n, status = 0;
  if (host_len == 0 || host_len >= sizeof host) return NO_HOST;
  memcpy(host, to, host_len);
  host[host_len] = 0;
  if (host[0] == '[' && host[host_len - 1] == ']') { /* an IPv6 address in brackets */
    memmove(host, host + 1, host_len - 2);
    host[host_len - 2] = 0;
  }
  if (colon) snprintf(port, sizeof port, "%s", colon + 1);
  clock_gettime(CLOCK_REALTIME, &now);
  snprintf(timestamp, sizeof timestamp, "%lld", (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000);
  snprintf(path, sizeof path, "/cards/%s", id);
  if (sg_cardnet_sign(secret, method, path, timestamp, (const uint8_t *)body, body_len, signature) != 0) return 0;
  n = body ? snprintf(request, sizeof request,
                      "%s %s HTTP/1.1\r\nHost: %s\r\nX-SG-Sender: %s\r\nX-SG-Timestamp: %s\r\nX-SG-Signature: %s\r\n"
                      "Content-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",
                      method, path, host, sender, timestamp, signature, body_len, body)
           : snprintf(request, sizeof request,
                      "%s %s HTTP/1.1\r\nHost: %s\r\nX-SG-Sender: %s\r\nX-SG-Timestamp: %s\r\nX-SG-Signature: %s\r\n"
                      "Connection: close\r\n\r\n",
                      method, path, host, sender, timestamp, signature);
  if (n <= 0 || (size_t)n >= sizeof request) return 0;
  memset(&hints, 0, sizeof hints);
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, port, &hints, &list) != 0) return NO_HOST;
  for (it = list; it && fd < 0; it = it->ai_next) {
    fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0) continue;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
    /* The connecting is given five seconds too, whatever the system's own patience with an address nobody is at. */
    {
      struct pollfd ready = {fd, POLLOUT, 0};
      int flags = fcntl(fd, F_GETFL), failed = 0;
      socklen_t size = sizeof failed;
      (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
      if (connect(fd, it->ai_addr, it->ai_addrlen) != 0 &&
          (errno != EINPROGRESS || poll(&ready, 1, 5000) != 1 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &failed, &size) != 0 || failed)) {
        close(fd);
        fd = -1;
      } else {
        (void)fcntl(fd, F_SETFL, flags);
      }
    }
  }
  freeaddrinfo(list);
  if (fd < 0) return NO_CONNECTION;
  /* The answer is read even when the request could not be written whole: a device that has had enough of this
   * address says so before it reads anything. */
  (void)!write(fd, request, (size_t)n);
  got = read(fd, answer, sizeof answer - 1);
  if (got > 12) {
    answer[got] = 0;
    if (strncmp(answer, "HTTP/1.1 ", 9) == 0) status = atoi(answer + 9);
  }
  sg_wipe(request, sizeof request);
  close(fd);
  return status;
}

/* What an answer other than "taken" means, said once for both commands. The exit code. */
static int refused(int status, const char *to) {
  if (status == NO_HOST) { fprintf(stderr, "sg-card: %s is not a host this machine can find\n", to); return 2; }
  if (status == NO_CONNECTION) { fprintf(stderr, "sg-card: nothing at %s takes cards: the device is off, elsewhere, or its door is closed\n", to); return 2; }
  if (status == 0) { fprintf(stderr, "sg-card: no answer from %s\n", to); return 2; }
  if (status == 409) fprintf(stderr, "sg-card: the card service already holds %d cards\n", SG_CARDS_MAX);
  else if (status == 429) fprintf(stderr, "sg-card: too many requests from this address this minute\n");
  else if (status == 400) fprintf(stderr, "sg-card: refused: not a card\n");
  else fprintf(stderr, "sg-card: not accepted (%d): the sender is not known there, the secret is wrong, or the clocks differ\n", status);
  return 1;
}

static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

/* The secret as the device showed it: 32 hex digits, with or without spaces between the groups. */
static int read_secret(const char *text, uint8_t out[SG_CARDNET_SECRET_LEN]) {
  int have = 0, high = -1;
  for (; *text; text++) {
    int v = hex_digit(*text);
    if (*text == ' ' || *text == '\n' || *text == '\r' || *text == '-') continue;
    if (v < 0 || have >= SG_CARDNET_SECRET_LEN) return -1;
    if (high < 0) high = v;
    else {
      out[have++] = (uint8_t)(high * 16 + v);
      high = -1;
    }
  }
  return have == SG_CARDNET_SECRET_LEN && high < 0 ? 0 : -1;
}

static int usage(void) {
  fprintf(stderr, "usage: sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS]\n"
                  "       sg-card clear <id>\n"
                  "       sg-card --to HOST[:PORT] --sender ID --secret-file FILE set|clear ...\n");
  return 64;
}

int main(int argc, char **argv) {
  const char *path = getenv("SG_CARDS_SOCKET"), *title = NULL, *value = NULL, *note = NULL, *bar = NULL, *ttl = "900";
  char line[SG_CARD_BODY_MAX + 128], body[SG_CARD_BODY_MAX + 1], a[600], b[600], c[600], answer[32];
  struct sockaddr_un addr;
  struct timeval wait = {5, 0};
  ssize_t got;
  int fd, i, n;

  const char *to = NULL, *net_sender = NULL, *secret_file = NULL;
  uint8_t secret[SG_CARDNET_SECRET_LEN];

  if (!path || !path[0]) path = "/run/spacegoat/cards.sock";
  /* The three that say "over the network" come first. */
  while (argc >= 3 && strncmp(argv[1], "--", 2) == 0) {
    if (strcmp(argv[1], "--to") == 0) to = argv[2];
    else if (strcmp(argv[1], "--sender") == 0) net_sender = argv[2];
    else if (strcmp(argv[1], "--secret-file") == 0) secret_file = argv[2];
    else return usage();
    argv += 2;
    argc -= 2;
  }
  if (to) {
    char text[128] = "";
    const char *from_env = getenv("SG_CARD_SECRET");
    if (!net_sender || !sg_cardnet_sender_ok(net_sender)) {
      fprintf(stderr, "sg-card: --sender is the 8 characters the device showed\n");
      return 64;
    }
    if (secret_file) {
      /* All of the file: the secret may be in it as the screen showed it, on two lines. */
      FILE *f = fopen(secret_file, "r");
      size_t had = f ? fread(text, 1, sizeof text - 1, f) : 0;
      if (f) fclose(f);
      text[had] = 0;
      if (!f || had == 0) {
        fprintf(stderr, "sg-card: cannot read %s\n", secret_file);
        return 64;
      }
    } else if (from_env) {
      snprintf(text, sizeof text, "%s", from_env);
    }
    {
      int read_ok = read_secret(text, secret) == 0;
      sg_wipe(text, sizeof text);
      if (!read_ok) {
        sg_wipe(secret, sizeof secret);
        fprintf(stderr, "sg-card: the secret is the 32 hex digits the device showed, in --secret-file or $SG_CARD_SECRET\n");
        return 64;
      }
    }
  } else if (net_sender || secret_file) {
    return usage();
  }
  if (argc < 3) return usage();
  if (!sg_card_id_ok(argv[2])) {
    fprintf(stderr, "sg-card: the id is 1 to %d characters of a-z, 0-9 and '-', and not \"status\"\n", SG_CARD_ID_MAX);
    return 1;
  }
  if (strcmp(argv[1], "clear") == 0 && argc == 3) {
    if (to) {
      int status = over_network(to, net_sender, secret, "DELETE", argv[2], NULL);
      sg_wipe(secret, sizeof secret);
      return status == 204 ? 0 : refused(status, to);
    }
    n = snprintf(line, sizeof line, "clear %s\n", argv[2]);
  } else if (strcmp(argv[1], "set") == 0) {
    sg_card check;
    for (i = 3; i + 1 < argc; i += 2) {
      if (strcmp(argv[i], "--title") == 0) title = argv[i + 1];
      else if (strcmp(argv[i], "--value") == 0) value = argv[i + 1];
      else if (strcmp(argv[i], "--note") == 0) note = argv[i + 1];
      else if (strcmp(argv[i], "--bar") == 0) bar = argv[i + 1];
      else if (strcmp(argv[i], "--ttl") == 0) ttl = argv[i + 1];
      else return usage();
    }
    if (i != argc || !title || !value) return usage();
    if (quoted(a, sizeof a, title) != 0 || quoted(b, sizeof b, value) != 0 || quoted(c, sizeof c, note ? note : "") != 0) {
      fprintf(stderr, "sg-card: a text is too long or has a character a card cannot carry\n");
      return 1;
    }
    /* Numbers go in as they were typed; the same strict reading the display uses says whether they are numbers. */
    if (strspn(ttl, "0123456789") != strlen(ttl) || (bar && strspn(bar, "0123456789") != strlen(bar))) return usage();
    n = snprintf(body, sizeof body, "{\"title\":%s,\"value\":%s,\"note\":%s,\"bar\":%s,\"ttl_s\":%s}", a, b, c, bar ? bar : "null", ttl);
    if (n <= 0 || (size_t)n >= sizeof body || sg_card_parse(body, (size_t)n, &check) != 0) {
      fprintf(stderr, "sg-card: not a card: the title is at most %d letters, the value %d, the note %d; the bar is 0 to 100; "
                      "the time to live is %u to %u seconds\n", SG_CARD_TITLE_POINTS, SG_CARD_VALUE_POINTS, SG_CARD_NOTE_POINTS,
              SG_CARD_TTL_MIN_S, SG_CARD_TTL_MAX_S);
      return 1;
    }
    if (to) {
      int status = over_network(to, net_sender, secret, "PUT", argv[2], body);
      sg_wipe(secret, sizeof secret);
      return status == 204 ? 0 : refused(status, to);
    }
    n = snprintf(line, sizeof line, "set %s %s\n", argv[2], body);
  } else {
    return usage();
  }

  fd = socket(AF_UNIX, SOCK_STREAM, 0);
  memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  if (fd < 0 || strlen(path) >= sizeof addr.sun_path) return 2;
  memcpy(addr.sun_path, path, strlen(path));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
  if (connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
    fprintf(stderr, "sg-card: cannot reach %s: %s\n", path, strerror(errno));
    return 2;
  }
  if (write(fd, line, (size_t)n) != n) return 2;
  /* The answer is one line; it may come in pieces. */
  {
    size_t have = 0;
    answer[0] = 0;
    while (have < sizeof answer - 1 && !strchr(answer, '\n')) {
      got = read(fd, answer + have, sizeof answer - 1 - have);
      if (got <= 0) break;
      have += (size_t)got;
      answer[have] = 0;
    }
    close(fd);
    if (!strchr(answer, '\n')) {
      fprintf(stderr, "sg-card: no answer\n");
      return 2;
    }
  }
  if (strcmp(answer, "ok\n") == 0) return 0;
  if (strcmp(answer, "full\n") == 0) fprintf(stderr, "sg-card: the card service already holds %d cards\n", SG_CARDS_MAX);
  else fprintf(stderr, "sg-card: refused\n");
  return 1;
}
