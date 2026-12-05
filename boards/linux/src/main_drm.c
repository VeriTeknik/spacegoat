/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The display device on a real screen (Linux, DRM/KMS), as a service:
 *   sg-display [/etc/spacegoat/display.conf]
 * The configuration file: `hub = https://host[:port]`, and optionally `lang = tr|en`, `sound = <ALSA device>`,
 * `button = <input device name>`, `touch = <input device name>`, `touch_range = <four numbers>` and
 * `views = <id>[:seconds] ...`. It must be a plain file that only root can write.
 * The state directory is $STATE_DIRECTORY (the service manager makes it), or /var/lib/spacegoat-display.
 * The program opens no listening socket, sets no clock and configures no network.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/kd.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "input_evdev.h"
#include "press.h"
#include "tone_alsa.h"
#include "ui.h"

static volatile sig_atomic_t stopping;
static int tty_fd = -1;
static char button_name[96], touch_name[96];
static int32_t touch_range[4];
static int have_touch_range;
/* When the loop last finished a turn, and whether the watcher blanked the screen since. */
static volatile uint32_t turned_ms;
static volatile sig_atomic_t blanked;
#define STALLED_MS 3000u

static void on_signal(int sig) {
  (void)sig;
  stopping = 1;
}

static uint32_t tick_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static void log_to_stderr(lv_log_level_t level, const char *text) {
  (void)level;
  fputs(text, stderr);
}

/* "I am alive", to the service manager, which restarts a program that stops saying so: a loop that hangs must
 * not leave an old status on the screen. Without a service manager this does nothing. */
static void notify(const char *state) {
  const char *path = getenv("NOTIFY_SOCKET");
  struct sockaddr_un addr;
  int fd;
  if (!path || (path[0] != '/' && path[0] != '@') || strlen(path) >= sizeof addr.sun_path) return;
  fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return;
  memset(&addr, 0, sizeof addr);
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, path, strlen(path));
  if (path[0] == '@') addr.sun_path[0] = 0;
  (void)sendto(fd, state, strlen(state), MSG_NOSIGNAL, (const struct sockaddr *)&addr, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(path)));
  close(fd);
}

/* The console under the screen stops drawing its text and its cursor over it, and gets them back at the end. */
static void console_graphics(int on) {
  /* Under the service the console is this program's own terminal (file 0); by hand it may be /dev/tty1. */
  if (tty_fd < 0) tty_fd = isatty(0) ? 0 : open("/dev/tty1", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (tty_fd < 0 || ioctl(tty_fd, KDSETMODE, on ? KD_GRAPHICS : KD_TEXT) != 0) {
    if (on) fprintf(stderr, "sg: the console under the screen could not be put aside; its text may show through\n");
  }
}

/*
 * A second pair of eyes on the loop. If the loop stops turning (a fault this program has not met yet), what it last
 * drew must not stand: after three seconds the screen is made black from here. The service manager's own watchdog
 * then restarts the program. A program stopped from outside (SIGSTOP) stops this thread too; there only the service
 * manager's watchdog helps.
 */
static void *watcher(void *arg) {
  (void)arg;
  for (;;) {
    usleep(500000);
    if (turned_ms && tick_ms() - turned_ms > STALLED_MS && !blanked) {
      sg_backend_drm_blank();
      blanked = 1;
    }
  }
  return NULL;
}

static char *trim(char *s) {
  char *end;
  while (*s == ' ' || *s == '\t') s++;
  end = s + strlen(s);
  while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) *--end = 0;
  return s;
}

/* 0 when the file was read and holds a hub address that fits; what is wrong is said on the screen, not here. */
/* What a configuration file said, kept apart until the whole file was read: a file that is refused changes
 * nothing, not its hub and not its sound. */
typedef struct {
  sg_hub_config hub;
  sg_lang lang;
  char sound[64], button[96], touch[96];
  int32_t touch_range[4];
  int have_touch_range;
  char views[SG_ROTATION_LINE_MAX + 1]; /* as written; the loop reads it, and says so once when it cannot */
  int have_views;
} settings;

/* `line` starts with `key`, as a key: only spaces or tabs, then `=`, after it. */
static int is_key(const char *line, const char *key) {
  size_t n = strlen(key);
  while (*line == ' ' || *line == '\t') line++;
  if (strncmp(line, key, n) != 0) return 0;
  for (line += n; *line == ' ' || *line == '\t'; line++) {}
  return *line == '=';
}

static int read_config(const char *path, settings *config) {
  /* Not followed if it is a link, not waited for if it is a pipe, and not believed if anyone but root could have
   * written it: this file says which server the device trusts. */
  int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  struct stat st;
  FILE *f;
  /* Room for the longest views line the core reads, its key and the spaces around it. */
  char line[1024];
  int have_hub = 0, skipping = 0;
  if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) != 0 || st.st_size > 4096) {
    fprintf(stderr, "sg: %s must be a small plain file owned by root that no one else can write\n", path);
    if (fd >= 0) close(fd);
    return -1;
  }
  f = fdopen(fd, "r");
  if (!f) {
    close(fd);
    return -1;
  }
  while (fgets(line, sizeof line, f)) {
    char *eq, *key, *value;
    /* A line longer than the buffer is dropped whole: its tail is not a line of its own. */
    int whole = strchr(line, '\n') != NULL || feof(f);
    if (skipping || !whole) {
      /* A views line too long to be read is still a views line that the device does not read: it is said. */
      if (!skipping && is_key(line, "views")) {
        config->views[0] = 0;
        config->have_views = 1;
      }
      skipping = !whole;
      continue;
    }
    eq = strchr(line, '=');
    if (!eq || trim(line)[0] == '#') continue;
    *eq = 0;
    key = trim(line);
    value = trim(eq + 1);
    if (strcmp(key, "hub") == 0) {
      /* An address too long for its place is refused, never cut: a cut address is another address. */
      if (strlen(value) >= sizeof config->hub.origin) { fclose(f); return -1; }
      snprintf(config->hub.origin, sizeof config->hub.origin, "%s", value);
      have_hub = 1;
    } else if (strcmp(key, "lang") == 0) {
      if (strcasecmp(value, "en") == 0) config->lang = SG_LANG_EN;
      else if (strcasecmp(value, "tr") == 0) config->lang = SG_LANG_TR;
      else fprintf(stderr, "sg: lang must be tr or en; tr is used\n");
    } else if (strcmp(key, "sound") == 0) {
      if (strlen(value) >= sizeof config->sound) { fclose(f); return -1; }
      memcpy(config->sound, value, strlen(value) + 1);
    } else if (strcmp(key, "button") == 0) {
      if (strlen(value) >= sizeof config->button) { fclose(f); return -1; }
      memcpy(config->button, value, strlen(value) + 1);
    } else if (strcmp(key, "touch") == 0) {
      if (strlen(value) >= sizeof config->touch) { fclose(f); return -1; }
      memcpy(config->touch, value, strlen(value) + 1);
    } else if (strcmp(key, "views") == 0) {
      /* Never cut: a cut line is another line. One that is too long is kept empty, which the loop refuses and says. */
      config->have_views = 1;
      if (strlen(value) > SG_ROTATION_LINE_MAX) config->views[0] = 0;
      else memcpy(config->views, value, strlen(value) + 1);
    } else if (strcmp(key, "touch_range") == 0) {
      /* A range that is not four numbers is not half used: the panel's own range stands, and it is said. */
      config->have_touch_range = sg_touch_range_parse(value, config->touch_range) == 0;
      if (!config->have_touch_range) fprintf(stderr, "sg: touch_range must be four numbers (left right top bottom); it is not used\n");
    }
  }
  fclose(f);
  return have_hub ? 0 : -1;
}

int main(int argc, char **argv) {
  sg_app_config config;
  const char *conf = argc > 1 ? argv[1] : "/etc/spacegoat/display.conf", *state = getenv("STATE_DIRECTORY");
  struct sigaction sa;
  lv_display_t *disp;
  uint32_t last_alive = 0;
  pthread_t watch;

  /* No core file, ever: it would hold the device key and the company's status. */
  prctl(PR_SET_DUMPABLE, 0);

  memset(&config, 0, sizeof config);
  config.tone = sg_tone_play;
  /* A missing or wrong configuration leaves the address empty: the program still starts, and says so on its
   * screen, where the person who set it up is looking. */
  {
    settings read;
    memset(&read, 0, sizeof read);
    if (read_config(conf, &read) == 0) {
      config.hub = read.hub;
      config.lang = read.lang;
      if (read.sound[0]) sg_tone_device(read.sound);
      memcpy(button_name, read.button, sizeof button_name);
      memcpy(touch_name, read.touch, sizeof touch_name);
      memcpy(touch_range, read.touch_range, sizeof touch_range);
      have_touch_range = read.have_touch_range;
      memcpy(config.views, read.views, sizeof config.views);
      config.have_views = read.have_views;
    }
  }
  if (!state || !state[0] || strchr(state, ':')) state = "/var/lib/spacegoat-display";
  if (strlen(state) >= sizeof config.state_dir) return 2;
  snprintf(config.state_dir, sizeof config.state_dir, "%s", state);
  /* Where the card service of this machine hands cards over, if there is one. The display connects; it does not
   * listen. */
  snprintf(config.cards_socket, sizeof config.cards_socket, "%s", "/run/spacegoat/display.sock");
  snprintf(config.setup_socket, sizeof config.setup_socket, "%s", "/run/spacegoat-setup/display.sock");

  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  if (sg_hub_global_init() != 0) return 2;
  lv_init();
  lv_log_register_print_cb(log_to_stderr);
  lv_tick_set_cb(tick_ms);
  disp = sg_backend_drm();
  if (!disp) {
    fprintf(stderr, "sg: no display could be opened (is another program using it?)\n");
    return 3;
  }
  if (lv_display_get_horizontal_resolution(disp) < 320 || lv_display_get_vertical_resolution(disp) < 240) {
    fprintf(stderr, "sg: the display is smaller than 320x240\n");
    sg_backend_drm_close();
    return 3;
  }
  console_graphics(1);
  if (sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
    sg_backend_drm_close();
    console_graphics(0);
    return 3;
  }
  sg_input_open(lv_display_get_horizontal_resolution(disp), lv_display_get_vertical_resolution(disp), button_name[0] ? button_name : NULL,
                touch_name[0] ? touch_name : NULL, have_touch_range ? touch_range : NULL);
  turned_ms = tick_ms();
  if (pthread_create(&watch, NULL, watcher, NULL) == 0) pthread_detach(watch);
  sg_app_start(&config);
  notify("READY=1");

  while (!stopping && !sg_app_finished()) {
    sg_raw_input input = sg_input_poll();
    uint32_t now;
    if (blanked) {
      /* The watcher made the screen black while this loop stood still: whatever is true now is drawn anew. */
      blanked = 0;
      sg_ui_forget();
    }
    sg_app_turn(&input);
    lv_timer_handler();
    /* Painted before the next input is read: an input is an answer to what is on the glass. */
    lv_refr_now(disp);
    now = tick_ms();
    turned_ms = now ? now : 1;
    if (now - last_alive >= 2000u) {
      notify("WATCHDOG=1");
      last_alive = now;
    }
    usleep(33000);
  }

  /* Nothing of the company stays on the glass after the program. */
  sg_backend_drm_close();
  console_graphics(0);
  if (sg_app_finished()) fprintf(stderr, "sg: the device was erased; it starts again as a new device\n");
  return 0;
}
