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
  /* A hold is never overwritten by what comes in the same turn; of anything else the last one counts. */
  if (pending.kind == SG_RAW_HOLD) return;
  if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT || key == LV_KEY_UP || key == LV_KEY_DOWN || key == LV_KEY_NEXT || key == LV_KEY_PREV) pending.kind = SG_RAW_FOCUS_NEXT;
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

static void tone(unsigned tones, sg_loudness loudness) {
  fprintf(stderr, "sg: tone bits %u, loudness %d\n", tones, (int)loudness);
}

int main(int argc, char **argv) {
  sg_app_config config;
  int w = 800, h = 480, i;
  lv_display_t *disp;
  lv_indev_t *keyboard;
  lv_group_t *group;
  lv_obj_t *catcher;

  memset(&config, 0, sizeof config);
  config.dev_mode = 1;
  config.create_state_dir = 1; /* a development tool: it may make its own directory */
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
    else if (strcmp(argv[i], "--lang") == 0) config.lang = strcmp(argv[i + 1], "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
    else if (strcmp(argv[i], "--size") == 0) { if (sscanf(argv[i + 1], "%5dx%5d", &w, &h) != 2) w = h = 0; } /* at most five digits a side: no overflow before the bounds check */
    else i = argc; /* an option this program does not know: refused below, never skipped */
  }
  /* An option left without its value (a last "--ca" names no file) is refused: running on another trust, or other
   * settings, than the ones asked for would be worse than not running. */
  if (i != argc || !config.state_dir[0] || !config.hub.origin[0] || w < 320 || h < 240 || w > SG_UI_SIDE_MAX || h > SG_UI_SIDE_MAX) {
    fprintf(stderr, "usage: %s --state DIR --hub https://host[:port] [--ca FILE] [--lang en] [--size WxH]\n", argv[0]);
    return 2;
  }
  if (sg_hub_global_init() != 0) return 2;

  lv_init();
  lv_tick_set_cb(SDL_GetTicks);
  disp = lv_sdl_window_create(w, h);
  if (!disp || sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) return 2;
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
    /* Painted before the next key is read: a key is an answer to what is on the glass, not to what is about to be. */
    lv_refr_now(disp);
    sg_app_presented();
    SDL_Delay(30);
  }
  fprintf(stderr, "sg: the device was erased; start it again to begin as a new device\n");
  return 0;
}
