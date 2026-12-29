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
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "config.h"
#include "input_evdev.h"
#include "press.h"
#include "tone_alsa.h"
#include "ui.h"

static volatile sig_atomic_t stopping;
static int tty_fd = -1;
static char button_name[96], touch_name[96];
static int32_t touch_range[4];
static int have_touch_range;
/* When the loop last finished a turn, and whether the watcher blanked the screen since. Read and written by both
 * threads: atomics, so that neither reads a value the other is halfway through writing. */
static atomic_uint_least32_t turned_ms;
static atomic_int blanked;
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
    uint32_t turned = atomic_load(&turned_ms);
    if (turned && tick_ms() - turned > STALLED_MS && !atomic_load(&blanked)) {
      sg_backend_drm_blank();
      atomic_store(&blanked, 1);
    }
  }
  return NULL;
}

/* What a configuration file said (config.c), kept apart until the whole file was read: a file that is refused
 * changes nothing, not its hub and not its sound. 0 when the file was read and holds a hub address that fits; what
 * is wrong is said on the screen, not here. */
static int read_config(const char *path, sg_settings *config) {
  /* Not followed if it is a link, not waited for if it is a pipe, and not believed if anyone but root could have
   * written it: this file says which server the device trusts. */
  int fd = open(path, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  struct stat st;
  char text[SG_CONFIG_MAX + 1];
  size_t got = 0;
  if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) != 0 || st.st_size > SG_CONFIG_MAX) {
    fprintf(stderr, "sg: %s must be a small plain file owned by root that no one else can write\n", path);
    if (fd >= 0) close(fd);
    return -1;
  }
  /* One byte more than a file may have: a file that grew after it was looked at is refused, not cut. */
  while (got < sizeof text) {
    ssize_t n = read(fd, text + got, sizeof text - got);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0) {
      close(fd);
      return -1;
    }
    if (n == 0) break;
    got += (size_t)n;
  }
  close(fd);
  return sg_config_parse(text, got, config);
}

int main(int argc, char **argv) {
  sg_app_config config;
  const char *conf = argc > 1 ? argv[1] : "/etc/spacegoat/display.conf", *state = getenv("STATE_DIRECTORY");
  struct sigaction sa;
  lv_display_t *disp;
  uint32_t last_alive = 0;
  char drawn[512] = ""; /* holds a whole sg_app_screen_key */
  pthread_t watch;

  /* No core file, ever: it would hold the device key and the company's status. */
  prctl(PR_SET_DUMPABLE, 0);

  memset(&config, 0, sizeof config);
  config.tone = sg_tone_play;
  config.loudness = sg_tone_loudness;
  /* A missing or wrong configuration leaves the address empty: the program still starts, and says so on its
   * screen, where the person who set it up is looking. */
  {
    sg_settings read;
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
  /* The update hint for sg-update (deploy/spacegoat-update.path watches it). Its directory is the display unit's own. */
  snprintf(config.update_hint, sizeof config.update_hint, "%s", "/run/spacegoat-hint/counter");

  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  if (sg_hub_global_init() != 0) return 2;
  lv_init();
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
  atomic_store(&turned_ms, tick_ms());
  if (pthread_create(&watch, NULL, watcher, NULL) == 0) pthread_detach(watch);
  sg_app_start(&config);
  notify("READY=1");

  uint32_t present_gen = sg_app_present_gen();
  uint64_t present_want = sg_backend_drm_next_frame();
  while (!stopping && !sg_app_finished()) {
    sg_raw_input input = sg_input_poll();
    uint32_t now;
    int unblanked = atomic_exchange(&blanked, 0);
    if (unblanked) {
      /* The watcher made the screen black while this loop stood still: whatever is true now is drawn anew. What was
       * pressed meanwhile was pressed on a black screen and answers nothing, the reset question above all: the input
       * of this turn is dropped here, and the rest once the new frame is on the glass (below). */
      input.kind = SG_RAW_NONE;
      sg_ui_forget();
      sg_backend_drm_redrawn();
      /* The screen and a menu page are new to the person again, from the frame drawn below. */
      sg_app_shown_anew();
    }
    /* A page flip given up on (backend_drm.c) that came after all: what the person saw may not be what was counted as
     * presented. Read on every turn, also while nothing waits to be presented: the screen is new again (its guard
     * starts again once it is back on the glass, and its committing buttons wait until then) and is drawn again. */
    /* A flip out too long is given up on here too, not only while a new screen waits: a moved focus, or a frame of a
     * screen that stands, is drawn again and copied (and presented, should it be waited for). */
    {
      const int drm = sg_backend_drm_tend();
      if (drm & SG_DRM_LATE_FLIP) sg_app_shown_anew();
      if (drm) lv_obj_invalidate(lv_screen_active());
    }
    sg_app_turn(&input);
    /* A screen or menu page new since the last turn: presented once the first frame drawn for it, or a later one, is
     * on the glass (spec/device.md 8.1). LVGL draws from here on (lv_timer_handler may already). */
    if (sg_app_present_gen() != present_gen) {
      present_gen = sg_app_present_gen();
      present_want = sg_backend_drm_next_frame();
    }
    lv_timer_handler();
    /* Painted before the next input is read: an input is an answer to what is on the glass. */
    lv_refr_now(disp);
    /* A new screen on the screen, not only asked for: the guard of a committing button counts from here
     * (spec/device.md 8.1), and the whole screen drawn again after a blank. Other frames are not waited for. */
    if (sg_app_presenting()) {
      /* Known by the serial of the frame on the glass, not by whether this wait ended in time: a late flip seen in the
       * next turn's waits presents it as well. Not yet: its committing buttons stay refused. Nothing out that would
       * show it (a flip of an older frame, or a copy made while one was out): the screen is drawn again. */
      const int p = sg_backend_drm_presented(present_want);
      if (p > 0) sg_app_presented();
      else if (p < 0) lv_obj_invalidate(lv_screen_active());
    }
    if (unblanked) sg_input_blanked();
    /* A different screen is on the glass now: what was pressed before it was an answer to the one that went. */
    if (strcmp(sg_app_screen_key(), drawn) != 0) {
      snprintf(drawn, sizeof drawn, "%s", sg_app_screen_key());
      sg_input_shown();
    }
    now = tick_ms();
    atomic_store(&turned_ms, now ? now : 1);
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
