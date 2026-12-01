/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Everything the device keeps: one NVS namespace. Nothing here is ever logged. */
#ifndef SG_STORAGE_H
#define SG_STORAGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum { SG_KEY_SEED, SG_KEY_DEVICE_ID, SG_KEY_CODE, SG_KEY_SSID, SG_KEY_WIFI_PASS, SG_KEY_SETUP_PASS, SG_KEY_LANG } sg_store_key;

esp_err_t sg_store_init(void);
/* True when stored secrets are encrypted at rest. False: development mode, said on every screen. */
bool sg_store_is_secure(void);
/* Reads a value into `out` (NUL-terminated for text). Returns its length, or -1 when absent or it does not fit. */
int sg_store_get(sg_store_key key, void *out, size_t cap);
esp_err_t sg_store_set(sg_store_key key, const void *value, size_t len);
esp_err_t sg_store_erase(sg_store_key key);
/* Erases everything: key, code, device id, networks. The device restarts as a new one. */
esp_err_t sg_store_wipe(void);
#endif
