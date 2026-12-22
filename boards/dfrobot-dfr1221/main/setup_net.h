/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The setup network (spec/device.md section 5) as a task of its own, so that the loop never waits on it: opening it
 * scans the air for a few seconds, and a network entered on the form is tried for up to 30. The task runs one
 * session, the CoreS3 board's (boards/m5stack-cores3/main/app_main.c, run_setup) with the screen taken out: it opens
 * the network with a new password, waits for the form, tries the network it names and saves it only once joined, and
 * opens again with a new password when it could not be joined, until 15 minutes have passed or the session is
 * closed. The loop reads how it stands (sg_setup_net_get) and draws it as a menu (setup_menu.h), as the Linux board
 * draws what its setup service says.
 *
 * The networks joined this way are kept, the last SG_WIFI_KNOWN_MAX of them (known_networks.h), as on the CoreS3.
 */
#ifndef SG_SETUP_NET_H
#define SG_SETUP_NET_H
#include <stdbool.h>
#include <stdint.h>

#include "setup_ap.h"
#include "wifi_pair.h"

typedef enum {
  SG_SETUP_NET_CLOSED,      /* no session, or the session's network is closed and it is ending */
  SG_SETUP_NET_OPENING,     /* the session started: the air is scanned and the network opened */
  SG_SETUP_NET_OPEN,        /* name, password, failed and left_s are set */
  SG_SETUP_NET_TRYING,      /* a form was taken; the network it named is being joined */
  SG_SETUP_NET_JOINED,      /* the session ended: `joined` was joined and saved, with the form's language */
  SG_SETUP_NET_UNAVAILABLE, /* the session ended: the network could not be opened */
  SG_SETUP_NET_FAULT        /* the session ended: storage or the random generator failed; the device stops */
} sg_setup_net_phase;

typedef struct {
  sg_setup_net_phase phase;
  uint32_t session;  /* counts sessions: an outcome is read once per session */
  char name[32];
  char password[SG_SETUP_PASS_LEN + 1];
  unsigned left_s;
  bool failed;       /* the last network entered could not be joined */
  bool running;      /* the task is running (also while it closes and goes back to the saved networks) */
  bool fault_rng;    /* SG_SETUP_NET_FAULT: the random generator, else storage */
  char joined[SG_WIFI_SSID_MAX + 1];
  char lang[3];      /* SG_SETUP_NET_JOINED: "tr" or "en", as the form said */
} sg_setup_net_state;

/* Starts a session; `fingerprint` names the network ("SpaceGoat-" and its last four digits). False when one is still
 * running, or the task cannot be made. Call only when nothing of the hub is under way (worker.h): opening drops the
 * station. */
bool sg_setup_net_start(const char *fingerprint);
/* The person closed the setup screen: the session closes its network at its next look (a tenth of a second), and the
 * device goes back to its saved networks; the session runs (`running`) until its network is closed. True when that was
 * taken; false when no session is opening or open: a network already being tried is tried to the end, and a form
 * taken in the second and a half before is tried only if this came after (decided under the session's lock). */
bool sg_setup_net_close(void);
/* How the session stands, copied. The caller wipes the copy (it holds the network's password). */
void sg_setup_net_get(sg_setup_net_state *out);
/* Starts joining whichever saved network is found and returns at once; the network layer keeps trying them in turn.
 * 1: there is one, 0: none, -1: it cannot be read (a fault: never taken for "none"). */
int sg_setup_net_join_saved(void);
#endif
