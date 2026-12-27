/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The board's loop, without its display and its input devices: it gives the core's screen flow a clock, random
 * bytes, storage and the hub, does the one job it is handed, and draws what it is told (spec/device.md, section 8).
 * It decides nothing about pairing, about when the status is asked for, or about what of it may be shown.
 */
#ifndef SG_APP_H
#define SG_APP_H
#include <stdint.h>

#include "hub.h"
#include "sg_raw_input.h"
#include "sg_strings.h"

typedef struct {
  char state_dir[256];
  char cards_socket[104]; /* where the card service hands cards over; empty: this display shows no cards */
  char setup_socket[104]; /* where the setup service is told to open its network; empty: this device has none */
  int create_state_dir; /* make the state directory when it is missing; a device never sets this */
  /* Where the update hint's counter is written for the updater (spec/update.md section 6), whenever a status answer
   * carries a different one, and removed when one carries none; empty: this display tells no updater. The display
   * never installs anything: sg-update, a program of its own user, reads this file. */
  char update_hint[108];
  sg_hub_config hub;
  sg_lang lang;
  /* The rotation of views as the configuration writes it (spec/device.md, section 10.5), without the key and with
   * nothing around it; read with sg_rotation_parse. `have_views` 0: no line, every card in the order of its id. */
  char views[SG_ROTATION_LINE_MAX + 1];
  int have_views;
  int dev_mode;
  /* SG_FLOW_TONE_* bits, at a loudness of the settings (spec/device.md 7.8); may be NULL. Never called while sound is
   * off: every sound passes the core's gate (sg_flow_take_tones, sg_flow_sound) first. */
  void (*tone)(unsigned tones, sg_loudness loudness);
  /* The loudness in force, said on every turn: a backend that still holds or plays a sound drops it when it is off,
   * and plays what is left at another level (7.8). May be NULL. */
  void (*loudness)(sg_loudness loudness);
} sg_app_config;

/* After the display exists (sg_ui_create). Never fails: what cannot start is said on the screen. */
void sg_app_start(const sg_app_config *config);
/* One turn of the loop; call it some thirty times a second. Never waits for the network. */
void sg_app_turn(const sg_raw_input *input);
/* What is on the glass was drawn again after it was black: the screen, and a menu page, are new to the person, and
 * their committing buttons wait as for any new screen (spec/device.md 8.1). */
void sg_app_shown_anew(void);
/* What the last turn drew is on the glass now: call it after every turn, once its frame has been presented (after the
 * page flip on DRM). The guard of a committing button, the flow's and the menu's, counts from this moment; until it,
 * a new screen's committing buttons take nothing (spec/device.md 8.1). */
void sg_app_presented(void);
/* 1 when what the last turn drew holds a screen or a menu page that is new, or a focus that moved, and
 * sg_app_presented has not been called for it: a board that has to wait for its frame to reach the glass waits only
 * then. While a moved focus is not presented, a selection by the focus does nothing. */
int sg_app_presenting(void);
/* One more each time a screen or a menu page becomes new: the first frame drawn after it changes is the one whose
 * presentation sg_app_presented waits for (DRM: by frame serial, main_drm.c). */
uint32_t sg_app_present_gen(void);
/* The name of the screen last drawn, for tests and logs. */
const char *sg_app_screen_name(void);
/* What the last turn drew, for tests: "view <id>" when it drew that view ("status" or a card's id), "screen <name>"
 * when it drew another screen: the flow's screen name, "status-critical" for the status screen of a critical level,
 * "menu", or "setup". */
const char *sg_app_drawn(void);
/* Changes whenever what a person could answer changes: the screen, the menu's page, the setup network's phase, the
 * name asked about, the senders listed. An input made before the key last changed was not made on what is up now
 * (spec/device.md, section 8.1). Not a name for tests to read: sg_app_drawn is. */
const char *sg_app_screen_key(void);
/* 1 after the device was erased: the program ends, and starts again as a new device. */
int sg_app_finished(void);
#endif
