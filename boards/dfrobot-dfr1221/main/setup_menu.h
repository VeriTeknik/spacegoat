/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The setup network on the screen: a menu with one item or none, built as the Linux board builds it
 * (boards/linux/src/app.c, setup_build). */
#ifndef SG_SETUP_MENU_H
#define SG_SETUP_MENU_H
#include <stdbool.h>

#include "setup_net.h"
#include "ui.h"

/*
 * The menu for how the setup network stands. `asked`: the person asked for it and the session has not started yet
 * (a request to the hub may be on its way back first). `state` is the session's: OPEN shows the step, the network's
 * name, its password as the big line, the minutes left and the network as a QR code ("WIFI:T:WPA;S:...;P:...;;"),
 * with one item that closes it; TRYING says the network entered is being tried; JOINED and UNAVAILABLE say how it
 * ended; anything else says it is opening, with the item that closes it. The menu and its texts are held here until
 * the next call or sg_setup_menu_forget.
 */
const sg_ui_menu *sg_setup_menu(sg_lang lang, const sg_setup_net_state *state, bool asked);
/* The setup network is off the screen: nothing of its password stays in the menu's memory. */
void sg_setup_menu_forget(void);
#endif
