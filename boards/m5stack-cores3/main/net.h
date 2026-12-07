/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_NET_H
#define SG_NET_H
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum { SG_NET_IDLE, SG_NET_STATION, SG_NET_SETUP } sg_net_mode_t;

/* Starts the radio (station interface, not joined to anything). Random numbers have entropy after this. */
esp_err_t sg_net_init(void);
sg_net_mode_t sg_net_mode(void);
/* Joins a network and waits up to `timeout_ms` for an address. The password is not kept by the driver. */
bool sg_net_join(const char *ssid, const char *password, uint32_t timeout_ms);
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
