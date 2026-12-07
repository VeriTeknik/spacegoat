/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-card: puts a card on the display of this machine, or takes it off.
 *   sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS]      (the first format)
 *   sg-card set <id> --eyebrow TEXT --line TEXT [--more TEXT] [--figure VALUE:LABEL]... SHAPE [--ttl SECONDS]
 *   sg-card clear <id>
 * The second format carries the parts of a view (spec/device.md, section 10.6). SHAPE is exactly one of
 *   --ring FILL                  one amount, 0 to 100
 *   --stream FILL:PEAK           a flow now and at its highest, each 0 to 100
 *   --horizon                    no drawing: the words come forward
 *   --row STEPS                  1 to 9 steps, each 1 (done) or 0 (not), as in 1101
 *   --body NAME:FILL[:SIZE]      again for each body, 1 to 6; SIZE 1 to 3, 1 when left out
 *   --node NAME:COUNT            again for each node, 2 to 7; COUNT 0 to 999
 * In the line, one part may be emphasised between two '*', passed on as typed. --figure is given again for each
 * figure, at most 3. Where a flag takes parts joined by colons, the parts are read from the right and a value or a
 * name may itself hold colons: --figure 02:30:start is the value "02:30" with the label "start", and a label cannot
 * hold one. Flags of the two formats are not mixed; a flag given twice (other than --figure, --body and --node) is refused.
 * Every text is checked here as the device would check it (valid UTF-8, no control character, its length in
 * letters), and so is the whole body (at most 1024 bytes), so that a refusal names the flag. --print writes the body
 * to standard output instead of sending it.
 * To a display on another machine of the same network, whose owner opened that door at the device:
 *   sg-card --to HOST[:PORT] --sender ID --secret-file FILE set <id> ...      (or the secret in $SG_CARD_SECRET)
 * The secret is the 32 hex digits the device showed once. It is never given on the command line, where other users
 * of this machine could read it.
 * The id is 1 to 24 characters of a-z, 0-9 and '-', and not "status". A card lives for --ttl seconds (60 to
 * 86400; 900 when not given); send it again before then to keep it. The socket is $SG_CARDS_SOCKET, or /run/spacegoat/cards.sock; the
 * sender must be in the group that may write to it.
 * Exit: 0 the card service took the card (or cleared it, or --print printed it), 1 refused (the reason is printed), 2 the card service
 * cannot be reached, 64 the command was not used as it should be. Taken is not shown: a card is on the screen only in turn, and only while the status is calm.
 */
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "sg/core.h"

/* 64 ("used wrongly") is apart from 1 ("refused"), so that a script can tell its own mistake from a full table. */
/* Sends one signed request and reads its status line. Returns the HTTP status; 0 when nothing came back, NO_TIME
 * when the host was not found and connected to in time, NO_HOST
 * when the name is not one, NO_CONNECTION when nothing there took the connection. */
#define NO_HOST (-1)
#define NO_CONNECTION (-2)
#define NO_TIME (-3)
/* Finding the host and connecting to it take 5 seconds in all, however many addresses the name has; the whole
 * exchange 10. */
#define CONNECT_MS 5000u
#define EXCHANGE_MS 10000u

static uint64_t mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* A name lookup that is not waited for past its time: it runs in a thread of its own, which is left behind (with
 * what it holds) when the time is up; the command ends soon after. The wait is a poll on a pipe the thread writes to
 * when it is done, with a timeout counted on the monotonic clock: setting the wall clock does not lengthen it. */
typedef struct {
  pthread_mutex_t lock;
  int done, failed, abandoned;
  int wake[2]; /* the thread writes one byte to wake[1] when it is done */
  char host[128], port[8];
  struct addrinfo *list;
} lookup;

static void lookup_free(lookup *l) {
  if (l->list) freeaddrinfo(l->list);
  close(l->wake[0]);
  close(l->wake[1]);
  pthread_mutex_destroy(&l->lock);
  free(l);
}

static void *look_up(void *arg) {
  lookup *l = arg;
  struct addrinfo hints, *list = NULL;
  int failed, abandoned;
  memset(&hints, 0, sizeof hints);
  hints.ai_socktype = SOCK_STREAM;
  failed = getaddrinfo(l->host, l->port, &hints, &list) != 0;
  pthread_mutex_lock(&l->lock);
  l->failed = failed;
  l->list = list;
  l->done = 1;
  abandoned = l->abandoned;
  if (!abandoned) (void)!write(l->wake[1], "", 1);
  pthread_mutex_unlock(&l->lock);
  if (abandoned) lookup_free(l);
  return NULL;
}

/* 0 and the addresses in `*out`, NO_HOST, or NO_TIME when `until` (on mono_ms) came first. */
static int look_up_until(const char *host, const char *port, uint64_t until, struct addrinfo **out) {
  lookup *l = calloc(1, sizeof *l);
  pthread_t thread;
  int result;
  *out = NULL;
  if (!l) return NO_HOST;
  if (pipe(l->wake) != 0) {
    free(l);
    return NO_HOST;
  }
  pthread_mutex_init(&l->lock, NULL);
  snprintf(l->host, sizeof l->host, "%s", host);
  snprintf(l->port, sizeof l->port, "%s", port);
  if (pthread_create(&thread, NULL, look_up, l) != 0) {
    lookup_free(l);
    return NO_HOST;
  }
  pthread_detach(thread);
  for (;;) {
    struct pollfd ready = {l->wake[0], POLLIN, 0};
    uint64_t now = mono_ms();
    int done;
    pthread_mutex_lock(&l->lock);
    done = l->done;
    if (!done && now >= until) {
      l->abandoned = 1; /* the thread frees it when it ends */
      pthread_mutex_unlock(&l->lock);
      return NO_TIME;
    }
    pthread_mutex_unlock(&l->lock);
    if (done) break;
    (void)poll(&ready, 1, (int)(until - now));
  }
  result = l->failed ? NO_HOST : 0;
  *out = l->list;
  l->list = NULL;
  lookup_free(l);
  return result;
}

/* The socket's own waits, to what is left before `until` (a millisecond at least). */
static void wait_until(int fd, uint64_t until) {
  uint64_t now = mono_ms(), left = until > now ? until - now : 1;
  struct timeval wait;
  wait.tv_sec = (time_t)(left / 1000u);
  wait.tv_usec = (suseconds_t)((left % 1000u) * 1000u);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
}
static int over_network(const char *to, const char *sender, const uint8_t *secret, const char *method, const char *id,
                        const char *body) {
  char host[128], port[8] = "8765", path[40], timestamp[24], signature[65], request[SG_CARD_BODY_MAX + 512], answer[64];
  struct addrinfo *list = NULL, *it;
  struct timespec now;
  const uint64_t started = mono_ms(), connect_until = started + CONNECT_MS, exchange_until = started + EXCHANGE_MS;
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
  {
    int found = look_up_until(host, port, connect_until, &list);
    if (found != 0) {
      sg_wipe(request, sizeof request);
      return found;
    }
  }
  for (it = list; it && fd < 0 && mono_ms() < connect_until; it = it->ai_next) {
    fd = socket(it->ai_family, it->ai_socktype, it->ai_protocol);
    if (fd < 0) continue;
    /* Each address gets what is left of the five seconds, whatever the system's own patience with an address
     * nobody is at. */
    {
      uint64_t at = mono_ms();
      struct pollfd ready = {fd, POLLOUT, 0};
      int flags = fcntl(fd, F_GETFL), failed = 0;
      socklen_t size = sizeof failed;
      (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
      if (connect(fd, it->ai_addr, it->ai_addrlen) != 0 &&
          (errno != EINPROGRESS || at >= connect_until || poll(&ready, 1, (int)(connect_until - at)) != 1 ||
           getsockopt(fd, SOL_SOCKET, SO_ERROR, &failed, &size) != 0 || failed)) {
        close(fd);
        fd = -1;
      } else {
        (void)fcntl(fd, F_SETFL, flags);
      }
    }
  }
  freeaddrinfo(list);
  if (fd < 0) {
    sg_wipe(request, sizeof request);
    return mono_ms() >= connect_until ? NO_TIME : NO_CONNECTION;
  }
  wait_until(fd, exchange_until);
  /* All of the request, in as many writes as it takes. The answer is read even when it could not be written whole:
   * a device that has had enough of this address says so before it reads anything. */
  {
    size_t sent = 0;
    while (sent < (size_t)n && mono_ms() < exchange_until) {
      ssize_t w;
      wait_until(fd, exchange_until); /* each write gets what is left of the exchange, not its whole time again */
      w = write(fd, request + sent, (size_t)n - sent);
      if (w < 0 && errno == EINTR) continue;
      if (w <= 0) break;
      sent += (size_t)w;
    }
  }
  /* The status line, however many pieces it comes in, until its end, the end of the connection or the wait. */
  {
    size_t have = 0;
    answer[0] = 0;
    while (have < sizeof answer - 1 && !strstr(answer, "\r\n") && mono_ms() < exchange_until) {
      wait_until(fd, exchange_until);
      got = read(fd, answer + have, sizeof answer - 1 - have);
      if (got < 0 && errno == EINTR) continue;
      if (got <= 0) break;
      have += (size_t)got;
      answer[have] = 0;
    }
    if (have > 12 && strncmp(answer, "HTTP/1.1 ", 9) == 0) status = atoi(answer + 9);
  }
  sg_wipe(request, sizeof request);
  close(fd);
  return status;
}

/* What an answer other than "taken" means, said once for both commands. The exit code. */
static int refused(int status, const char *to) {
  if (status == NO_HOST) { fprintf(stderr, "sg-card: %s is not a host this machine can find\n", to); return 2; }
  if (status == NO_TIME) { fprintf(stderr, "sg-card: %s was not found and connected to within %u seconds\n", to, CONNECT_MS / 1000u); return 2; }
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
  fprintf(stderr, "usage: sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS] [--print]\n"
                  "       sg-card set <id> --eyebrow TEXT --line TEXT [--more TEXT] [--figure VALUE:LABEL]... SHAPE\n"
                  "                        [--ttl SECONDS] [--print]\n"
                  "         SHAPE is one of: --ring FILL | --stream FILL:PEAK | --horizon | --row STEPS (as 1101)\n"
                  "                          | --body NAME:FILL[:SIZE]... (1 to 6) | --node NAME:COUNT... (2 to 7)\n"
                  "       sg-card clear <id>\n"
                  "       sg-card --to HOST[:PORT] --sender ID --secret-file FILE set|clear ...\n");
  return 64;
}

/* A body is built here. Every text is checked before it is put in, so only a body that is too long runs over, and
 * one that runs over is refused for its length. */
typedef struct {
  char text[4 * SG_CARD_BODY_MAX];
  size_t len;
  int over;
} builder;

static void put_n(builder *b, const char *s, size_t n) {
  if (b->over || b->len + n >= sizeof b->text) {
    b->over = 1;
    return;
  }
  memcpy(b->text + b->len, s, n);
  b->len += n;
  b->text[b->len] = 0;
}
static void put(builder *b, const char *s) { put_n(b, s, strlen(s)); }
static void put_number(builder *b, unsigned v) {
  char t[16];
  snprintf(t, sizeof t, "%u", v);
  put(b, t);
}
/* A checked text as a JSON string: a quote and a backslash are escaped, nothing else needs to be. */
static void put_text(builder *b, const char *s, size_t n) {
  size_t i;
  put(b, "\"");
  for (i = 0; i < n; i++) {
    if (s[i] == '"' || s[i] == '\\') put(b, "\\");
    put_n(b, s + i, 1);
  }
  put(b, "\"");
}

/* The number of code points in s[0..n), or -1 when it is not valid UTF-8 (overlong forms and surrogates are not),
 * -2 when it holds a character below a space. */
static long points(const char *text, size_t n) {
  const unsigned char *s = (const unsigned char *)text;
  size_t i = 0;
  long count = 0;
  while (i < n) {
    unsigned c = s[i], more, lo = 0x80, hi = 0xbf, k;
    if (c < 0x20) return -2;
    if (c < 0x80) more = 0;
    else if (c >= 0xc2 && c <= 0xdf) more = 1;
    else if (c >= 0xe0 && c <= 0xef) {
      more = 2;
      if (c == 0xe0) lo = 0xa0;
      if (c == 0xed) hi = 0x9f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      more = 3;
      if (c == 0xf0) lo = 0x90;
      if (c == 0xf4) hi = 0x8f;
    } else return -1;
    if (i + more >= n) return -1;
    for (k = 1; k <= more; k++) {
      if (s[i + k] < lo || s[i + k] > hi) return -1;
      lo = 0x80;
      hi = 0xbf;
    }
    i += more + 1;
    count++;
  }
  return count;
}

/* Whether a text can go on a card at all; says why not, naming the flag. */
static int carried(const char *what, const char *s, size_t n) {
  long p = points(s, n);
  if (p == -1) fprintf(stderr, "sg-card: %s is not valid UTF-8\n", what);
  else if (p == -2) fprintf(stderr, "sg-card: %s has a control character (a line break or a tab, for instance), which a card cannot carry\n", what);
  return p >= 0;
}
/* Whether a text that can be carried is min to max code points long; says why not. */
static int fits(const char *what, const char *s, size_t n, long min, long max) {
  long p;
  if (!carried(what, s, n)) return 0;
  p = points(s, n);
  if (p < min || p > max) {
    fprintf(stderr, "sg-card: %s is %ld to %ld letters; this one has %ld\n", what, min, max, p);
    return 0;
  }
  return 1;
}

/* A whole number in digits only, at most `max`. A sign, a point or a space is not part of one. */
static int whole(const char *s, size_t n, unsigned max, unsigned *out) {
  unsigned long v = 0;
  size_t i;
  if (n == 0 || n > 6) return 0;
  for (i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return 0;
    v = v * 10 + (unsigned)(s[i] - '0');
  }
  if (v > max) return 0;
  *out = (unsigned)v;
  return 1;
}

/* The line, with its one optional pair of '*': the marks are not letters, and the pair holds more than spaces. */
static int line_fits(const char *s) {
  size_t n = strlen(s), i, first = 0, second = 0;
  int stars = 0, inside = 0;
  long p;
  if (!carried("--line", s, n)) return 0;
  for (i = 0; i < n; i++) {
    if (s[i] != '*') continue;
    if (stars == 0) first = i;
    else if (stars == 1) second = i;
    stars++;
  }
  if (stars == 1) {
    fprintf(stderr, "sg-card: --line has one '*': the part to emphasise stands between two\n");
    return 0;
  }
  if (stars > 2) {
    fprintf(stderr, "sg-card: --line has %d '*': at most one part is emphasised, between two\n", stars);
    return 0;
  }
  for (i = first + 1; stars == 2 && i < second; i++)
    if (s[i] != ' ') inside = 1;
  if (stars == 2 && !inside) {
    fprintf(stderr, "sg-card: --line has nothing but spaces between its two '*' (or nothing at all)\n");
    return 0;
  }
  p = points(s, n) - stars;
  if (p < 1 || p > SG_VIEW_LINE_POINTS) {
    fprintf(stderr, "sg-card: --line is 1 to %d letters, its two '*' not counted; this one has %ld\n", SG_VIEW_LINE_POINTS, p);
    return 0;
  }
  return 1;
}

/* The last colon of s, or NULL: a value or a name may hold colons, what follows the last one may not. */
static const char *last_colon(const char *s) { return strrchr(s, ':'); }

static int twice(const char *flag) {
  fprintf(stderr, "sg-card: %s is given twice\n", flag);
  return 64;
}

/*
 * The flags of `set`, after its id, into a body in `out` (SG_CARD_BODY_MAX + 1 bytes). 0, or the exit code, with
 * the reason said. `print` is set when the body is to be printed rather than sent.
 */
static int build_set(int argc, char **argv, char *out, int *print) {
  const char *title = NULL, *value = NULL, *note = NULL, *bar = NULL, *ttl = NULL;
  const char *eyebrow = NULL, *line = NULL, *more = NULL, *ring = NULL, *stream = NULL, *row = NULL;
  const char *figure[SG_VIEW_FIGURES_MAX], *body[SG_VIEW_BODIES_MAX], *node[SG_VIEW_NODES_MAX];
  int figures = 0, bodies = 0, nodes = 0, horizon = 0, shapes, first, second, i;
  unsigned ttl_s = 900, a, c;
  /* The flags that are given once at most. */
  const struct {
    const char *name;
    const char **value;
  } once[] = {{"--title", &title}, {"--value", &value}, {"--note", &note},   {"--bar", &bar},       {"--ttl", &ttl},
              {"--eyebrow", &eyebrow}, {"--line", &line}, {"--more", &more}, {"--ring", &ring}, {"--stream", &stream},
              {"--row", &row}};
  size_t k;
  static builder b;
  sg_card check;
  memset(&b, 0, sizeof b);
  *print = 0;

  for (i = 0; i < argc;) {
    const char *flag = argv[i], *v;
    if (strcmp(flag, "--print") == 0) {
      if (*print) return twice(flag);
      *print = 1;
      i++;
      continue;
    }
    if (strcmp(flag, "--horizon") == 0) {
      if (horizon) return twice(flag);
      horizon = 1;
      i++;
      continue;
    }
    if (i + 1 >= argc) return usage();
    v = argv[i + 1]; /* whatever it looks like: "--line --ring" is a line that reads "--ring" */
    i += 2;
    for (k = 0; k < sizeof once / sizeof once[0]; k++)
      if (strcmp(flag, once[k].name) == 0) break;
    if (k < sizeof once / sizeof once[0]) {
      if (*once[k].value) return twice(flag);
      *once[k].value = v;
    } else if (strcmp(flag, "--figure") == 0) {
      if (figures < SG_VIEW_FIGURES_MAX) figure[figures] = v;
      figures++;
    } else if (strcmp(flag, "--body") == 0) {
      if (bodies < SG_VIEW_BODIES_MAX) body[bodies] = v;
      bodies++;
    } else if (strcmp(flag, "--node") == 0) {
      if (nodes < SG_VIEW_NODES_MAX) node[nodes] = v;
      nodes++;
    } else {
      return usage();
    }
  }

  first = title || value || note || bar;
  second = eyebrow || line || more || figures || ring || stream || row || horizon || bodies || nodes;
  if (first && second) {
    fprintf(stderr, "sg-card: --title, --value, --note and --bar are the first format; --eyebrow, --line, --more, --figure "
                    "and the shapes the second: a card is one or the other\n");
    return 64;
  }
  if (ttl) {
    if (strspn(ttl, "0123456789") != strlen(ttl)) return usage();
    if (!whole(ttl, strlen(ttl), SG_CARD_TTL_MAX_S, &ttl_s) || ttl_s < SG_CARD_TTL_MIN_S) {
      fprintf(stderr, "sg-card: --ttl is %u to %u seconds\n", SG_CARD_TTL_MIN_S, SG_CARD_TTL_MAX_S);
      return 1;
    }
  }

  if (!second) {
    /* The first format, built as it always was. */
    if (!title || !value) return usage();
    if (bar && strspn(bar, "0123456789") != strlen(bar)) return usage();
    if (bar && !whole(bar, strlen(bar), 100, &a)) {
      fprintf(stderr, "sg-card: --bar is a whole number from 0 to 100\n");
      return 1;
    }
    if (!fits("--title", title, strlen(title), 1, SG_CARD_TITLE_POINTS) ||
        !fits("--value", value, strlen(value), 1, SG_CARD_VALUE_POINTS) ||
        (note && !fits("--note", note, strlen(note), 0, SG_CARD_NOTE_POINTS)))
      return 1;
    put(&b, "{\"title\":");
    put_text(&b, title, strlen(title));
    put(&b, ",\"value\":");
    put_text(&b, value, strlen(value));
    put(&b, ",\"note\":");
    put_text(&b, note ? note : "", note ? strlen(note) : 0);
    put(&b, ",\"bar\":");
    if (bar) put_number(&b, a);
    else put(&b, "null");
    put(&b, ",\"ttl_s\":");
    put_number(&b, ttl_s);
    put(&b, "}");
  } else {
    shapes = !!ring + !!stream + !!row + horizon + (bodies > 0) + (nodes > 0);
    if (!eyebrow || !line) {
      fprintf(stderr, "sg-card: a card of the second format needs --eyebrow and --line\n");
      return 64;
    }
    if (shapes != 1) {
      fprintf(stderr, "sg-card: a card of the second format has one shape: --ring, --stream, --horizon, --row, --body "
                      "(again for each body) or --node (again for each node)\n");
      return 64;
    }
    if (figures > SG_VIEW_FIGURES_MAX) {
      fprintf(stderr, "sg-card: at most %d --figure\n", SG_VIEW_FIGURES_MAX);
      return 1;
    }
    if (bodies > SG_VIEW_BODIES_MAX) {
      fprintf(stderr, "sg-card: at most %d --body\n", SG_VIEW_BODIES_MAX);
      return 1;
    }
    if (nodes && (nodes < SG_VIEW_NODES_MIN || nodes > SG_VIEW_NODES_MAX)) {
      fprintf(stderr, "sg-card: a constellation has %d to %d --node; this one has %d\n", SG_VIEW_NODES_MIN, SG_VIEW_NODES_MAX, nodes);
      return 1;
    }
    if (!fits("--eyebrow", eyebrow, strlen(eyebrow), 1, SG_VIEW_EYEBROW_POINTS) || !line_fits(line) ||
        (more && !fits("--more", more, strlen(more), 0, SG_VIEW_MORE_POINTS)))
      return 1;
    put(&b, "{\"eyebrow\":");
    put_text(&b, eyebrow, strlen(eyebrow));
    put(&b, ",\"line\":");
    put_text(&b, line, strlen(line));
    if (more) {
      put(&b, ",\"more\":");
      put_text(&b, more, strlen(more));
    }
    for (i = 0; i < figures; i++) {
      const char *colon = last_colon(figure[i]);
      if (!carried("--figure", figure[i], strlen(figure[i]))) return 1;
      if (!colon) {
        fprintf(stderr, "sg-card: --figure is VALUE:LABEL\n");
        return 64;
      }
      if (!fits("--figure: the value", figure[i], (size_t)(colon - figure[i]), 1, SG_VIEW_FIGURE_VALUE_POINTS) ||
          !fits("--figure: the label", colon + 1, strlen(colon + 1), 1, SG_VIEW_FIGURE_LABEL_POINTS))
        return 1;
      put(&b, i == 0 ? ",\"figures\":[{\"value\":" : ",{\"value\":");
      put_text(&b, figure[i], (size_t)(colon - figure[i]));
      put(&b, ",\"label\":");
      put_text(&b, colon + 1, strlen(colon + 1));
      put(&b, i + 1 == figures ? "}]" : "}");
    }
    put(&b, ",\"shape\":{\"kind\":");
    if (ring) {
      if (!whole(ring, strlen(ring), 100, &a)) {
        fprintf(stderr, "sg-card: --ring is a whole number from 0 to 100\n");
        return 1;
      }
      put(&b, "\"ring\",\"fill\":");
      put_number(&b, a);
    } else if (stream) {
      const char *colon = strchr(stream, ':');
      if (!colon || !whole(stream, (size_t)(colon - stream), 100, &a) || !whole(colon + 1, strlen(colon + 1), 100, &c)) {
        fprintf(stderr, "sg-card: --stream is FILL:PEAK, each a whole number from 0 to 100\n");
        return 1;
      }
      put(&b, "\"stream\",\"fill\":");
      put_number(&b, a);
      put(&b, ",\"peak\":");
      put_number(&b, c);
    } else if (horizon) {
      put(&b, "\"horizon\"");
    } else if (row) {
      size_t n = strlen(row);
      if (n < 1 || n > SG_VIEW_STEPS_MAX || strspn(row, "01") != n) {
        fprintf(stderr, "sg-card: --row is 1 to %d steps, each 1 (done) or 0 (not), as in 1101\n", SG_VIEW_STEPS_MAX);
        return 1;
      }
      put(&b, "\"row\",\"steps\":[");
      for (k = 0; k < n; k++) {
        put(&b, k ? "," : "");
        put(&b, row[k] == '1' ? "{\"ok\":true}" : "{\"ok\":false}");
      }
      put(&b, "]");
    } else if (bodies) {
      put(&b, "\"bodies\",\"bodies\":[");
      for (i = 0; i < bodies; i++) {
        /* NAME:FILL[:SIZE], read from the right: when the two last parts are both numbers, they are the fill and
         * the size. */
        const char *s = body[i], *end = last_colon(s), *mid = NULL;
        size_t at;
        unsigned size = 1;
        if (!carried("--body", s, strlen(s))) return 1;
        if (!end) {
          fprintf(stderr, "sg-card: --body is NAME:FILL or NAME:FILL:SIZE\n");
          return 64;
        }
        for (at = (size_t)(end - s); at > 0 && s[at - 1] != ':'; at--) {
        }
        /* s[at - 1] is the colon before the last part, if there is one */
        if (at > 0 && s + at < end && strspn(s + at, "0123456789") >= (size_t)(end - s - at)) mid = s + at - 1;
        if (mid) {
          if (!whole(end + 1, strlen(end + 1), SG_VIEW_BODY_SIZE_MAX, &size) || size < 1) {
            fprintf(stderr, "sg-card: --body: the size is 1 to %d (a name that ends in a colon and digits is read as "
                            "NAME:FILL:SIZE: give the size too)\n", SG_VIEW_BODY_SIZE_MAX);
            return 1;
          }
          if (!whole(mid + 1, (size_t)(end - mid - 1), 100, &a)) {
            fprintf(stderr, "sg-card: --body: the fill is a whole number from 0 to 100\n");
            return 1;
          }
          end = mid;
        } else if (!whole(end + 1, strlen(end + 1), 100, &a)) {
          fprintf(stderr, "sg-card: --body: the fill is a whole number from 0 to 100\n");
          return 1;
        }
        if (!fits("--body: the name", s, (size_t)(end - s), 1, SG_VIEW_BODY_NAME_POINTS)) return 1;
        put(&b, i ? ",{\"name\":" : "{\"name\":");
        put_text(&b, s, (size_t)(end - s));
        put(&b, ",\"fill\":");
        put_number(&b, a);
        put(&b, ",\"size\":");
        put_number(&b, size);
        put(&b, "}");
      }
      put(&b, "]");
    } else {
      put(&b, "\"constellation\",\"nodes\":[");
      for (i = 0; i < nodes; i++) {
        const char *s = node[i], *colon = last_colon(s);
        if (!carried("--node", s, strlen(s))) return 1;
        if (!colon) {
          fprintf(stderr, "sg-card: --node is NAME:COUNT\n");
          return 64;
        }
        if (!whole(colon + 1, strlen(colon + 1), SG_VIEW_NODE_COUNT_MAX, &a)) {
          fprintf(stderr, "sg-card: --node: the count is a whole number from 0 to %d\n", SG_VIEW_NODE_COUNT_MAX);
          return 1;
        }
        if (!fits("--node: the name", s, (size_t)(colon - s), 1, SG_VIEW_NODE_NAME_POINTS)) return 1;
        put(&b, i ? ",{\"name\":" : "{\"name\":");
        put_text(&b, s, (size_t)(colon - s));
        put(&b, ",\"count\":");
        put_number(&b, a);
        put(&b, "}");
      }
      put(&b, "]");
    }
    put(&b, "},\"ttl_s\":");
    put_number(&b, ttl_s);
    put(&b, "}");
  }

  if (b.over || b.len > SG_CARD_BODY_MAX) {
    fprintf(stderr, "sg-card: the card is %s%zu bytes and a card is at most %d bytes (a letter outside ASCII takes two to "
                    "four): shorten a text\n", b.over ? "over " : "", b.len, SG_CARD_BODY_MAX);
    return 1;
  }
  /* What this command checked is the device's rule as this command reads it; the device's own reading decides. */
  if (sg_card_parse(b.text, b.len, &check) != 0) {
    fprintf(stderr, "sg-card: not a card (spec/device.md, sections 9.1 and 10.6)\n");
    return 1;
  }
  memcpy(out, b.text, b.len + 1);
  return 0;
}

int main(int argc, char **argv) {
  const char *path = getenv("SG_CARDS_SOCKET");
  char line[SG_CARD_BODY_MAX + 128], body[SG_CARD_BODY_MAX + 1], answer[32];
  struct sockaddr_un addr;
  struct timeval wait = {5, 0};
  ssize_t got;
  int fd, n;

  const char *to = NULL, *net_sender = NULL, *secret_file = NULL;
  uint8_t secret[SG_CARDNET_SECRET_LEN];

  /* A service that closes the connection before the request is written makes the write fail, and this command
   * says so with its own exit code: it is not ended by the signal such a write raises. */
  signal(SIGPIPE, SIG_IGN);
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
    int print, failed = build_set(argc - 3, argv + 3, body, &print);
    if (failed || print) {
      sg_wipe(secret, sizeof secret);
      if (!failed) printf("%s\n", body);
      return failed;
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
