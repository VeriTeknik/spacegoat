/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Everything the device keeps: one NVS namespace. Nothing here is ever logged. */
#ifndef SG_STORAGE_H
#define SG_STORAGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef enum { SG_KEY_SEED, SG_KEY_DEVICE_ID, SG_KEY_CODE,
               SG_KEY_SSID, SG_KEY_WIFI_PASS, /* the saved network as two values: read only, from earlier firmware */
               SG_KEY_LANG,
               SG_KEY_CONFIRMED, /* the device id whose company the person confirmed on the device */
               SG_KEY_WIFI, /* the saved network, name and password as one value (wifi_pair.h): the one used last */
               SG_KEY_WIFI_KNOWN /* every network the device knows, as one value (wifi_list.h) */ } sg_store_key;

#define SG_STORE_ABSENT (-1)
#define SG_STORE_FAULT (-2)

/* Opens the partition. One this firmware cannot read (full, or in a newer format) is erased and opened empty: the
 * device starts as a new one. With CONFIG_SG_DEV_KEEP_NVS it is left as it is and ESP_ERR_INVALID_STATE returned. */
esp_err_t sg_store_init(void);
/* True when stored secrets are known to be encrypted at rest. False: development mode, said on every screen. Always
 * false for now: SG_SECURE_STORAGE has not been exercised on a board (see the board README). */
bool sg_store_is_secure(void);
/* Reads a value into `out` (NUL-terminated for text). Returns its length; SG_STORE_ABSENT when there is no such
 * value; SG_STORE_FAULT when storage could not be read or the value does not fit. The two are told apart because
 * "absent" lets the caller make a new value (a new device key) and a fault must never do that. */
int sg_store_get(sg_store_key key, void *out, size_t cap);
esp_err_t sg_store_set(sg_store_key key, const void *value, size_t len);
esp_err_t sg_store_erase(sg_store_key key);
/* Erases everything: key, code, device id, networks. The key goes first, so that a wipe cut short leaves no key and
 * the next start, as a new device, finishes it. The device restarts as a new one. With CONFIG_SG_DEV_KEEP_NVS nothing
 * is touched and ESP_ERR_NOT_ALLOWED returned. */
esp_err_t sg_store_wipe(void);
/* What a device without a key must not keep from whoever had it before, erased before a new key is made: the saved
 * networks first (every form), then the confirmation, the device id and the pairing code. A reset cut short after its
 * key went (sg_store_wipe) is finished by this at the next start, before the saved network can be used: the next
 * owner never gets the device on the last owner's network. The first error stops it and is returned; the next start
 * tries again, because the key is still absent. With CONFIG_SG_DEV_KEEP_NVS (which never resets) the saved network
 * is kept, and only the pairing values go. */
esp_err_t sg_store_forget_owner(void);
#endif
