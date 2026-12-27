/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The display device without a display, for tests: the same loop, drawing into memory.
 *   sg-display-headless --state DIR --hub https://host[:port] [--ca FILE] [--cards SOCKET] [--views LINE]
 *                       [--update-hint FILE] [--lang en] [--size WxH] [--shots DIR]
 * `--views` is the value of the configuration's `views` line (spec/device.md, section 10.5).
 * Inputs are lines on standard input, one acted on per turn: focus, select, tap, hold, touch X Y, short, long,
 * swipe left (a finger drawn from right to left), swipe right, quit; "select-begun MS" and "long-begun MS", that
 * input begun MS milliseconds ago; "stall" and "present" (below).
 * The end of the input is not the end of the program: it runs until "quit" or a signal.
 * Standard output, when what a turn drew is not what the turn before drew: "view <id>" when it drew that view
 * ("status" or a card's id), "screen <name>" when it drew another screen (the screen's name, "status-critical" for
 * the status screen of a critical level, "menu", "setup"). Also "frame <n>" for every change of what is on the
 * glass (a countdown, a flashing frame, a moving view) and with --shots one PPM image per frame, "tone <bits>" (with " low" or " high" after it at those loudnesses),
 * "erased".
 * Standard error: what the program and LVGL say; a line LVGL said at error level starts with "lvgl-error ", and the
 * tests fail on it.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "ui.h"

static uint32_t tick_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
}

static void tone(unsigned tones, sg_loudness loudness) {
  /* "tone <bits>" at the board's own loudness, with " low" or " high" after it otherwise. */
  printf("tone %u%s\n", tones, loudness == SG_LOUDNESS_LOW ? " low" : loudness == SG_LOUDNESS_HIGH ? " high" : "");
  fflush(stdout);
}

/* A sum of the frame: two equal sums are two equal screens. */
static uint64_t frame_sum(const uint8_t *rgb, size_t len) {
  uint64_t h = 1469598103934665603ull;
  size_t i;
  for (i = 0; i < len; i++) h = (h ^ rgb[i]) * 1099511628211ull;
  return h;
}

/* The clock of press times (CLOCK_MONOTONIC, as the app reads it). */
static uint64_t press_clock_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int main(int argc, char **argv) {
  sg_app_config config;
  const char *shots = NULL;
  int w = 800, h = 480, i, frames = 0;
  size_t used = 0;
  int skipping = 0, input_open = 1;
  char drawn[64] = "";
  uint8_t *rgb;
  lv_display_t *disp;
  uint64_t last = 0;
  char line[128];

  memset(&config, 0, sizeof config);
  config.dev_mode = 1;
  config.create_state_dir = 1; /* a test tool: it may make its own directory */
  config.tone = tone;
  for (i = 1; i + 1 < argc; i += 2) {
    /* An argument too long for its place is refused, never cut: a cut address is another address. */
    if (strlen(argv[i + 1]) >= 120) { fprintf(stderr, "%s: the value of %s is too long\n", argv[0], argv[i]); return 2; }
    if (strcmp(argv[i], "--state") == 0) snprintf(config.state_dir, sizeof config.state_dir, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--hub") == 0) snprintf(config.hub.origin, sizeof config.hub.origin, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--ca") == 0) snprintf(config.hub.ca_file, sizeof config.hub.ca_file, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--cards") == 0) {
      if (strlen(argv[i + 1]) >= sizeof config.cards_socket) { fprintf(stderr, "%s: the value of --cards is too long\n", argv[0]); return 2; }
      memcpy(config.cards_socket, argv[i + 1], strlen(argv[i + 1]) + 1);
    }
    else if (strcmp(argv[i], "--setup") == 0) {
      if (strlen(argv[i + 1]) >= sizeof config.setup_socket) { fprintf(stderr, "%s: the value of --setup is too long\n", argv[0]); return 2; }
      memcpy(config.setup_socket, argv[i + 1], strlen(argv[i + 1]) + 1);
    }
    else if (strcmp(argv[i], "--views") == 0) {
      snprintf(config.views, sizeof config.views, "%s", argv[i + 1]);
      config.have_views = 1;
    }
    else if (strcmp(argv[i], "--update-hint") == 0) {
      if (strlen(argv[i + 1]) >= sizeof config.update_hint) { fprintf(stderr, "%s: the value of --update-hint is too long\n", argv[0]); return 2; }
      memcpy(config.update_hint, argv[i + 1], strlen(argv[i + 1]) + 1);
    }
    else if (strcmp(argv[i], "--lang") == 0) config.lang = strcmp(argv[i + 1], "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
    else if (strcmp(argv[i], "--size") == 0) { if (sscanf(argv[i + 1], "%5dx%5d", &w, &h) != 2) w = h = 0; } /* at most five digits a side: no overflow before the bounds check */
    else if (strcmp(argv[i], "--shots") == 0) shots = argv[i + 1];
    else i = argc; /* an option this program does not know: refused below, never skipped */
  }
  /* An option left without its value (a last "--ca" names no file) is refused: running on another trust, or other
   * settings, than the ones asked for would be worse than not running. */
  if (i != argc || !config.state_dir[0] || !config.hub.origin[0] || w < 320 || h < 240 || w > SG_UI_SIDE_MAX || h > SG_UI_SIDE_MAX) {
    fprintf(stderr, "usage: %s --state DIR --hub https://host[:port] [--ca FILE] [--cards SOCKET] [--views LINE] [--update-hint FILE] [--lang en] [--size WxH] [--shots DIR]\n", argv[0]);
    return 2;
  }
  rgb = calloc((size_t)w * (size_t)h, 3);
  if (!rgb || sg_hub_global_init() != 0) return 2;
  lv_init();
  lv_tick_set_cb(tick_ms);
  disp = sg_backend_headless(w, h, rgb);
  if (!disp || sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) return 2;
  fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);

  sg_app_start(&config);
  int stalled = 0, ago = 0;
  while (!sg_app_finished()) {
    sg_raw_input input = {SG_RAW_NONE, 0, 0, 0, 0};
    ssize_t n = input_open ? read(STDIN_FILENO, line + used, sizeof line - 1 - used) : -1;
    char *end;
    uint64_t sum;
    if (n == 0) input_open = 0;
    if (n > 0) used += (size_t)n;
    line[used] = 0;
    end = strchr(line, '\n');
    /* A line longer than any command is dropped whole, up to and including its end: its tail is not a command. */
    if (!end && used == sizeof line - 1) {
      used = 0;
      skipping = 1;
    }
    if (end && skipping) {
      used -= (size_t)(end + 1 - line);
      memmove(line, end + 1, used);
      line[used] = 0;
      skipping = 0;
      end = strchr(line, '\n');
    }
    if (end) {
      *end = 0;
      if (strcmp(line, "focus") == 0) input.kind = SG_RAW_FOCUS_NEXT;
      else if (strcmp(line, "select") == 0) input.kind = SG_RAW_SELECT;
      else if (strcmp(line, "tap") == 0) input.kind = SG_RAW_TAP;
      else if (strcmp(line, "hold") == 0) input.kind = SG_RAW_HOLD;
      else if (strcmp(line, "short") == 0) input.kind = SG_RAW_BUTTON_SHORT;
      else if (strcmp(line, "long") == 0) input.kind = SG_RAW_BUTTON_LONG;
      else if (strcmp(line, "swipe left") == 0) input.kind = SG_RAW_SWIPE_NEXT;
      else if (strcmp(line, "swipe right") == 0) input.kind = SG_RAW_SWIPE_PREV;
      else if (sscanf(line, "touch %d %d", &input.x, &input.y) == 2) input.kind = SG_RAW_TOUCH;
      /* Enter, or the long press, that began `ago` ms before now (a key held, or queued while the loop waited). */
      else if (sscanf(line, "select-begun %d", &ago) == 1 && ago >= 0) input.kind = SG_RAW_SELECT, input.down_ms = press_clock_ms() - (uint64_t)ago;
      else if (sscanf(line, "long-begun %d", &ago) == 1 && ago >= 0) input.kind = SG_RAW_BUTTON_LONG, input.down_ms = press_clock_ms() - (uint64_t)ago;
      else if (strcmp(line, "quit") == 0) return 0;
      /* A test's stand-in for a page flip that does not come (DRM): what is drawn is not taken as on the glass until
       * "present". */
      else if (strcmp(line, "stall") == 0) stalled = 1;
      else if (strcmp(line, "present") == 0) stalled = 0;
      used -= (size_t)(end + 1 - line);
      memmove(line, end + 1, used);
    }
    sg_app_turn(&input);
    lv_timer_handler();
    lv_refr_now(disp);
    if (!stalled) sg_app_presented();
    if (strcmp(drawn, sg_app_drawn()) != 0) {
      snprintf(drawn, sizeof drawn, "%s", sg_app_drawn());
      printf("%s\n", drawn);
      fflush(stdout);
    }
    sum = frame_sum(rgb, (size_t)(w * h) * 3u);
    if (sum != last) {
      char where[64] = "";
      last = sum;
      frames++;
      printf("frame %d%s%s\n", frames, sg_ui_overflowing(where, sizeof where) ? " DOES-NOT-FIT " : "", where);
      fflush(stdout);
      if (shots) {
        char path[512];
        FILE *f;
        snprintf(path, sizeof path, "%s/%04d.ppm", shots, frames);
        f = fopen(path, "wb");
        if (f) {
          fprintf(f, "P6\n%d %d\n255\n", w, h);
          fwrite(rgb, 3, (size_t)(w * h), f);
          fclose(f);
        }
      }
    }
    usleep(33000);
  }
  printf("erased\n");
  return 0;
}
