/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * What the station does next: join a network, leave one, or wait. The network task (net.c) tells it what happened and
 * how things stand, and does what it answers; nothing here calls the driver. Pure and in plain C, so the firmware and a
 * host test (tests/wifi_seek_test.c) compile the same file.
 *
 * How things stand is read from the driver and the address layer at every look, not remembered from events: an event
 * that comes late, or not at all, can neither make a device that is off the network believe it is on it, nor stop it
 * from looking.
 */
#ifndef SG_WIFI_SEEK_H
#define SG_WIFI_SEEK_H
#include <stdbool.h>
#include <stdint.h>

#include "wifi_list.h"

/* A network that lets the device in and gives no address must not keep it from the others. */
#define SG_SEEK_NO_ADDRESS_MS 20000u
/* An attempt the driver never answers. */
#define SG_SEEK_JOIN_MS 30000u
/* A network that was told to end and did not say it ended. */
#define SG_SEEK_LEAVE_MS 2000u
/* The longest time between two looks while a network is wanted. */
#define SG_SEEK_LOOK_MS 5000u

typedef enum {
  SG_SEEK_IDLE,       /* no network is wanted */
  SG_SEEK_LEAVING,    /* the network before is ending; the next one is not started into it */
  SG_SEEK_PAUSE,
  SG_SEEK_JOINING,
  SG_SEEK_NO_ADDRESS, /* on the network, without an address */
  SG_SEEK_UP
} sg_seek_phase;

typedef enum { SG_SEEK_NOTHING, SG_SEEK_CONNECT, SG_SEEK_DISCONNECT } sg_seek_act; /* connect: to network turn.index */

typedef struct {
  sg_seek_phase phase;
  sg_wifi_turn turn;
  bool ending;           /* the driver was told to end a network and has not said it did */
  uint8_t refused;       /* times the driver did not take the network whose turn it is */
  uint32_t pause_ms;     /* the pause once the network before has ended */
  uint64_t until_ms;     /* the end of this phase; not used in IDLE and UP */
  uint64_t up_since_ms;
} sg_wifi_seek;

/* A new set of networks is wanted, from its first. */
sg_seek_act sg_seek_begin(sg_wifi_seek *s, uint8_t count, uint64_t now_ms, bool linked);
/* No network is wanted. */
sg_seek_act sg_seek_end(sg_wifi_seek *s, bool linked);
/* The driver did not take the CONNECT it was just given. */
sg_seek_act sg_seek_refused(sg_wifi_seek *s, uint64_t now_ms);
/* The driver said that a network ended or could not be joined. `not_this_one`: its word is about a network the device
 * itself left, or about another than the one whose turn it is; it may come at any time after. */
sg_seek_act sg_seek_dropped(sg_wifi_seek *s, uint64_t now_ms, bool not_this_one);
/* A look at how things stand: after every event, and at the latest after sg_seek_wait_ms. */
sg_seek_act sg_seek_look(sg_wifi_seek *s, uint64_t now_ms, bool linked, bool addressed);
/* How long to wait for the next look when nothing happens; UINT32_MAX: until something does. */
uint32_t sg_seek_wait_ms(const sg_wifi_seek *s, uint64_t now_ms);
#endif
