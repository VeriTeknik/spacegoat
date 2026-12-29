/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "app.h"
#include "net_address.h"
#include "setup_form.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <sys/random.h>
#ifdef __linux__
#include <sys/timex.h>
#endif

#include "press.h"
#include "sg_status_view.h"
#include "store.h"
#include "ui.h"
#include "view_draw.h"

/* ---- the worker: the only thread that waits for the network ---- */

/* The worker fills a reply and its body only while that job is out, and the loop reads them only after the worker has
 * said, under the lock, that it is finished: the two never touch the same buffer at once. Each job has a buffer of its
 * own; the views body has room for one byte past the longest the core reads, so that a longer one is seen as such. */
static struct {
  pthread_mutex_t lock;
  pthread_cond_t wake;
  sg_job todo, finished; /* SG_JOB_NONE: nothing */
  char code[SG_CODE_LEN + 1], device_id[37], views_path[sizeof SG_HUBVIEWS_PATH + 2];
  sg_enroll_reply enroll;
  sg_status_reply status;
  sg_hubviews_reply views;
  char enroll_body[SG_ENROLL_BODY_MAX + 2], status_body[SG_STATUS_BODY_MAX + 2], views_body[SG_HUBVIEWS_BODY_MAX + 2];
} work = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, SG_JOB_NONE, SG_JOB_NONE, "", "", "", {0}, {0}, {0}, "", "", ""};

/* The hub views the flow holds: its memory, given to it once, and written by it alone. */
static sg_hubviews hub_views;

static struct {
  sg_app_config config;
  sg_identity id;
  sg_flow flow;
  char fingerprint[SG_FINGERPRINT_LEN + 1];
  sg_reason fatal; /* SG_REASON_NONE: the flow runs */
  sg_text fatal_text;
  int focus_secondary, finished, fatal_said;
  /* The flow stopped: the loudness it stopped under was handed over with its sound, and is no longer told again (the
   * stopped flow would give the defaults, and the stop's sound may still be waiting to play). */
  int sound_halted;
  int covered; /* what the flow was last told: something of the board's own stands in front of the status screen */
  int menu_drawn;        /* the menu page drawn last (MENU_CLOSED: none) */
  int menu_presenting;   /* that page is new and not on the glass yet (sg_app_presented): its committing items wait */
  int focus_presenting;  /* the focus moved, and the frame that shows where it is now is not on the glass yet: a
                          * selection by the focus waits for it (spec/device.md 8.1) */
  uint64_t focus_shown_press_ms; /* when the last moved focus was presented, on the presses' clock (CLOCK_MONOTONIC):
                                  * a selection by the focus begun before it is refused (sg_press_focus_refuses). The
                                  * press's own time is compared on its own clock: moved to the loop's, two clocks
                                  * read in whole milliseconds apart could place it a millisecond late */
  uint64_t press_now_ms; /* the presses' clock, read with the loop's at the start of this turn */
  uint32_t present_gen;  /* one more each time a screen or a menu page becomes new (sg_app_present_gen) */
  int flow_was_presenting;
  uint64_t flow_was_shown_at;
  uint64_t menu_sig;     /* what that page offered to choose, as drawn (menu_signature) */
  sg_press_clocks clocks; /* the input's clock and this one, and the last suspend between them */
  uint64_t menu_shown_ms; /* when that page was new on the glass: its committing items wait (sg_commit_too_soon) */
  char focus_company[SG_COMPANY_NAME_POINTS * 4 + 1];
  sg_screen last_screen;
  sg_flow_view view;
  pthread_t thread;
  /* Cards: a connection out to the card service, and what it handed over. */
  sg_cards cards;
  int cards_fd;
  /* Views (spec/device.md, section 10): the rotation as set and where its turn is, the view the last frame drew
   * ("" when it drew another screen), and what it drew, said as "view <id>" or "screen <name>" for tests. */
  sg_rotation rotation;
  char view_id[SG_VIEW_ID_MAX + 1];
  int status_turns; /* the critical status screen was the last frame: an input shows a view from it (10.5) */
  char drawn[SG_VIEW_ID_MAX + 16];
  uint64_t started_ms; /* the views' clock starts here, so that it stays small enough for a float */
  /* The setup network (sg-setup): what the service last said, and what was asked of it. */
  int setup_fd, job_out;
  size_t setup_used;
  char setup_line[96], setup_text[2][160], setup_qr[96], setup_joined[SG_SETUP_SSID_MAX + 1];
  uint64_t setup_opened_ms; /* when this display first showed the setup network that is open now */
  sg_setup_state setup;
  enum { SETUP_IDLE, SETUP_WANTED, SETUP_ASKED } setup_request; /* wanted: asked for, waits for the flow to be idle */
  enum { NOTE_NONE, NOTE_JOINED, NOTE_UNAVAILABLE } setup_note;
  int setup_shown; /* the setup screen had the glass the turn before */
  uint64_t setup_retry_ms, setup_until_ms;
  uint64_t cards_retry_ms;
  size_t cards_used;
  char cards_line[SG_CARD_BODY_MAX + SG_CARD_ID_MAX + 32];
  /* Cards from the network, as the card service says they stand; and the menu at the device that changes it. */
  int net_open, sender_count;
  char senders[4][SG_CARDNET_SENDER_LEN + 1];
  char secret_id[SG_CARDNET_SENDER_LEN + 1], secret[SG_UI_SECRET_TEXT]; /* shown once, then wiped */
  enum { MENU_CLOSED, MENU_MAIN, MENU_WAIT_SECRET, MENU_SECRET, MENU_SENDERS } menu;
  int menu_focus;
  uint64_t menu_until_ms;
  sg_ui_menu menu_view;
  char menu_text[SG_UI_MENU_ITEMS + SG_UI_MENU_LINES][96];
  enum { DO_NOTHING, DO_NET, DO_ADD, DO_SENDERS, DO_SETUP, DO_RESET, DO_CLOSE, DO_DONE, DO_BACK, DO_REMOVE } menu_does[SG_UI_MENU_ITEMS];
} app;

static void *worker(void *arg) {
  (void)arg;
  for (;;) {
    sg_job job;
    char code[SG_CODE_LEN + 1], device_id[37], path[sizeof work.views_path];
    pthread_mutex_lock(&work.lock);
    while (work.todo == SG_JOB_NONE) pthread_cond_wait(&work.wake, &work.lock);
    job = work.todo;
    memcpy(code, work.code, sizeof code);
    memcpy(device_id, work.device_id, sizeof device_id);
    memcpy(path, work.views_path, sizeof path);
    pthread_mutex_unlock(&work.lock);
    /* The identity and the hub settings are written once, before this thread starts. */
    if (job == SG_JOB_ENROLL) sg_hub_enroll(&app.config.hub, &app.id, code, &work.enroll, work.enroll_body);
    else if (job == SG_JOB_VIEWS) sg_hub_views(&app.config.hub, &app.id, device_id, path, &work.views, work.views_body);
    else sg_hub_status(&app.config.hub, &app.id, device_id, &work.status, work.status_body);
    sg_wipe(code, sizeof code);
    pthread_mutex_lock(&work.lock);
    sg_wipe(work.code, sizeof work.code);
    work.todo = SG_JOB_NONE;
    work.finished = job;
    pthread_mutex_unlock(&work.lock);
  }
  return NULL;
}

static void hand_to_worker(sg_job job) {
  pthread_mutex_lock(&work.lock);
  snprintf(work.code, sizeof work.code, "%s", sg_flow_code(&app.flow));
  snprintf(work.device_id, sizeof work.device_id, "%s", sg_flow_device_id(&app.flow));
  snprintf(work.views_path, sizeof work.views_path, "%s", sg_flow_views_path(&app.flow));
  work.todo = job;
  app.job_out = 1;
  pthread_cond_signal(&work.wake);
  pthread_mutex_unlock(&work.lock);
}

/* ---- the update hint, for the updater (spec/update.md section 6) ---- */

/* The counter of a status answer's hint goes to the file the updater watches: written beside it and renamed over it,
 * so that the updater never reads half of one; removed when a status answer carries no hint. Only a 200 whose body is
 * a status counts, and a hint field that was there but skipped (malformed, or twice) changes nothing: it says neither
 * a counter nor that there is none. Written only when it changed: the updater's timer looks again at a hint it is
 * waiting on. The file is 0640 whatever the umask: the updater, another user, reads it through the group of the
 * directory (on an image a setgid directory of the group spacegoat-hint, images/common), and no one else does. */
static void tell_updater(const sg_status_reply *reply) {
  static int64_t told = -1; /* -1: nothing said since this program started */
  static int said_fault = 0;
  sg_status_body body;
  char fresh[sizeof app.config.update_hint + 8], text[24];
  int fd, ok;
  if (!app.config.update_hint[0] || reply->transport != SG_TRANSPORT_OK || reply->http_status != 200 ||
      sg_status_parse(reply->body, reply->body_len, &body) != SG_PARSE_OK || body.update_malformed || body.update_counter == told)
    return;
  if (body.update_counter == 0) {
    ok = unlink(app.config.update_hint) == 0 || errno == ENOENT;
  } else {
    int len = snprintf(text, sizeof text, "%lld\n", (long long)body.update_counter);
    snprintf(fresh, sizeof fresh, "%s.new", app.config.update_hint);
    unlink(fresh);
    fd = open(fresh, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0640);
    ok = fd >= 0 && fchmod(fd, 0640) == 0 && write(fd, text, (size_t)len) == len;
    if (fd >= 0 && close(fd) != 0) ok = 0;
    ok = ok && rename(fresh, app.config.update_hint) == 0;
    if (!ok) unlink(fresh);
  }
  if (ok) told = body.update_counter;
  else if (!said_fault) fprintf(stderr, "sg: the update hint cannot be written to %s\n", app.config.update_hint);
  said_fault = !ok;
}

/* ---- what the operating system gives ---- */

static int entropy(void *out, size_t len) {
#ifdef __linux__
  return getrandom(out, len, 0) == (ssize_t)len ? 0 : -1;
#else
  return getentropy(out, len);
#endif
}

/* A generator that fails gives bytes outside the code alphabet, which the core takes as a broken generator. */
static uint8_t random_byte(void *ctx) {
  uint8_t b;
  (void)ctx;
  return entropy(&b, 1) == 0 ? b : 0xff;
}

/* A clock that keeps counting while the machine sleeps: a status read before a suspend is old after it. */
static uint64_t monotonic_ms(void) {
  struct timespec ts;
#ifdef CLOCK_BOOTTIME
  clock_gettime(CLOCK_BOOTTIME, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The clock the inputs are read on (input_evdev.c, main_*.c). */
static uint64_t press_clock_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The program never sets the clock; it only asks whether the system says it is synchronised. */
static int clock_known(void) {
#ifdef __linux__
  struct timex tx;
  int state;
  memset(&tx, 0, sizeof tx);
  state = adjtimex(&tx);
  return state != -1 && state != TIME_ERROR && !(tx.status & STA_UNSYNC);
#else
  return time(NULL) > 1700000000; /* a development machine */
#endif
}

/* An address on something that is not the loopback and not only link-local. */
static int net_up(void) {
  struct ifaddrs *list, *it;
  int up = 0;
  if (getifaddrs(&list) != 0) return 0;
  for (it = list; it && !up; it = it->ifa_next) {
    if (!it->ifa_addr || !(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
    if (it->ifa_addr->sa_family == AF_INET) {
      /* 169.254.0.0/16 is what a machine gives itself when no DHCP server answered: no network yet. */
      const struct sockaddr_in *a = (const struct sockaddr_in *)(const void *)it->ifa_addr;
      if ((ntohl(a->sin_addr.s_addr) & 0xffff0000u) != 0xa9fe0000u) up = 1;
    }
    if (it->ifa_addr->sa_family == AF_INET6) {
      const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)(const void *)it->ifa_addr;
      if (!IN6_IS_ADDR_LINKLOCAL(&a->sin6_addr)) up = 1;
    }
  }
  freeifaddrs(list);
  return up;
}

/* ---- cards ---- */

#define MENU_IDLE_MS 60000u
#define CARDS_RETRY_MS 5000u
/* How much of what the card service sends is read in one turn of the loop. A card service that has gone wrong, or
 * something else in its place, can send without end; the loop that keeps the status honest takes this much and goes
 * on. */
#define CARDS_LINES_PER_TURN 16
#define CARDS_BYTES_PER_TURN 16384u

/* Without its source there are no cards: what the service handed over goes when the connection does. */
static void cards_lost(uint64_t now_ms) {
  /* What was known about the network door went with the connection; a menu that listed it is on its last item,
   * "close", so that a press meant for an item that is no longer there chooses nothing else. */
  if (app.menu != MENU_CLOSED) {
    sg_wipe(app.secret, sizeof app.secret);
    sg_wipe(app.secret_id, sizeof app.secret_id);
    app.menu = MENU_MAIN;
    app.menu_focus = SG_UI_MENU_ITEMS;
  }
  app.net_open = 0;
  app.sender_count = 0;
  sg_wipe(app.senders, sizeof app.senders);
  if (app.cards_fd >= 0) close(app.cards_fd);
  app.cards_fd = -1;
  app.cards_used = 0;
  app.cards_retry_ms = now_ms + CARDS_RETRY_MS;
  sg_wipe(app.cards_line, sizeof app.cards_line);
  sg_cards_init(&app.cards);
}

/* One line from the card service. Everything is checked again here, as if the service had checked nothing. */
static void cards_line(char *line, uint64_t now_ms) {
  uint64_t now_s = now_ms / 1000u;
  if (strncmp(line, "state ", 6) == 0) {
    /* state on|off <sender> <sender> ... */
    char *p = line + 6, *next;
    app.net_open = strncmp(p, "on", 2) == 0 && (p[2] == ' ' || p[2] == 0);
    app.sender_count = 0;
    sg_wipe(app.senders, sizeof app.senders);
    for (p = strchr(p, ' '); p && app.sender_count < 4; p = next) {
      p++;
      next = strchr(p, ' ');
      if (next) *next = 0;
      if (sg_cardnet_sender_ok(p)) memcpy(app.senders[app.sender_count++], p, SG_CARDNET_SENDER_LEN + 1);
      if (next) *next = ' ';
    }
  } else if (strncmp(line, "secret ", 7) == 0) {
    /* secret <sender> <32 hex digits>: taken only when a person at the device has just asked for one. */
    char *id = line + 7, *hex = strchr(id, ' ');
    size_t len = strlen(line); /* all of it is wiped, the digits too, whatever is made of the line */
    if (app.menu == MENU_WAIT_SECRET && hex && hex - id == SG_CARDNET_SENDER_LEN) {
      *hex++ = 0;
      if (sg_cardnet_sender_ok(id) && sg_ui_secret_text(hex, app.secret)) {
        memcpy(app.secret_id, id, sizeof app.secret_id);
        app.menu = MENU_SECRET;
        app.menu_focus = 0;
        /* It stays as long as any menu left alone does, not the moment that was given to wait for it. */
        app.menu_until_ms = now_ms + MENU_IDLE_MS;
      }
    }
    sg_wipe(line, len);
  } else if (strncmp(line, "clear ", 6) == 0) {
    (void)sg_cards_clear(&app.cards, line + 6);
  } else if (strncmp(line, "set ", 4) == 0) {
    /* set <id> <seconds left> <json> */
    char *id = line + 4, *left = strchr(id, ' '), *body;
    unsigned long seconds = 0;
    sg_card card;
    if (!left) return;
    *left++ = 0;
    body = strchr(left, ' ');
    if (!body || body == left || body - left > 6) return;
    *body++ = 0;
    for (; *left; left++) {
      if (*left < '0' || *left > '9') return;
      seconds = seconds * 10u + (unsigned long)(*left - '0');
    }
    if (sg_card_id_ok(id) && sg_card_parse(body, strlen(body), &card) == 0) (void)sg_cards_set_left(&app.cards, id, &card, now_s, (uint32_t)seconds);
  }
}

/* Connects out to the card service when it is not connected, and reads what is there. Never waits. */
static void cards_pump(uint64_t now_ms) {
  ssize_t n;
  unsigned lines = 0;
  size_t bytes = 0;
  if (!app.config.cards_socket[0]) return;
  if (app.cards_fd < 0) {
    struct sockaddr_un addr;
    int fd;
    if (now_ms < app.cards_retry_ms) return;
    app.cards_retry_ms = now_ms + CARDS_RETRY_MS;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, app.config.cards_socket, strlen(app.config.cards_socket));
    /* Never waited for, not even the connecting: a card service whose queue someone filled must not hold up the
     * loop that keeps the status honest. A connection that is not there at once is tried again later. */
    if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) != 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 ||
        connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
      close(fd);
      return;
    }
    app.cards_fd = fd;
    app.cards_used = 0;
    fprintf(stderr, "sg: the card service is connected\n");
  }
  while (lines < CARDS_LINES_PER_TURN && bytes < CARDS_BYTES_PER_TURN) {
    char *end;
    n = recv(app.cards_fd, app.cards_line + app.cards_used, sizeof app.cards_line - 1 - app.cards_used, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
      fprintf(stderr, "sg: the card service is gone\n");
      cards_lost(now_ms);
      return;
    }
    app.cards_used += (size_t)n;
    bytes += (size_t)n;
    app.cards_line[app.cards_used] = 0;
    if (memchr(app.cards_line, 0, app.cards_used)) { cards_lost(now_ms); return; }
    while ((end = strchr(app.cards_line, '\n')) != NULL) {
      size_t rest;
      *end = 0;
      lines++;
      cards_line(app.cards_line, now_ms);
      rest = app.cards_used - (size_t)(end + 1 - app.cards_line);
      memmove(app.cards_line, end + 1, rest);
      app.cards_used = rest;
      app.cards_line[app.cards_used] = 0;
    }
    /* A line longer than any card: this is not the card service's language. */
    if (app.cards_used >= sizeof app.cards_line - 1) { cards_lost(now_ms); return; }
  }
}

/* ---- the setup network (sg-setup) ---- */

#define SETUP_RETRY_MS 5000u
/* How long an answer to `open` is waited for: the longest the setup service may take to open (setup_form.h), and a
 * little more. */
#define SETUP_ASK_MS ((SG_SETUP_OPEN_MAX_S + 15u) * 1000u)
#define SETUP_NOTE_MS 5000u

/* The setup network is not on the screen any more: nothing of its password stays in this program. */
static void setup_forget(void) {
  sg_wipe(&app.setup, sizeof app.setup);
  sg_wipe(app.setup_qr, sizeof app.setup_qr);
  sg_wipe(app.setup_text, sizeof app.setup_text);
}

static void setup_lost(uint64_t now_ms) {
  if (app.setup_fd >= 0) close(app.setup_fd);
  app.setup_fd = -1;
  app.setup_used = 0;
  app.setup_retry_ms = now_ms + SETUP_RETRY_MS;
  app.setup_request = SETUP_IDLE;
  setup_forget(); /* closed: a network whose service is gone is not shown */
  sg_wipe(app.setup_line, sizeof app.setup_line);
}

static void setup_say(const char *command) {
  char line[24];
  int n = snprintf(line, sizeof line, "%s\n", command);
  if (app.setup_fd < 0 || n <= 0 || (size_t)n >= sizeof line) return;
  (void)send(app.setup_fd, line, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

/* One line from the setup service. Read again here as if the service had checked nothing: what is not a whole,
 * well-formed line is "closed". */
static void setup_line(char *line, uint64_t now_ms) {
  sg_setup_state said;
  (void)sg_setup_state_parse(line, &said);
  sg_wipe(line, strlen(line));
  switch (said.phase) {
    case SG_SETUP_WANTED:
      /* The device has no network to be on. It is asked for once the flow has nothing out. */
      if (app.setup_request == SETUP_IDLE && app.setup.phase == SG_SETUP_CLOSED) app.setup_request = SETUP_WANTED;
      return;
    case SG_SETUP_JOINED:
    case SG_SETUP_UNAVAILABLE:
      /* Said for a moment, when a person was waiting for it. */
      if (app.setup_request != SETUP_IDLE || app.setup.phase != SG_SETUP_CLOSED) {
        app.setup_note = said.phase == SG_SETUP_JOINED ? NOTE_JOINED : NOTE_UNAVAILABLE;
        app.setup_until_ms = now_ms + SETUP_NOTE_MS;
        memcpy(app.setup_joined, said.joined, sizeof app.setup_joined);
      }
      app.setup_request = SETUP_IDLE;
      setup_forget();
      sg_wipe(&said, sizeof said);
      return;
    case SG_SETUP_OPEN:
    case SG_SETUP_TRYING:
      /* Only what this display asked for is shown: a service that opened by itself is told to close. */
      if (app.setup_request != SETUP_ASKED && app.setup.phase == SG_SETUP_CLOSED) {
        setup_say("close");
        sg_wipe(&said, sizeof said);
        return;
      }
      app.setup_request = SETUP_IDLE;
      if (app.setup.phase == SG_SETUP_CLOSED) app.setup_opened_ms = now_ms;
      app.setup = said;
      sg_wipe(&said, sizeof said);
      return;
    default:
      /* Closed. What was asked and not yet answered stays asked: "closed" is also what a new connection says. */
      if (app.setup.phase != SG_SETUP_CLOSED) setup_forget();
      return;
  }
}

/* Connects out to the setup service when it is not connected, and reads what is there. Never waits. */
static void setup_pump(uint64_t now_ms) {
  unsigned lines = 0;
  if (!app.config.setup_socket[0]) return;
  if (app.setup_fd < 0) {
    struct sockaddr_un addr;
    int fd;
    if (now_ms < app.setup_retry_ms) return;
    app.setup_retry_ms = now_ms + SETUP_RETRY_MS;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, app.config.setup_socket, strlen(app.config.setup_socket));
    if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) != 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) != 0 ||
        connect(fd, (const struct sockaddr *)&addr, sizeof addr) != 0) {
      close(fd);
      return;
    }
    app.setup_fd = fd;
    app.setup_used = 0;
    fprintf(stderr, "sg: the setup service is connected\n");
  }
  while (lines < 8) {
    char *end;
    ssize_t n = recv(app.setup_fd, app.setup_line + app.setup_used, sizeof app.setup_line - 1 - app.setup_used, MSG_DONTWAIT);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
    if (n <= 0) {
      fprintf(stderr, "sg: the setup service is gone\n");
      setup_lost(now_ms);
      return;
    }
    app.setup_used += (size_t)n;
    app.setup_line[app.setup_used] = 0;
    if (memchr(app.setup_line, 0, app.setup_used)) { setup_lost(now_ms); return; }
    while ((end = strchr(app.setup_line, '\n')) != NULL) {
      size_t rest;
      *end = 0;
      lines++;
      setup_line(app.setup_line, now_ms);
      rest = app.setup_used - (size_t)(end + 1 - app.setup_line);
      memmove(app.setup_line, end + 1, rest);
      app.setup_used = rest;
      app.setup_line[app.setup_used] = 0;
    }
    if (app.setup_used >= sizeof app.setup_line - 1) { setup_lost(now_ms); return; }
  }
}

/* 1 while the setup network has the screen: asked for, open, being tried, or its outcome being said. While it
 * does, the flow is not stepped: nothing is sent to the hub service and no status is shown, cable or no cable. */
static int setup_has_screen(uint64_t now_ms) {
  if (app.setup_note != NOTE_NONE && now_ms >= app.setup_until_ms) {
    app.setup_note = NOTE_NONE;
    sg_wipe(app.setup_joined, sizeof app.setup_joined);
  }
  /* The setup network has the screen for as long as the service's own limit and a little more, whatever the
   * service goes on saying: the status does not stay off the screen because another program says so. */
  if (app.setup.phase != SG_SETUP_CLOSED && now_ms - app.setup_opened_ms > ((uint64_t)SG_SETUP_WINDOW_S + 120u) * 1000u) {
    setup_say("close");
    setup_forget();
  }
  if (app.setup_request == SETUP_ASKED && now_ms >= app.setup_until_ms) {
    /* No answer: the service may be in the middle of opening. It is told to close, and the person is told. */
    setup_say("close");
    app.setup_request = SETUP_IDLE;
    app.setup_note = NOTE_UNAVAILABLE;
    app.setup_until_ms = now_ms + SETUP_NOTE_MS;
  }
  /* Asked of the service only once nothing of the flow is on its way to the hub. */
  if (app.setup_request == SETUP_WANTED && !app.job_out) {
    char command[16];
    size_t len = strlen(app.fingerprint);
    snprintf(command, sizeof command, "open %s", len >= 4 ? app.fingerprint + len - 4 : "0000");
    setup_say(command);
    app.setup_request = SETUP_ASKED;
    app.setup_until_ms = now_ms + SETUP_ASK_MS;
  }
  return app.setup_request != SETUP_IDLE || app.setup.phase != SG_SETUP_CLOSED || app.setup_note != NOTE_NONE;
}

/* The setup screen, as a menu with one item or none. */
static const sg_ui_menu *setup_build(void) {
  sg_ui_menu *m = &app.menu_view;
  sg_lang lang = app.config.lang;
  memset(m, 0, sizeof *m);
  m->big_line = -1;
  m->title = sg_text_of(lang, SG_T_MENU_SETUP); /* the name the menu's item has */
  if (app.setup.phase == SG_SETUP_OPEN) {
    snprintf(app.setup_text[0], sizeof app.setup_text[0], "%s: %s", sg_text_of(lang, SG_T_SETUP_NETWORK), app.setup.name);
    snprintf(app.setup_text[1], sizeof app.setup_text[1], sg_text_of(lang, SG_T_SETUP_LEFT), (app.setup.left_s + 59u) / 60u);
    /* What a phone's camera takes for "join this network". The name and password hold only letters and digits. */
    snprintf(app.setup_qr, sizeof app.setup_qr, "WIFI:T:WPA;S:%s;P:%s;;", app.setup.name, app.setup.password);
    m->lines[0] = sg_text_of(lang, app.setup.failed ? SG_T_SETUP_FAILED : SG_T_SETUP_STEP);
    m->lines[1] = app.setup_text[0];
    m->lines[2] = app.setup.password;
    m->lines[3] = app.setup_text[1];
    m->big_line = 2;
    m->whole_lines = 1u << 1; /* the network's name, typed by hand on some phones */
    m->qr = app.setup_qr;
    m->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    m->count = 1;
  } else if (app.setup.phase == SG_SETUP_TRYING) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_TRYING);
  } else if (app.setup_note == NOTE_JOINED) {
    snprintf(app.setup_text[0], sizeof app.setup_text[0], sg_text_of(lang, SG_T_SETUP_JOINED), app.setup_joined);
    m->lines[0] = app.setup_text[0];
  } else if (app.setup_note == NOTE_UNAVAILABLE) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_UNAVAILABLE);
  } else {
    /* Asked for and not open yet (a request to the hub may be on its way back first): there is a way out. */
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_OPENING);
    m->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    m->count = 1;
  }
  return m;
}

/* ---- the menu at the device ---- */


/* One of the four things the display may say to the card service. Never waited for. */
static void cards_say(const char *command) {
  char line[40];
  int n = snprintf(line, sizeof line, "%s\n", command);
  if (app.cards_fd < 0 || n <= 0 || (size_t)n >= sizeof line) return;
  (void)send(app.cards_fd, line, (size_t)n, MSG_DONTWAIT | MSG_NOSIGNAL);
}

static void menu_close(void) {
  app.menu = MENU_CLOSED;
  /* A secret is on the screen once; when the screen goes, so does it. */
  sg_wipe(app.secret, sizeof app.secret);
  sg_wipe(app.secret_id, sizeof app.secret_id);
}

/* The address another machine of the network can reach this one at, and the card service answers: the best of the
 * machine's own (net_address.h). Empty when it has none. */
static void own_address(char *out, size_t cap) {
  struct ifaddrs *list, *it;
  int best = 0;
  out[0] = 0;
  if (getifaddrs(&list) != 0) return;
  for (it = list; it; it = it->ifa_next) {
    int rank;
    if (!it->ifa_addr || !(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
    rank = sg_net_address_rank(it->ifa_addr);
    if (rank > best) {
      char text[64];
      sg_net_address_text(it->ifa_addr, 8765u /* the card service's port, cards_net.h */, text, sizeof text);
      if (text[0] && strlen(text) < cap) {
        memcpy(out, text, strlen(text) + 1);
        best = rank;
      }
    }
  }
  freeifaddrs(list);
}

/* What the menu shows now, from how things stand now. Returns NULL when it is closed. */
static const sg_ui_menu *menu_build(void) {
  sg_ui_menu *m = &app.menu_view;
  sg_lang lang = app.config.lang;
  int n = 0, i;
  if (app.menu == MENU_CLOSED) return NULL;
  memset(m, 0, sizeof *m);
  m->big_line = -1;
  if (app.menu == MENU_SECRET) {
    char address[64]; /* "[" a whole IPv6 address "]:8765" fits */
    own_address(address, sizeof address);
    m->title = sg_text_of(lang, SG_T_SENDER_NEW_TITLE);
    m->lines[0] = sg_text_of(lang, SG_T_SENDER_NEW_BODY);
    snprintf(app.menu_text[0], sizeof app.menu_text[0], sg_text_of(lang, SG_T_SENDER_ID), app.secret_id);
    m->lines[1] = app.menu_text[0];
    m->lines[2] = app.secret;
    m->big_line = 2;
    if (address[0]) {
      snprintf(app.menu_text[1], sizeof app.menu_text[1], sg_text_of(lang, SG_T_SENDER_ADDRESS), address);
      m->lines[3] = app.menu_text[1];
    }
    m->items[n] = sg_text_of(lang, SG_T_SENDER_DONE);
    app.menu_does[n++] = DO_DONE;
  } else if (app.menu == MENU_SENDERS) {
    m->title = sg_text_of(lang, SG_T_SENDERS_TITLE);
    for (i = 0; i < app.sender_count; i++) {
      snprintf(app.menu_text[i], sizeof app.menu_text[i], sg_text_of(lang, SG_T_SENDER_REMOVE), app.senders[i]);
      m->items[n] = app.menu_text[i];
      app.menu_does[n++] = DO_REMOVE;
    }
    m->items[n] = sg_text_of(lang, SG_T_MENU_BACK);
    app.menu_does[n++] = DO_BACK;
  } else {
    m->title = sg_text_of(lang, SG_T_MENU_TITLE);
    if (app.cards_fd >= 0) {
      m->items[n] = sg_text_of(lang, app.net_open ? SG_T_MENU_NET_ON : SG_T_MENU_NET_OFF);
      app.menu_does[n++] = DO_NET;
      if (app.sender_count < 4) {
        m->items[n] = sg_text_of(lang, SG_T_MENU_SENDER_ADD);
        app.menu_does[n++] = DO_ADD;
      }
      if (app.sender_count > 0) {
        m->items[n] = sg_text_of(lang, SG_T_MENU_SENDERS);
        app.menu_does[n++] = DO_SENDERS;
      }
    } else if (app.config.cards_socket[0]) {
      m->lines[0] = sg_text_of(lang, SG_T_MENU_NO_SERVICE);
    }
    if (app.setup_fd >= 0) {
      m->items[n] = sg_text_of(lang, SG_T_MENU_SETUP);
      app.menu_does[n++] = DO_SETUP;
    }
    m->items[n] = sg_text_of(lang, SG_T_RESET_BUTTON);
    app.menu_does[n++] = DO_RESET;
    m->items[n] = sg_text_of(lang, SG_T_MENU_CLOSE);
    app.menu_does[n++] = DO_CLOSE;
  }
  m->count = n;
  /* The list can grow or shrink under the focus (a sender was added); the focus stays on something that is there. */
  if (app.menu_focus >= n || app.menu_focus < 0) app.menu_focus = n - 1;
  m->focus = app.menu_focus;
  return m;
}

/* What the menu as built last offers to choose: each item, what it does and the words it says, which name what it
 * does it to (the network on or off, the sender removed). Another value: another page, or the same page whose items
 * changed under the person (the network's state, the senders, the card service coming or going). */
static uint64_t menu_signature(int page) {
  uint64_t h = 14695981039346656037ull;
  int i;
  const char *p;
#define SG_MIX(b) (h = (h ^ (uint8_t)(b)) * 1099511628211ull)
  SG_MIX(page);
  if (page == MENU_CLOSED) return h;
  SG_MIX(app.menu_view.count);
  for (i = 0; i < app.menu_view.count; i++) {
    SG_MIX(app.menu_does[i]);
    for (p = app.menu_view.items[i] ? app.menu_view.items[i] : ""; *p; p++) SG_MIX(*p);
    SG_MIX(0);
  }
#undef SG_MIX
  return h;
}

/* The focus moved: where it is now is on the glass only once the frame drawn next is (sg_app_presented). */
static void focus_moved(void) {
  app.focus_presenting = 1;
  app.present_gen++;
}

/* What the person did while the menu was open. Nothing of it reaches the screen flow, except the one item that
 * asks the flow for its reset question. */
/* `down_ms`: when the press began, on the clock of now_ms (0: not known, now_ms is taken). */
static void menu_input(const sg_raw_input *raw, uint64_t now_ms, uint64_t down_ms) {
  int choose = -1;
  (void)menu_build(); /* the items as they stand, so that a choice is of what is there */
  switch (raw->kind) {
    case SG_RAW_FOCUS_NEXT:
    case SG_RAW_BUTTON_SHORT:
      app.menu_focus = (app.menu_focus + 1) % app.menu_view.count;
      focus_moved();
      break;
    case SG_RAW_SELECT:
    case SG_RAW_BUTTON_LONG:
      /* The item the person sees focused, not one the focus moved to that is not on the glass yet, nor by a press
       * begun before it was. */
      if (sg_press_focus_refuses(raw->kind, app.focus_presenting, app.focus_shown_press_ms, raw->down_ms, app.press_now_ms)) return;
      choose = app.menu_focus;
      break;
    case SG_RAW_TOUCH: choose = sg_ui_menu_item_at(raw->x, raw->y); break;
    case SG_RAW_HOLD: menu_close(); return;
    default: break;
  }
  /* While a secret is on its way nothing else is chosen: a second press does not ask for a second sender, and
   * does not make the wait longer. */
  if (app.menu == MENU_WAIT_SECRET) return;
  app.menu_until_ms = now_ms + MENU_IDLE_MS;
  if (choose < 0 || choose >= app.menu_view.count) return;
  /* An item that changes something takes no press that began within the guard of its page being new on the glass
   * (spec/device.md 8.1): the network on or off, a new sender, removing one. Going between pages, the setup network,
   * the reset question, back and close are at once. */
  if ((app.menu_does[choose] == DO_NET || app.menu_does[choose] == DO_ADD || app.menu_does[choose] == DO_REMOVE) &&
      (app.menu_presenting || menu_signature((int)app.menu) != app.menu_sig ||
       sg_commit_too_soon(app.menu_shown_ms, down_ms ? down_ms : now_ms)))
    return;
  switch (app.menu_does[choose]) {
    case DO_NET: cards_say(app.net_open ? "net off" : "net on"); break;
    case DO_ADD:
      cards_say("sender new");
      app.menu = MENU_WAIT_SECRET; /* the secret comes back in a moment, or the menu is as it was */
      app.menu_until_ms = now_ms + 3000u;
      break;
    case DO_SENDERS:
      app.menu = MENU_SENDERS;
      app.menu_focus = app.sender_count; /* "back" */
      break;
    case DO_REMOVE: {
      char command[32];
      snprintf(command, sizeof command, "sender del %s", app.senders[choose]);
      cards_say(command);
      app.menu = MENU_MAIN;
      app.menu_focus = SG_UI_MENU_ITEMS; /* the last item: "close" */
      break;
    }
    case DO_SETUP:
      menu_close();
      if (app.setup_fd >= 0 && app.setup_request == SETUP_IDLE && app.setup.phase == SG_SETUP_CLOSED) app.setup_request = SETUP_WANTED;
      break;
    case DO_RESET:
      menu_close();
      sg_flow_ask_reset(&app.flow);
      break;
    case DO_DONE:
    case DO_BACK:
      sg_wipe(app.secret, sizeof app.secret);
      sg_wipe(app.secret_id, sizeof app.secret_id);
      app.menu = MENU_MAIN;
      app.menu_focus = SG_UI_MENU_ITEMS;
      break;
    case DO_CLOSE: menu_close(); break;
    default: break;
  }
}

/* The device key: loaded, or made once. 0, or -1 with the reason in `why`. */
static int load_identity(sg_reason *why) {
  uint8_t seed[33], check[33];
  int stored = sg_store_get(SG_STORE_SEED, seed, sizeof seed);
  *why = SG_REASON_STORAGE;
  /* A key is made only when there is none. A key that cannot be read stops the device: making a new one over it
   * would turn a passing storage error into a different device. */
  if (stored != 32 && stored != SG_STORE_ABSENT) return -1;
  if (stored == SG_STORE_ABSENT) {
    /* A new key is a new device: what belonged to an earlier pairing goes first. */
    if (sg_store_erase(SG_STORE_CONFIRMED) != 0 || sg_store_erase(SG_STORE_DEVICE_ID) != 0 || sg_store_erase(SG_STORE_CODE) != 0) return -1;
    if (entropy(seed, 32) != 0) {
      *why = SG_REASON_RNG;
      return -1;
    }
    if (sg_store_set(SG_STORE_SEED, seed, 32) != 0 || sg_store_get(SG_STORE_SEED, check, sizeof check) != 32 || memcmp(seed, check, 32) != 0) {
      sg_wipe(seed, sizeof seed);
      sg_wipe(check, sizeof check);
      return -1;
    }
    sg_wipe(check, sizeof check);
    fprintf(stderr, "sg: a new device key was made\n");
  }
  sg_identity_from_seed(&app.id, seed);
  sg_wipe(seed, sizeof seed);
  return 0;
}

void sg_app_start(const sg_app_config *config) {
  char code[SG_CODE_LEN + 2], device_id[38], confirmed[38];
  int have_code, have_id, have_confirmed;
  memset(&app, 0, sizeof app);
  app.config = *config;
  app.last_screen = SG_SCREEN_STARTING;
  app.fatal = SG_REASON_STORAGE;
  app.cards_fd = -1;
  app.setup_fd = -1;
  app.started_ms = monotonic_ms();
  sg_cards_init(&app.cards);
  sg_view_set_lang(config->lang);
  /* A line the core does not read is no line: said once, without what it says, and every card turns as if none
   * was written. */
  sg_rotation_init(&app.rotation);
  if (config->have_views && sg_rotation_parse(config->views, &app.rotation) != 0)
    fprintf(stderr, "sg: the views line is not one this device reads (ids of a-z, 0-9 and -, at most 12, and one time "
                    "of 5 to 60 seconds); the cards turn after the status in the order of their ids\n");
  if (strlen(config->cards_socket) >= sizeof ((struct sockaddr_un *)0)->sun_path) app.config.cards_socket[0] = 0;
  if (strlen(config->setup_socket) >= sizeof ((struct sockaddr_un *)0)->sun_path) app.config.setup_socket[0] = 0;
  if (sg_hub_origin_ok(config->hub.origin) != 0) {
    fprintf(stderr, "sg: the hub address must be https://host[:port]\n");
    app.fatal_text = SG_T_CONFIG_FAULT;
    return;
  }
  if (sg_store_open(config->state_dir, config->create_state_dir) != 0) {
    fprintf(stderr, "sg: the state directory cannot be used (it must belong to this user alone, and no other display "
                    "program may be using it)\n");
    return;
  }
  if (load_identity(&app.fatal) != 0) return;
  sg_fingerprint(app.id.public_key, app.fingerprint);
  /* Absent is normal; unreadable is not, and is never taken for "not paired" or "not confirmed". */
  have_code = sg_store_get(SG_STORE_CODE, code, sizeof code);
  have_id = sg_store_get(SG_STORE_DEVICE_ID, device_id, sizeof device_id);
  have_confirmed = sg_store_get(SG_STORE_CONFIRMED, confirmed, sizeof confirmed);
  if (have_code == SG_STORE_FAULT || have_id == SG_STORE_FAULT || have_confirmed == SG_STORE_FAULT) return;
  /* A value that is there but is not what was stored (empty, cut short, damaged) is a fault as well: dropping a
   * damaged device id would make a paired device ask to be paired again. */
  if ((have_code != SG_STORE_ABSENT && !sg_is_pairing_code(code)) || (have_id != SG_STORE_ABSENT && !sg_is_device_id(device_id)) ||
      (have_confirmed != SG_STORE_ABSENT && !sg_is_device_id(confirmed))) return;
  sg_flow_init(&app.flow, have_code > 0 ? code : NULL, have_id > 0 ? device_id : NULL, have_confirmed > 0 ? confirmed : NULL,
               random_byte, NULL, 0); /* the hold opens this board's menu; the reset question is one of its items */
  sg_wipe(code, sizeof code);
  /* Hub views, in the language of the status texts: the configuration has only Turkish and English, and anything
   * else there is Turkish. It is read once, at start, so the language never changes under a running flow. A libcurl
   * that cannot keep the request within its 5 seconds reads none: a views request must never hold the status up
   * longer. */
  if (sg_hub_views_bounded()) (void)sg_flow_views(&app.flow, &hub_views, app.config.lang == SG_LANG_EN ? "en" : "tr");
  else fprintf(stderr, "sg: this libcurl cannot keep a request within 5 seconds, name lookup included; no hub views are read\n");
  if (pthread_create(&app.thread, NULL, worker, NULL) != 0) return;
  app.fatal = SG_REASON_NONE;
}

int sg_app_finished(void) { return app.finished; }

const char *sg_app_drawn(void) { return app.drawn; }

const char *sg_app_screen_key(void) {
  static char key[sizeof app.drawn + sizeof app.focus_company + 32]; /* fits the 512 bytes main_drm.c keeps */
  snprintf(key, sizeof key, "%s|%d|%d|%d|%s", app.drawn, (int)app.menu, (int)app.setup.phase, app.sender_count, app.focus_company);
  return key;
}

void sg_app_shown_anew(void) {
  sg_flow_shown_anew(&app.flow);
  /* The menu page on the glass is new again: from the moment it is presented. */
  app.menu_presenting = 1;
  app.present_gen++;
}

int sg_app_presenting(void) { return app.flow.presenting || app.menu_presenting || app.focus_presenting; }

uint32_t sg_app_present_gen(void) { return app.present_gen; }

void sg_app_presented(void) {
  uint64_t now = monotonic_ms();
  sg_flow_presented(&app.flow, now);
  if (app.focus_presenting) {
    app.focus_presenting = 0;
    app.focus_shown_press_ms = press_clock_ms();
  }
  if (app.menu_presenting) {
    app.menu_presenting = 0;
    app.menu_shown_ms = now;
  }
}

const char *sg_app_screen_name(void) {
  static const char *const names[] = {"starting", "no-network", "pairing", "connecting", "confirm", "status", "offline",
                                      "refused", "update-needed", "reset-confirm", "halt"};
  return names[app.view.screen];
}

/* What the person did, as one of the flow's inputs, on the screen that was last drawn. */
static sg_input to_flow_input(const sg_raw_input *raw) {
  int before = app.focus_secondary;
  sg_input in;
  if (!raw || raw->kind == SG_RAW_NONE) return SG_IN_NONE;
  /* Enter chooses the button the person sees focused: not one the focus moved to while the glass still shows it on
   * another (a page flip that has not come), nor by a press begun before it was shown (a key held or queued since).
   * Pressed again once it is shown, it is taken. */
  if (sg_press_focus_refuses(raw->kind, app.focus_presenting, app.focus_shown_press_ms, raw->down_ms, app.press_now_ms))
    return SG_IN_NONE;
  in = sg_press_meaning(raw->kind, app.view.has_primary, app.view.has_secondary,
                        raw->kind == SG_RAW_TOUCH ? sg_ui_button_at(raw->x, raw->y) : 0, &app.focus_secondary);
  if (app.focus_secondary != before) focus_moved();
  return in;
}

/* The loudness in force, handed to the sound backend at once after the flow took something that may change it (an
 * answer's settings, its age), before any other work of the turn: a sound it still holds is dropped when sound turns
 * off, and plays at another level from its next note (spec/device.md 7.8). */
static void tell_loudness(void) {
  /* A stopped flow holds no status, so its loudness is the default: never told, or a sound turned off would play
   * again (the halt branch of the turn tells the loudness the turn began with). */
  if (app.sound_halted || app.flow.halted || !app.config.loudness) return;
  app.config.loudness(sg_flow_sound(&app.flow, monotonic_ms() / 1000u));
}

/* The flow counts its waits from the moment a job finished: the time is read again after the work. */
static void finish(sg_job job, int ok, const sg_flow_tick *tick) {
  sg_flow_result result = {0};
  sg_flow_tick after = *tick;
  after.mono_ms = monotonic_ms();
  after.now_s = after.mono_ms / 1000u;
  after.wall_unix = (uint64_t)time(NULL);
  after.input = SG_IN_NONE;
  result.ok = ok;
  sg_flow_done(&app.flow, job, &result, &after);
  tell_loudness();
}

/* The status view, from the status the flow handed out: the flow's view is all a board reads of it. */
static void status_view(const sg_status_body *body, sg_view *out) {
  static sg_status s; /* a status is a little over 1 KB: kept off the stack, and wiped after use */
  memset(&s, 0, sizeof s);
  s.body = *body;
  s.have = 1;
  s.confirmed = 1;
  s.view = SG_SVIEW_STATUS;
  sg_view_from_status(&s, app.config.lang, out);
  sg_wipe(&s, sizeof s);
}

/* The flow's screen became new: it was not waiting to be presented, or it is another one since (a new shown_at). */
static void note_presenting(void) {
  if (app.flow.presenting && (!app.flow_was_presenting || app.flow.shown_at_ms != app.flow_was_shown_at)) app.present_gen++;
  app.flow_was_presenting = app.flow.presenting;
  app.flow_was_shown_at = app.flow.shown_at_ms;
}

/*
 * The status screen as views (spec/device.md, section 10). Which view stands is the core's rotation, asked on every
 * frame with what is true now: the level, whether the flow hands out a status (only one of a confirmed company that
 * was read within its 60 seconds), and the cards whose time is not over. Returns 1 when it drew the frame.
 *
 * The hub views the flow hands out come right after the status, in the order the hub service sent them, and are drawn
 * from the flow's memory in this turn: a pointer into it is not kept past the next call into the flow. A hub view is
 * drawn in its own tone; it makes no sound and changes neither the dot nor anything else of the status, and a tap on
 * it does nothing (sg_app_turn passes a tap to the flow only on the status view).
 *
 * Under a critical level the status is the screen the board always drew: its items in turn with their names and for
 * how long, and the flashing frame of a new alert. Nothing turns by itself then; an input shows another view, and the
 * status comes back after a while, or at once when an alert is new or has grown (the core's rotation). Every other screen (pairing, the company question, "cannot be read", the menu, the setup
 * network) is not this function's; the rotation is told that no status is fresh, so that it starts from the status
 * when the status screen comes back.
 */
static int draw_views(const sg_flow_tick *tick, int setup_on, int menu_on, int turn) {
  const sg_status_body *body = !setup_on && app.view.screen == SG_SCREEN_STATUS ? app.view.status : NULL;
  const char *ids[SG_CARDS_MAX], *hub_ids[SG_HUBVIEWS_MAX];
  sg_rotation_live live = {ids, 0, hub_ids, 0};
  const char *id;
  unsigned i, progress, index = 0, count = 0;
  sg_view view;
  /* A card whose time is over is not live, on this frame already. */
  sg_cards_expire(&app.cards, tick->now_s);
  for (i = 0; i < app.cards.count; i++) ids[live.count++] = app.cards.cards[i].id;
  /* Behind the menu the turn does not go on: it is told no status is fresh, and starts again from the status when
   * the menu closes. */
  if (menu_on) body = NULL;
  /* The hub views the flow just handed out, while their time stands. */
  if (body && app.view.hub_views && tick->now_s < sg_flow_hub_shown_until(&app.flow))
    for (i = 0; i < app.view.hub_count && i < SG_HUBVIEWS_MAX; i++) hub_ids[live.hub_count++] = app.view.hub_views[i].id;
  sg_rotation_alerts(&app.rotation, app.view.alerts);
  id = sg_rotation_showing(&app.rotation, body ? body->level : SG_LEVEL_UNKNOWN, body ? 1 : 0, tick->mono_ms, turn, &live);
  if (!body) return 0;
  if (body->level == SG_LEVEL_CRITICAL && strcmp(id, SG_VIEW_STATUS_ID) == 0) {
    /* Back in place of a view, by itself (its 15 seconds over, or the view gone) or by hand: new to the person, though
     * the flow's screen is the same. A press that began on the view answers nothing here: it would silence an alert,
     * or turn it away again (8.1). Told by what stood and what stands, not by the input: the rotation may not have
     * taken it. */
    if (app.view_id[0]) {
      sg_flow_status_returned(&app.flow, tick->mono_ms);
      note_presenting();
    }
    app.status_turns = 1;
    return 0;
  }
  if (strcmp(id, SG_VIEW_STATUS_ID) == 0) status_view(body, &view);
  else {
    const sg_card *card = NULL;
    const sg_view *hub = NULL;
    for (i = 0; i < live.hub_count && !hub; i++) if (strcmp(app.view.hub_views[i].id, id) == 0) hub = &app.view.hub_views[i];
    for (i = 0; i < app.cards.count && !card && !hub; i++) if (strcmp(app.cards.cards[i].id, id) == 0) card = &app.cards.cards[i];
    /* The rotation names only what it was given as live; a view that is not there is the status. A hub view is
     * copied: what is drawn does not point into the flow's memory. */
    if (hub) view = *hub;
    else if (card) view = card->view;
    else status_view(body, &view);
  }
  /* What the board's other screens say above everything, said here too, in the same order. */
  sg_view_set_notices(app.config.dev_mode ? sg_text_of(app.config.lang, SG_T_DEV_MODE) : NULL,
                      app.net_open ? sg_text_of(app.config.lang, SG_T_NET_BADGE) : NULL);
  progress = sg_rotation_progress(&app.rotation, tick->mono_ms, &index, &count);
  sg_view_draw(&view, body->level, body->company, (float)((double)(tick->mono_ms - app.started_ms) / 1000.0), progress, index, count);
  snprintf(app.view_id, sizeof app.view_id, "%s", view.id);
  snprintf(app.drawn, sizeof app.drawn, "view %s", view.id);
  return 1;
}

void sg_app_turn(const sg_raw_input *input) {
  sg_raw_input dropped;
  uint64_t press_now;
  sg_ui_frame frame;
  sg_flow_tick tick;
  sg_job job;
  int setup_on = 0;
  unsigned tones;
  sg_loudness turn_loudness;
  uint32_t jitter = 0;
  int view_turn = 0; /* 1: the next view, -1: the previous one */

  memset(&frame, 0, sizeof frame);
  frame.lang = app.config.lang;
  frame.dev_mode = app.config.dev_mode;
  if (app.fatal != SG_REASON_NONE) {
    /* The program could not start: the same "stopped" screen, drawn without a flow. */
    memset(&app.view, 0, sizeof app.view);
    app.view.screen = SG_SCREEN_HALT;
    app.view.reason = app.fatal;
    app.view.remaining_s = -1;
    frame.view = &app.view;
    frame.fingerprint = "";
    frame.halt_text = app.fatal_text;
    sg_ui_draw(&frame);
    if (!app.fatal_said) {
      /* The stop's sound passes the same gate as the flow's (7.8); a flow that holds no settings gives the defaults. */
      const sg_loudness loudness = sg_flow_sound(&app.flow, monotonic_ms() / 1000u);
      if (app.config.tone && loudness != SG_LOUDNESS_OFF) app.config.tone(SG_FLOW_TONE_ERROR, loudness);
    }
    app.fatal_said = 1;
    snprintf(app.drawn, sizeof app.drawn, "screen halt");
    return;
  }

  memset(&tick, 0, sizeof tick);
  tick.mono_ms = monotonic_ms();
  press_now = press_clock_ms(); /* read with it, nothing in between: a gap between the two is a suspend */
  app.press_now_ms = press_now;
  tick.now_s = tick.mono_ms / 1000u;
  /* The loudness before anything of this turn reaches the flow: a flow that stops wipes its status, and its settings
   * with it, after it raised the stop's sound under them (spec/device.md 7.8). */
  turn_loudness = sg_flow_sound(&app.flow, tick.now_s);
  tick.wall_unix = (uint64_t)time(NULL);
  tick.clock_known = clock_known();
  tick.net_up = net_up();
  (void)entropy(&jitter, sizeof jitter);
  tick.jitter = jitter;
  {
    /* When the press began: the input's clock is CLOCK_MONOTONIC, this one counts a suspend as well. A press begun
     * before a suspend cannot be placed on this clock and is not taken; the glass, which may have been dark, is new
     * to the person after one. */
    if (sg_press_clocks_turn(&app.clocks, tick.mono_ms, press_now)) sg_app_shown_anew();
    if (input && input->kind != SG_RAW_NONE && sg_press_clocks_down(&app.clocks, tick.mono_ms, press_now, input->down_ms, &tick.input_down_ms) < 0) {
      memset(&dropped, 0, sizeof dropped);
      input = &dropped;
    }
  }

  /* A request that came back. The reply and its body stay where they are until the flow has read them. */
  pthread_mutex_lock(&work.lock);
  job = work.finished;
  work.finished = SG_JOB_NONE;
  pthread_mutex_unlock(&work.lock);
  if (job != SG_JOB_NONE) {
    sg_flow_result result = {0};
    app.job_out = 0;
    result.ok = 1;
    result.enroll = job == SG_JOB_ENROLL ? &work.enroll : NULL;
    result.status = job == SG_JOB_STATUS ? &work.status : NULL;
    result.views = job == SG_JOB_VIEWS ? &work.views : NULL;
    sg_flow_done(&app.flow, job, &result, &tick);
    tell_loudness();
    if (job == SG_JOB_STATUS) tell_updater(&work.status);
    sg_wipe(work.enroll_body, sizeof work.enroll_body);
    sg_wipe(work.status_body, sizeof work.status_body);
    sg_wipe(work.views_body, sizeof work.views_body);
    sg_wipe(&work.enroll, sizeof work.enroll);
    sg_wipe(&work.status, sizeof work.status);
    sg_wipe(&work.views, sizeof work.views);
  }

  {
    int did = input && input->kind != SG_RAW_NONE;
    setup_pump(tick.mono_ms);
    setup_on = setup_has_screen(tick.mono_ms);
    if (setup_on) {
      /* The setup network has the screen and the keys. Its one item closes it; nothing else is an answer to
       * anything, and a menu that was open is not open behind it. */
      if (did && (app.setup.phase == SG_SETUP_OPEN || (app.setup.phase == SG_SETUP_CLOSED && app.setup_request != SETUP_IDLE)) &&
          (input->kind == SG_RAW_SELECT || input->kind == SG_RAW_BUTTON_LONG ||
           (input->kind == SG_RAW_TOUCH && sg_ui_menu_item_at(input->x, input->y) == 0))) {
        /* Gone from this screen at once, not when the service has got round to saying so. */
        setup_say("close");
        setup_forget();
        app.setup_request = SETUP_IDLE;
      }
      if (app.menu != MENU_CLOSED) menu_close();
      tick.input = SG_IN_NONE;
    } else if (did && sg_press_board_screen_had_it(app.setup_shown, setup_on)) {
      /* The setup screen left the glass this turn (its note ran out, its session ended): the input was on it, not on
       * the flow's screen, which the person did not see. It answers nothing. */
      tick.input = SG_IN_NONE;
    } else if (app.menu != MENU_CLOSED) {
      /* The menu has the keys. Left alone for a minute, or waiting too long for a secret, it closes itself. */
      if (did) menu_input(input, tick.mono_ms, tick.input_down_ms);
      else if (tick.mono_ms >= app.menu_until_ms) {
        if (app.menu == MENU_WAIT_SECRET) app.menu = MENU_MAIN, app.menu_until_ms = tick.mono_ms + MENU_IDLE_MS;
        else menu_close();
      }
      tick.input = SG_IN_NONE;
    } else if (did && input->kind == SG_RAW_HOLD && !sg_flow_input_began_on_shown(&app.flow, tick.input_down_ms)) {
      /* A hold that began on another screen than the flow's on the glass (a reset question a critical alert closed
       * under the finger) opens nothing over it (spec/device.md 8.1). */
      tick.input = SG_IN_NONE;
    } else if (did && input->kind == SG_RAW_HOLD) {
      app.menu = MENU_MAIN;
      app.menu_focus = SG_UI_MENU_ITEMS; /* the last item, "close": the focus starts on what changes nothing */
      app.menu_until_ms = tick.mono_ms + MENU_IDLE_MS;
      tick.input = SG_IN_NONE;
    } else if (did && (app.view_id[0] || app.status_turns)) {
      /* The views were on the glass, or the critical status they turn from: primary and secondary turn them, and are
       * nothing to the flow; one that began on another screen turns nothing (8.1). A tap is the status's (it silences
       * reminders) only while the status stands; on a hub or local view it does nothing. */
      sg_input turn = sg_press_view_input(input->kind);
      if (turn != SG_IN_NONE && sg_flow_input_began_on_shown(&app.flow, tick.input_down_ms)) view_turn = turn == SG_IN_PRIMARY ? 1 : -1;
      tick.input = turn == SG_IN_NONE && (app.status_turns || strcmp(app.view_id, SG_VIEW_STATUS_ID) == 0) ? to_flow_input(input) : SG_IN_NONE;
    } else {
      tick.input = to_flow_input(input);
    }
    app.setup_shown = setup_on;
  }
  cards_pump(tick.mono_ms);
  {
    /* The flow is told when something of this board's own stands in front of the status screen, and when it goes:
     * the setup network (asked for, open, being tried, its outcome being said) and the menu. While it stands no views
     * request starts, and the answer to one that is out is not taken. "Asked for" counts from the moment the menu's
     * item asks, a turn before the setup screen is drawn. */
    int covered = setup_on || app.setup_request != SETUP_IDLE || app.menu != MENU_CLOSED;
    if (covered != app.covered) sg_flow_cover(&app.flow, covered);
    app.covered = covered;
  }
  /* While the setup network has the screen the flow stands still: no request leaves, cable or no cable. */
  job = setup_on ? SG_JOB_NONE : sg_flow_step(&app.flow, &tick);
  tell_loudness();
  switch (job) {
    case SG_JOB_NONE: break;
    case SG_JOB_CLOCK: finish(job, clock_known(), &tick); break;
    case SG_JOB_ENROLL:
    case SG_JOB_STATUS:
    case SG_JOB_VIEWS: hand_to_worker(job); break;
    case SG_JOB_STORE_CODE: finish(job, sg_store_set(SG_STORE_CODE, sg_flow_code(&app.flow), SG_CODE_LEN) == 0, &tick); break;
    case SG_JOB_ERASE_CODE: finish(job, sg_store_erase(SG_STORE_CODE) == 0, &tick); break;
    case SG_JOB_ERASE_CONFIRMED: finish(job, sg_store_erase(SG_STORE_CONFIRMED) == 0, &tick); break;
    case SG_JOB_STORE_DEVICE_ID: finish(job, sg_store_set(SG_STORE_DEVICE_ID, sg_flow_device_id(&app.flow), 36) == 0, &tick); break;
    case SG_JOB_STORE_CONFIRMED: finish(job, sg_store_set(SG_STORE_CONFIRMED, sg_flow_device_id(&app.flow), 36) == 0, &tick); break;
    case SG_JOB_ERASE_PAIRING:
      /* A spent code an earlier erase left behind goes first, so that a restart before the new code is stored does
       * not send it again. Then the confirmation: a power cut in between leaves a pairing that is asked about again. */
      finish(job, sg_store_erase(SG_STORE_CODE) == 0 && sg_store_erase(SG_STORE_CONFIRMED) == 0 &&
                      sg_store_erase(SG_STORE_DEVICE_ID) == 0,
             &tick);
      break;
    case SG_JOB_WIPE_ALL: {
      int erased = sg_store_wipe() == 0;
      finish(job, erased, &tick);
      if (erased) {
        sg_wipe(&app.id, sizeof app.id);
        app.finished = 1;
      }
      break;
    }
  }

  sg_flow_view_get(&app.flow, &tick, &app.view);
  {
    /* The loudness in force, told to the sound backend every turn: sound turning off drops what it still holds
     * (7.8). The flow's sounds are none while sound is off: the core holds them back, and they are not made later.
     * A flow that stopped in this turn raised its sound under the settings of the turn's start: at that loudness. */
    sg_loudness loudness = sg_flow_sound(&app.flow, tick.now_s);
    tones = sg_flow_take_tones(&app.flow);
    if (app.view.screen == SG_SCREEN_HALT && !app.sound_halted) {
      /* The halt's own sound plays; with none, the sound thread keeps the loudness last told to it (an answer of this
       * very turn that turned sound off included): nothing is told. */
      if (tones) {
        loudness = turn_loudness != SG_LOUDNESS_OFF ? turn_loudness : SG_LOUDNESS_NORMAL;
        if (app.config.loudness) app.config.loudness(loudness);
      }
      app.sound_halted = 1;
    } else {
      tell_loudness();
    }
    if (tones && app.config.tone && loudness != SG_LOUDNESS_OFF) app.config.tone(tones, loudness);
  }
  note_presenting();
  /* The focus starts on the safe button of every screen, and goes back to it when the question changes: a
   * person who had moved it to "correct" for one name has not moved it for the next. */
  if (app.view.screen != app.last_screen || strcmp(app.focus_company, app.view.company ? app.view.company : "") != 0) app.focus_secondary = 0;
  app.last_screen = app.view.screen;
  snprintf(app.focus_company, sizeof app.focus_company, "%s", app.view.company ? app.view.company : "");
  frame.menu = setup_on ? setup_build() : menu_build();
  {
    /* A menu page that is new: its committing items take nothing until it is on the glass (sg_app_presented), and
     * wait from then. So is a page whose items changed under the person (menu_signature). */
    int page = setup_on ? (int)MENU_CLOSED : (int)app.menu;
    uint64_t sig = menu_signature(page);
    if (page != app.menu_drawn || sig != app.menu_sig) {
      app.menu_presenting = 1;
      app.present_gen++;
    }
    app.menu_drawn = page;
    app.menu_sig = sig;
  }
  app.status_turns = 0; /* said again by draw_views when it is so */
  if (draw_views(&tick, setup_on, frame.menu != NULL, view_turn)) return;
  frame.net_open = app.net_open;
  frame.view = &app.view;
  frame.fingerprint = app.fingerprint;
  frame.wall_unix = tick.wall_unix;
  frame.focus_secondary = app.focus_secondary;
  sg_ui_draw(&frame);
  /* Whatever comes back as views next is built anew, from the status view. */
  sg_view_forget();
  app.view_id[0] = 0;
  snprintf(app.drawn, sizeof app.drawn, "screen %s",
           frame.menu ? (setup_on ? "setup" : "menu")
           : app.view.screen == SG_SCREEN_STATUS && app.view.status && app.view.status->level == SG_LEVEL_CRITICAL ? "status-critical"
           : sg_app_screen_name());
}
