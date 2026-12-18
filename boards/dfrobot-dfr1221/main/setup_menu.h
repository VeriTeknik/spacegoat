/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The setup network on the screen: a menu with two items, one or none, built as the Linux board builds it
 * (boards/linux/src/app.c, setup_build). */
#ifndef SG_SETUP_MENU_H
#define SG_SETUP_MENU_H
#include <stdbool.h>

#include "setup_net.h"
#include "turn_rule.h"
#include "ui.h"

/* What the loop's turn decided about the screen (turn_rule.h). */
typedef struct {
  bool asked;               /* asked for, and the session not started yet (a request to the hub may come back first) */
  bool closing;             /* sg_setup_gate_closing */
  sg_setup_net_phase note;  /* the outcome being said: SG_SETUP_NET_JOINED or SG_SETUP_NET_UNAVAILABLE; anything else: none */
  sg_setup_offer offer;     /* sg_setup_gate_offer: which items stand */
} sg_setup_screen;

/*
 * The menu for how the setup network stands. A note says how a session ended (JOINED, or UNAVAILABLE with an item that
 * takes it away). Closing says so, and nothing of the network. OPEN shows the step, the network's name, its password as
 * the big line, the minutes left and the network as a QR code ("WIFI:T:WPA;S:...;P:...;;"); TRYING says the network
 * entered is being tried; anything else says it is opening. Where the offer is SG_SETUP_OFFER_CANCEL_RESET, its two
 * items stand side by side, "Reset" (SG_SETUP_ITEM_RESET) on the left and "Cancel" (SG_SETUP_ITEM_CANCEL) on the right. The menu and its texts are held here until the next call or
 * sg_setup_menu_forget.
 */
const sg_ui_menu *sg_setup_menu(sg_lang lang, const sg_setup_net_state *state, const sg_setup_screen *screen);
/* The setup network is off the screen: nothing of its password stays in the menu's memory. */
void sg_setup_menu_forget(void);
#endif
