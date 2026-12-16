/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's esp_crt_bundle.h: only what hub_client.c uses. The test defines the function. */
#ifndef SG_TEST_ESP_CRT_BUNDLE_H
#define SG_TEST_ESP_CRT_BUNDLE_H
#include "esp_err.h"
esp_err_t esp_crt_bundle_attach(void *conf);
#endif
