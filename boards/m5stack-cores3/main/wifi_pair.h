/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The saved network, name and password, as one stored value. NVS replaces one value whole or not at all across a
 * power cut, but two values are two writes: a name saved without its password, or beside the previous network's
 * password, is what one value avoids. Pure and in plain C, so the firmware and a host test
 * (tests/wifi_pair_test.c) compile the same file.
 *
 * The form: one byte with the name's length (1 to 32), the name, then the password (0 to 64 bytes) to the end.
 * Neither may hold a NUL.
 */
#ifndef SG_WIFI_PAIR_H
#define SG_WIFI_PAIR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SG_WIFI_SSID_MAX 32
#define SG_WIFI_PASS_MAX 64
#define SG_WIFI_PAIR_MAX (1 + SG_WIFI_SSID_MAX + SG_WIFI_PASS_MAX)

/* Writes the pair to `out`. Returns its length, or 0 when the pair does not fit the form or `cap` is too small. */
size_t sg_wifi_pair_pack(const char *ssid, const char *password, uint8_t *out, size_t cap);
/* Reads a stored pair into NUL-terminated `ssid` and `password`. False, with both emptied, when `in` is not a pair. */
bool sg_wifi_pair_unpack(const uint8_t *in, size_t len, char ssid[SG_WIFI_SSID_MAX + 1], char password[SG_WIFI_PASS_MAX + 1]);
/* Whether `password` (`len` bytes) is one the device will try: empty (an open network), a WPA2 passphrase of 8 to 63
 * printable ASCII characters, or a raw WPA2 key of exactly 64 hexadecimal digits. */
bool sg_wifi_password_ok(const char *password, size_t len);
#endif
