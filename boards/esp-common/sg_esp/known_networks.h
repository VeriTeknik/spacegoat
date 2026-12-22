/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The networks the device keeps (wifi_list.h) in storage, for every ESP32 board.
 *
 * SG_KEY_WIFI_KNOWN is the list, and it is what counts. SG_KEY_WIFI is a copy of its first network in the form earlier
 * firmware wrote and reads: a device that goes back to one still finds its network, and a network saved by one is taken
 * into the list at the next start. The earliest firmware, which kept the name and the password as two values, is only
 * taken over from: those two are erased, so going back to it means setting up the Wi-Fi again. The list carries the mark of the copy it was written beside, so that a copy whose
 * replacing was cut short is not taken for one that an earlier firmware saved. The list is tied to the device's key:
 * beside another key it is not read.
 */
#ifndef SG_KNOWN_NETWORKS_H
#define SG_KNOWN_NETWORKS_H
#include <stdbool.h>

#include "wifi_list.h"

/* Reads them, the last used first. 1: there is at least one, 0: none, -1: something is stored and none of it could be
 * read (never taken for "none"). The caller wipes `out`. */
int sg_known_load(sg_wifi_list *out);
/* A network was joined: it becomes the first and the others stay; the least recently used goes when there are more than
 * SG_WIFI_KNOWN_MAX. The network layer is given the list, so that from now on it looks for the others too. False when
 * something stored could not be read (nothing was written then) or the list could not be written: the flash then holds
 * the list as it was, or already the new one. */
bool sg_known_save_joined(const char *ssid, const char *password);
/* Starts joining whichever known network is found, and waits up to `timeout_ms` for an address (0: not at all). As
 * sg_known_load; `joined` (may be NULL): an address came in time. */
int sg_known_join(uint32_t timeout_ms, bool *joined);
/* Called over and over while a network is wanted, also while waiting for one: makes the known network the device has
 * settled on the first, and tries again, 30 seconds apart, what could not be read or saved. */
void sg_known_keep_order(void);
#endif
