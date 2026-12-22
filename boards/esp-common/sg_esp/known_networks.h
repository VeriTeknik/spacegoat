/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The networks the device keeps (wifi_list.h) in storage, for every ESP32 board.
 *
 * Two values: SG_KEY_WIFI is the network used last, in the form earlier firmware wrote and reads, and SG_KEY_WIFI_KNOWN
 * is the whole list. The first goes to the front of the list when it is read: a device that goes back to an earlier
 * firmware still finds its network, and one saved by that firmware is taken over when it comes back. The list is tied to
 * the device's key: beside another key it is not read.
 */
#ifndef SG_KNOWN_NETWORKS_H
#define SG_KNOWN_NETWORKS_H
#include <stdbool.h>

#include "wifi_list.h"

/* Reads them, the last used first. 1: there is at least one, 0: none, -1: the last used one cannot be read (a fault:
 * never taken for "none"). A list that cannot be read costs the other networks, not the device. The caller wipes `out`. */
int sg_known_load(sg_wifi_list *out);
/* A network was joined: it becomes the first and the others stay; the least recently used goes when there are more than
 * SG_WIFI_KNOWN_MAX. The network layer is given the list, so that from now on it looks for the others too. False when it
 * could not be saved, or what is stored could not be read; what was stored before is then still there. */
bool sg_known_save_joined(const char *ssid, const char *password);
/* Starts joining whichever known network is found, and waits up to `timeout_ms` for an address (0: not at all). As
 * sg_known_load; `joined` (may be NULL): an address came in time. */
int sg_known_join(uint32_t timeout_ms, bool *joined);
/* Called from the loop: when the device has settled on a known network that is not the first, makes it the first. Reads the stored
 * list again when it could not be read at the join. */
void sg_known_keep_order(void);
#endif
