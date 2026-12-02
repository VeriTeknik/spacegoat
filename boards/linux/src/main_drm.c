/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The display device on a real screen (Linux, DRM/KMS), as a service:
 *   sg-display [/etc/spacegoat/display.conf]
 * The configuration file has two lines, `hub = https://host[:port]` and optionally `lang = tr|en`.
 * The state directory is $STATE_DIRECTORY (the service manager makes it), or /var/lib/spacegoat-display.
 * The program opens no listening socket, sets no clock and configures no network.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/kd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "input_evdev.h"
#include "tone_alsa.h"
#include "ui.h"

static volatile sig_atomic_t stopping;
static int tty_fd = -1;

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
  if (tty_fd < 0) tty_fd = open("/dev/tty1", O_RDWR | O_CLOEXEC | O_NOCTTY);
  if (tty_fd < 0) return;
  (void)ioctl(tty_fd, KDSETMODE, on ? KD_GRAPHICS : KD_TEXT);
}

static char *trim(char *s) {
  char *end;
  while (*s == ' ' || *s == '\t') s++;
  end = s + strlen(s);
  while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) *--end = 0;
  return s;
}

/* 0 when the file was read and holds a hub address that fits; what is wrong is said on the screen, not here. */
static int read_config(const char *path, sg_app_config *config) {
  FILE *f = fopen(path, "r");
  char line[512];
  int have_hub = 0;
  if (!f) {
    fprintf(stderr, "sg: cannot read %s\n", path);
    return -1;
  }
  while (fgets(line, sizeof line, f)) {
    char *eq = strchr(line, '='), *key, *value;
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
      config->lang = strcmp(value, "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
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
  char *card;
  uint32_t last_alive = 0;

  memset(&config, 0, sizeof config);
  config.tone = sg_tone_play;
  /* A missing or wrong configuration leaves the address empty: the program still starts, and says so on its
   * screen, where the person who set it up is looking. */
  (void)read_config(conf, &config);
  if (!state || !state[0] || strchr(state, ':')) state = "/var/lib/spacegoat-display";
  if (strlen(state) >= sizeof config.state_dir) return 2;
  snprintf(config.state_dir, sizeof config.state_dir, "%s", state);

  memset(&sa, 0, sizeof sa);
  sa.sa_handler = on_signal;
  sigaction(SIGTERM, &sa, NULL);
  sigaction(SIGINT, &sa, NULL);
  signal(SIGPIPE, SIG_IGN);

  if (sg_hub_global_init() != 0) return 2;
  lv_init();
  lv_log_register_print_cb(log_to_stderr);
  lv_tick_set_cb(tick_ms);
  card = lv_linux_drm_find_device_path();
  disp = lv_linux_drm_create();
  if (!card || !disp || lv_linux_drm_set_file(disp, card, -1) != LV_RESULT_OK) {
    fprintf(stderr, "sg: no display could be opened (is another program using it?)\n");
    return 3;
  }
  fprintf(stderr, "sg: display %s, %dx%d\n", card, (int)lv_display_get_horizontal_resolution(disp), (int)lv_display_get_vertical_resolution(disp));
  if (lv_display_get_horizontal_resolution(disp) < 320 || lv_display_get_vertical_resolution(disp) < 240) {
    fprintf(stderr, "sg: the display is smaller than 320x240\n");
    return 3;
  }
  console_graphics(1);
  if (sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
    console_graphics(0);
    return 3;
  }
  sg_input_open(lv_display_get_horizontal_resolution(disp), lv_display_get_vertical_resolution(disp));
  sg_app_start(&config);
  notify("READY=1");

  while (!stopping && !sg_app_finished()) {
    sg_raw_input input = sg_input_poll();
    uint32_t now;
    sg_app_turn(&input);
    lv_timer_handler();
    /* Painted before the next input is read: an input is an answer to what is on the glass. */
    lv_refr_now(disp);
    now = tick_ms();
    if (now - last_alive >= 2000u) {
      notify("WATCHDOG=1");
      last_alive = now;
    }
    usleep(33000);
  }

  /* Nothing of the company stays on the glass after the program. */
  lv_obj_clean(lv_display_get_screen_active(disp));
  lv_refr_now(disp);
  console_graphics(0);
  if (sg_app_finished()) fprintf(stderr, "sg: the device was erased; it starts again as a new device\n");
  return 0;
}
