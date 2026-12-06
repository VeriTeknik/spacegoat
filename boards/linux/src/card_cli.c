/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * sg-card: puts a card on the display of this machine, or takes it off.
 *   sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS]
 *   sg-card clear <id>
 * The id is 1 to 24 characters of a-z, 0-9 and '-'. A card lives for --ttl seconds (60 to 86400; 900 when not
 * given); send it again before then to keep it. The socket is $SG_CARDS_SOCKET, or /run/spacegoat/cards.sock; the
 * sender must be in the group that may write to it.
 * Exit: 0 the card service took the card (or cleared it), 1 refused (the reason is printed), 2 the card service
 * cannot be reached, 64 the command was not used as it should be. Taken is not shown: a card is on the screen only in turn, and only while the status is calm.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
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
static int usage(void) {
  fprintf(stderr, "usage: sg-card set <id> --title TEXT --value TEXT [--note TEXT] [--bar 0..100] [--ttl SECONDS]\n"
                  "       sg-card clear <id>\n");
  return 64;
}

int main(int argc, char **argv) {
  const char *path = getenv("SG_CARDS_SOCKET"), *title = NULL, *value = NULL, *note = NULL, *bar = NULL, *ttl = "900";
  char line[SG_CARD_BODY_MAX + 128], body[SG_CARD_BODY_MAX + 1], a[600], b[600], c[600], answer[32];
  struct sockaddr_un addr;
  struct timeval wait = {5, 0};
  ssize_t got;
  int fd, i, n;

  if (!path || !path[0]) path = "/run/spacegoat/cards.sock";
  if (argc < 3) return usage();
  if (!sg_card_id_ok(argv[2])) {
    fprintf(stderr, "sg-card: the id is 1 to %d characters of a-z, 0-9 and '-'\n", SG_CARD_ID_MAX);
    return 1;
  }
  if (strcmp(argv[1], "clear") == 0 && argc == 3) {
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
