/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_NET_H
#define SG_NET_H
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "wifi_list.h"

typedef enum { SG_NET_IDLE, SG_NET_STATION, SG_NET_SETUP } sg_net_mode_t;

/* Starts the radio (station interface, not joined to anything). Random numbers have entropy after this. */
esp_err_t sg_net_init(void);
sg_net_mode_t sg_net_mode(void);
/* Joins a network and waits up to `timeout_ms` for an address. The password is not kept by the driver. */
bool sg_net_join(const char *ssid, const char *password, uint32_t timeout_ms);
/* As sg_net_join, with every network the device knows: they are tried in turn, from the first, until one gives an
 * address. A network that goes away later is tried once more, and then the others in turn. `list` is copied. */
bool sg_net_join_known(const sg_wifi_list *list, uint32_t timeout_ms);
/* The device is on the first network of `list`: from now on the others are looked for too when it goes away. Nothing is
 * dropped or joined by this. */
void sg_net_set_known(const sg_wifi_list *list);
/* True, with its name, when the device has been on a known network other than the first for a minute. A shorter stay
 * does not count, so that a network that comes and goes does not wear the flash. */
bool sg_net_settled_elsewhere(char ssid[SG_WIFI_SSID_MAX + 1]);
bool sg_net_connected(void);
void sg_net_leave(void);
/* Marks the setup network open or closed. While it is open nothing may be sent to the hub service. */
void sg_net_set_setup(bool open);
/* Sets the wall clock by SNTP, waiting up to `timeout_ms`. */
bool sg_net_sync_clock(uint32_t timeout_ms);
bool sg_net_clock_known(void);
/* Seconds since start: the monotonic clock the core schedules with. */
uint64_t sg_uptime_s(void);
#endif
