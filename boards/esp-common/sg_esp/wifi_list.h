/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The networks the device knows, most recently used first, and whose turn it is to be tried. A device that is carried
 * from one place to another joins the one it finds; a new network takes the place of the least recently used only when
 * the list is full. Pure and in plain C, so the firmware and a host test (tests/wifi_list_test.c) compile the same file.
 *
 * Stored form: one byte with the form's version (1), then for each network one byte with its length and the network as
 * wifi_pair.h writes it.
 */
#ifndef SG_WIFI_LIST_H
#define SG_WIFI_LIST_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wifi_pair.h"

#define SG_WIFI_KNOWN_MAX 5
#define SG_WIFI_LIST_MAX (1 + SG_WIFI_KNOWN_MAX * (1 + SG_WIFI_PAIR_MAX))
/* The pause between two different networks, and the first pause once all were tried. That one doubles, up to
 * SG_WIFI_PAUSE_MAX_MS: a wrong or changed password must not hammer an access point. */
#define SG_WIFI_PAUSE_MS 1000u
#define SG_WIFI_PAUSE_MAX_MS 30000u

typedef struct {
  char ssid[SG_WIFI_SSID_MAX + 1];
  char password[SG_WIFI_PASS_MAX + 1];
} sg_wifi_net;

typedef struct {
  uint8_t count;
  sg_wifi_net net[SG_WIFI_KNOWN_MAX];
} sg_wifi_list;

/* Puts a network at the front. One of the same name is replaced (its password may have changed); the last one goes when
 * the list is full. False, with the list as it was, when the name or the password does not fit. `ssid` and `password`
 * may point into the list. */
bool sg_wifi_list_put_first(sg_wifi_list *list, const char *ssid, const char *password);
/* Returns the stored length, or 0 when `cap` is too small or an entry does not fit the form. */
size_t sg_wifi_list_pack(const sg_wifi_list *list, uint8_t *out, size_t cap);
/* False, with an empty list, when `in` is not a list this firmware reads. */
bool sg_wifi_list_unpack(const uint8_t *in, size_t len, sg_wifi_list *list);

/* Whose turn it is. */
typedef struct {
  uint8_t count, index;
  uint8_t tried;     /* networks tried without an address since the last time one gave it */
  uint32_t pause_ms; /* the last pause after a whole round; 0: none yet */
} sg_wifi_turn;

void sg_wifi_turn_start(sg_wifi_turn *t, uint8_t count);
/* The current network ended, or could not be joined. Moves to the one to try next and returns the pause before it.
 * `was_up`: it had given an address, so it is tried once more before the others (an access point that restarts). */
uint32_t sg_wifi_turn_lost(sg_wifi_turn *t, bool was_up);
#endif
