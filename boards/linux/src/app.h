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
#include "sg_strings.h"

/* What an input device saw. The loop turns it into one of the flow's four inputs. */
typedef enum {
  SG_RAW_NONE,
  SG_RAW_FOCUS_NEXT,   /* a keyboard's arrows or Tab */
  SG_RAW_SELECT,       /* Enter */
  SG_RAW_TAP,          /* the space bar */
  SG_RAW_HOLD,         /* five seconds, on any device */
  SG_RAW_TOUCH,        /* a touch or a click at x, y */
  SG_RAW_BUTTON_SHORT, /* a single button: move the focus, or a tap where there is nothing to choose */
  SG_RAW_BUTTON_LONG,  /* a single button held for a second: choose */
  SG_RAW_SWIPE_NEXT,   /* a finger drawn across a touch screen from right to left */
  SG_RAW_SWIPE_PREV    /* and from left to right */
} sg_raw_kind;
typedef struct { sg_raw_kind kind; int32_t x, y; } sg_raw_input;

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
  void (*tone)(unsigned tones); /* SG_FLOW_TONE_* bits; may be NULL */
} sg_app_config;

/* After the display exists (sg_ui_create). Never fails: what cannot start is said on the screen. */
void sg_app_start(const sg_app_config *config);
/* One turn of the loop; call it some thirty times a second. Never waits for the network. */
void sg_app_turn(const sg_raw_input *input);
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
