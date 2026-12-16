/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's esp_timer.h: only what hub_client.c uses. The test defines the function. */
#ifndef SG_TEST_ESP_TIMER_H
#define SG_TEST_ESP_TIMER_H
#include <stdint.h>
int64_t esp_timer_get_time(void);
#endif
