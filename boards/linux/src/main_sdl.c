/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The display device in a window, for development on a desktop:
 *   sg-display-sdl --state DIR --hub https://host[:port] [--ca FILE] [--lang en] [--size 800x480]
 * Keys: arrows or Tab move the focus, Enter chooses, Space is a tap, R stands for the five-second hold.
 */
#include <SDL2/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "ui.h"

static sg_raw_input pending;

static void on_key(lv_event_t *e) {
  uint32_t key = lv_event_get_key(e);
  if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT || key == LV_KEY_NEXT || key == LV_KEY_PREV) pending.kind = SG_RAW_FOCUS_NEXT;
  else if (key == LV_KEY_ENTER) pending.kind = SG_RAW_SELECT;
  else if (key == ' ') pending.kind = SG_RAW_TAP;
  else if (key == 'r' || key == 'R') pending.kind = SG_RAW_HOLD;
}

static void on_click(lv_event_t *e) {
  lv_point_t p;
  lv_indev_t *indev = lv_event_get_indev(e);
  if (!indev) return;
  lv_indev_get_point(indev, &p);
  pending.kind = SG_RAW_TOUCH;
  pending.x = p.x;
  pending.y = p.y;
}

static void tone(unsigned tones) { fprintf(stderr, "sg: tone bits %u\n", tones); }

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

int main(int argc, char **argv) {
  sg_app_config config;
  int w = 800, h = 480, i;
  size_t ttf_len = 0;
  void *ttf;
  lv_display_t *disp;
  lv_indev_t *keyboard;
  lv_group_t *group;
  lv_obj_t *catcher;

  memset(&config, 0, sizeof config);
  config.dev_mode = 1;
  config.tone = tone;
  for (i = 1; i + 1 < argc; i += 2) {
    if (strcmp(argv[i], "--state") == 0) snprintf(config.state_dir, sizeof config.state_dir, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--hub") == 0) snprintf(config.hub.origin, sizeof config.hub.origin, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--ca") == 0) snprintf(config.hub.ca_file, sizeof config.hub.ca_file, "%s", argv[i + 1]);
    else if (strcmp(argv[i], "--lang") == 0) config.lang = strcmp(argv[i + 1], "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
    else if (strcmp(argv[i], "--size") == 0) sscanf(argv[i + 1], "%dx%d", &w, &h);
  }
  if (!config.state_dir[0] || !config.hub.origin[0] || w < 320 || h < 240) {
    fprintf(stderr, "usage: %s --state DIR --hub https://host[:port] [--ca FILE] [--lang en] [--size WxH]\n", argv[0]);
    return 2;
  }
  ttf = read_file(SG_FONT_PATH, &ttf_len);
  if (!ttf || sg_hub_global_init() != 0) return 2;

  lv_init();
  lv_tick_set_cb(SDL_GetTicks);
  disp = lv_sdl_window_create(w, h);
  if (!disp || sg_ui_create(disp, ttf, ttf_len) != 0) return 2;
  lv_sdl_mouse_create();
  keyboard = lv_sdl_keyboard_create();
  group = lv_group_create();
  catcher = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(catcher);
  lv_obj_set_size(catcher, 0, 0);
  lv_group_add_obj(group, catcher);
  lv_indev_set_group(keyboard, group);
  lv_obj_add_event_cb(catcher, on_key, LV_EVENT_KEY, NULL);
  lv_obj_add_event_cb(lv_display_get_screen_active(disp), on_click, LV_EVENT_CLICKED, NULL);

  sg_app_start(&config);
  while (!sg_app_finished()) {
    sg_raw_input input;
    lv_timer_handler();
    input = pending;
    memset(&pending, 0, sizeof pending);
    sg_app_turn(&input);
    SDL_Delay(30);
  }
  fprintf(stderr, "sg: the device was erased; start it again to begin as a new device\n");
  return 0;
}
