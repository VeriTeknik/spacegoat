/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "setup_menu.h"

#include <stdio.h>
#include <string.h>

static sg_ui_menu menu;
static char text[2][160], qr[96], password[SG_SETUP_PASS_LEN + 1];

const sg_ui_menu *sg_setup_menu(sg_lang lang, const sg_setup_net_state *state, bool asked) {
  sg_ui_menu *m = &menu;
  memset(m, 0, sizeof *m);
  m->big_line = -1;
  m->title = sg_text_of(lang, SG_T_MENU_SETUP); /* the name the setup network goes by */
  if (!asked && state->phase == SG_SETUP_NET_OPEN) {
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
    m->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    m->count = 1;
  } else if (!asked && state->phase == SG_SETUP_NET_TRYING) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_TRYING);
  } else if (!asked && state->phase == SG_SETUP_NET_JOINED) {
    snprintf(text[0], sizeof text[0], sg_text_of(lang, SG_T_SETUP_JOINED), state->joined);
    m->lines[0] = text[0];
  } else if (!asked && state->phase == SG_SETUP_NET_UNAVAILABLE) {
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_UNAVAILABLE);
  } else {
    /* Asked for and not open yet: there is a way out. */
    m->lines[0] = sg_text_of(lang, SG_T_SETUP_OPENING);
    m->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    m->count = 1;
  }
  return m;
}

void sg_setup_menu_forget(void) {
  sg_wipe(password, sizeof password);
  sg_wipe(qr, sizeof qr);
  sg_wipe(text, sizeof text);
  memset(&menu, 0, sizeof menu);
}
