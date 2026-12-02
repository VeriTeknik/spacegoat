/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The display device without a display, for tests: the same loop, drawing into memory.
 *   sg-display-headless --state DIR --hub https://host[:port] [--ca FILE] [--lang en] [--size WxH] [--shots DIR]
 * Inputs are lines on standard input: focus, select, tap, hold, touch X Y, short, long, quit.
 * Every change of screen is one line on standard output ("screen <n> <name>"), and with --shots one PPM image.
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

static void tone(unsigned tones) {
  printf("tone %u\n", tones);
  fflush(stdout);
}

static void *read_file(const char *path, size_t *len) {
  FILE *f = fopen(path, "rb");
  long n;
  void *data;
  if (!f) return NULL;
  fseek(f, 0, SEEK_END);
  n = ftell(f);
  rewind(f);
  data = malloc((size_t)n);
  if (data && fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); data = NULL; }
  fclose(f);
  *len = (size_t)n;
  return data;
}

/* A sum of the frame: two equal sums are two equal screens. */
static uint64_t frame_sum(const uint8_t *rgb, size_t len) {
  uint64_t h = 1469598103934665603ull;
  size_t i;
  for (i = 0; i < len; i++) h = (h ^ rgb[i]) * 1099511628211ull;
  return h;
}

int main(int argc, char **argv) {
  sg_app_config config;
  const char *shots = NULL;
  int w = 800, h = 480, i, frames = 0;
  size_t ttf_len = 0, used = 0;
  void *ttf;
  uint8_t *rgb;
  lv_display_t *disp;
  uint64_t last = 0;
  char line[128];

  memset(&config, 0, sizeof config);
  config.dev_mode = 1;
  config.tone = tone;
  for (i = 1; i + 1 < argc; i += 2) {
    if (strcmp(argv[i], "--state") == 0) snprintf(config.state_dir, sizeof config.state_dir, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--hub") == 0) snprintf(config.hub.origin, sizeof config.hub.origin, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--ca") == 0) snprintf(config.hub.ca_file, sizeof config.hub.ca_file, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--lang") == 0) config.lang = strcmp(argv[i + 1], "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
    else if (strcmp(argv[i], "--size") == 0) sscanf(argv[i + 1], "%dx%d", &w, &h);
    else if (strcmp(argv[i], "--shots") == 0) shots = argv[i + 1];
  }
  if (!config.state_dir[0] || !config.hub.origin[0] || w < 320 || h < 240) {
    fprintf(stderr, "usage: %s --state DIR --hub https://host[:port] [--ca FILE] [--lang en] [--size WxH] [--shots DIR]\n", argv[0]);
    return 2;
  }
  ttf = read_file(SG_FONT_PATH, &ttf_len);
  rgb = calloc((size_t)(w * h), 3);
  if (!ttf || !rgb || sg_hub_global_init() != 0) return 2;
  lv_init();
  lv_tick_set_cb(tick_ms);
  disp = sg_backend_headless(w, h, rgb);
  if (!disp || sg_ui_create(disp, ttf, ttf_len) != 0) return 2;
  fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);

  sg_app_start(&config);
  while (!sg_app_finished()) {
    sg_raw_input input = {SG_RAW_NONE, 0, 0};
    ssize_t n = read(STDIN_FILENO, line + used, sizeof line - 1 - used);
    char *end;
    uint64_t sum;
    if (n > 0) used += (size_t)n;
    line[used] = 0;
    end = strchr(line, '\n');
    if (end) {
      *end = 0;
      if (strcmp(line, "focus") == 0) input.kind = SG_RAW_FOCUS_NEXT;
      else if (strcmp(line, "select") == 0) input.kind = SG_RAW_SELECT;
      else if (strcmp(line, "tap") == 0) input.kind = SG_RAW_TAP;
      else if (strcmp(line, "hold") == 0) input.kind = SG_RAW_HOLD;
      else if (strcmp(line, "short") == 0) input.kind = SG_RAW_BUTTON_SHORT;
      else if (strcmp(line, "long") == 0) input.kind = SG_RAW_BUTTON_LONG;
      else if (sscanf(line, "touch %d %d", &input.x, &input.y) == 2) input.kind = SG_RAW_TOUCH;
      else if (strcmp(line, "quit") == 0) return 0;
      used -= (size_t)(end + 1 - line);
      memmove(line, end + 1, used);
    }
    sg_app_turn(&input);
    lv_timer_handler();
    lv_refr_now(disp);
    sum = frame_sum(rgb, (size_t)(w * h) * 3u);
    if (sum != last) {
      char where[64] = "";
      last = sum;
      frames++;
      printf("screen %d%s%s\n", frames, sg_ui_overflowing(where, sizeof where) ? " DOES-NOT-FIT " : "", where);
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
