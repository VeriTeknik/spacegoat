/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "setup_menu.h"

#include <stdio.h>
#include <string.h>

static sg_ui_menu menu;
static char text[2][160], qr[96], password[SG_SETUP_PASS_LEN + 1];

/* What a person can touch: ask the reset question (spec/device.md section 6), which the flow asks once the setup
 * network is off the screen, and close it. Side by side, "Reset" on the left, where the question has its "cancel"
 * (turn_rule.h); the focus on "Cancel", the safe choice. */
static void cancel_or_reset(sg_ui_menu *m, sg_lang lang) {
  m->items[SG_SETUP_ITEM_RESET] = sg_text_of(lang, SG_T_SETUP_RESET);
  m->items[SG_SETUP_ITEM_CANCEL] = sg_text_of(lang, SG_T_RESET_NO);
  m->count = 2;
  m->focus = SG_SETUP_ITEM_CANCEL;
  m->side_by_side = sg_ui_is_round();
}

const sg_ui_menu *sg_setup_menu(sg_lang lang, const sg_setup_net_state *state, const sg_setup_screen *screen) {
  sg_ui_menu *m = &menu;
  memset(m, 0, sizeof *m);
  m->big_line = -1;
  m->title = sg_text_of(lang, SG_T_MENU_SETUP); /* the name the setup network goes by */
  if (screen->note == SG_SETUP_NET_JOINED) {
    snprintf(text[0], sizeof text[0], sg_text_of(lang, SG_T_SETUP_JOINED), state->joined);
    m->lines[0] = text[0];
  } else if (screen->note == SG_SETUP_NET_UNAVAILABLE) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_UNAVAILABLE);
    if (screen->offer == SG_SETUP_OFFER_DISMISS) {
      m->items[0] = sg_text_of(lang, SG_T_MENU_CLOSE);
      m->count = 1;
    }
  } else if (screen->closing) {
    /* Closed, and its task has not closed the network yet: nothing of it is shown, not its password nor its code. */
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_CLOSING);
    sg_wipe(password, sizeof password);
    sg_wipe(qr, sizeof qr);
  } else if (!screen->asked && state->phase == SG_SETUP_NET_OPEN) {
    snprintf(text[0], sizeof text[0], "%s: %s", sg_text_of(lang, SG_T_SETUP_NETWORK), state->name);
    snprintf(text[1], sizeof text[1], sg_text_of(lang, SG_T_SETUP_LEFT), (state->left_s + 59u) / 60u);
    snprintf(password, sizeof password, "%s", state->password);
    /* What a phone's camera takes for "join this network". The name and password hold only letters and digits. */
    snprintf(qr, sizeof qr, "WIFI:T:WPA;S:%s;P:%s;;", state->name, password);
    m->lines[0] = sg_text_of(lang, state->failed ? SG_T_SETUP_FAILED : SG_T_SETUP_STEP);
    m->lines[1] = text[0];
    m->lines[2] = password;
    m->lines[3] = text[1];
    m->big_line = 2;
    m->whole_lines = 1u << 1; /* the network's name, typed by hand on some phones */
    m->qr = qr;
    if (screen->offer == SG_SETUP_OFFER_CANCEL_RESET) cancel_or_reset(m, lang);
  } else if (!screen->asked && state->phase == SG_SETUP_NET_TRYING) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_TRYING);
  } else {
    /* Asked for and not open yet: there is a way out, and the reset. */
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_OPENING);
    if (screen->offer == SG_SETUP_OFFER_CANCEL_RESET) cancel_or_reset(m, lang);
  }
  return m;
}

void sg_setup_menu_forget(void) {
  sg_wipe(password, sizeof password);
  sg_wipe(qr, sizeof qr);
  sg_wipe(text, sizeof text);
  memset(&menu, 0, sizeof menu);
}
