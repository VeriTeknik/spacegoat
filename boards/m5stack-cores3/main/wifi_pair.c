/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "wifi_pair.h"

#include <string.h>

size_t sg_wifi_pair_pack(const char *ssid, const char *password, uint8_t *out, size_t cap) {
  size_t ssid_len = strlen(ssid), pass_len = strlen(password), len = 1 + ssid_len + pass_len;
  if (ssid_len == 0 || ssid_len > SG_WIFI_SSID_MAX || pass_len > SG_WIFI_PASS_MAX || len > cap) return 0;
  out[0] = (uint8_t)ssid_len;
  memcpy(out + 1, ssid, ssid_len);
  memcpy(out + 1 + ssid_len, password, pass_len);
  return len;
}

bool sg_wifi_pair_unpack(const uint8_t *in, size_t len, char ssid[SG_WIFI_SSID_MAX + 1], char password[SG_WIFI_PASS_MAX + 1]) {
  size_t ssid_len, pass_len;
  ssid[0] = 0;
  password[0] = 0;
  if (len < 2) return false;
  ssid_len = in[0];
  if (ssid_len == 0 || ssid_len > SG_WIFI_SSID_MAX || len < 1 + ssid_len) return false;
  pass_len = len - 1 - ssid_len;
  if (pass_len > SG_WIFI_PASS_MAX) return false;
  /* A NUL would end the text early: what was read would not be what was saved. */
  if (memchr(in + 1, 0, ssid_len + pass_len)) return false;
  memcpy(ssid, in + 1, ssid_len);
  ssid[ssid_len] = 0;
  memcpy(password, in + 1 + ssid_len, pass_len);
  password[pass_len] = 0;
  return true;
}

bool sg_wifi_password_ok(const char *password, size_t len) {
  size_t i;
  if (len == 0) return true;
  if (len == 64) {
    /* 64 characters are never a passphrase: the radio takes them as the raw key, written in hexadecimal. */
    for (i = 0; i < len; i++) {
      char c = password[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    }
    return true;
  }
  if (len < 8 || len > 63) return false;
  for (i = 0; i < len; i++) {
    if (password[i] < 0x20 || password[i] > 0x7e) return false;
  }
  return true;
}
