/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "wifi_list.h"

#include <string.h>

#define FORM_VERSION 1

bool sg_wifi_list_put_first(sg_wifi_list *list, const char *ssid, const char *password) {
  sg_wifi_net first;
  size_t ssid_len = strlen(ssid), pass_len = strlen(password);
  uint8_t i, at;
  volatile char *p = (volatile char *)&first;
  size_t n;
  if (ssid_len == 0 || ssid_len > SG_WIFI_SSID_MAX || pass_len > SG_WIFI_PASS_MAX) return false;
  memset(&first, 0, sizeof first);
  memcpy(first.ssid, ssid, ssid_len);
  memcpy(first.password, password, pass_len);
  for (at = 0; at < list->count && strcmp(list->net[at].ssid, first.ssid) != 0; at++) {}
  if (at == list->count) {
    if (list->count < SG_WIFI_KNOWN_MAX) list->count++;
    else at = SG_WIFI_KNOWN_MAX - 1;
  }
  for (i = at; i > 0; i--) list->net[i] = list->net[i - 1];
  list->net[0] = first;
  /* The copy on the stack holds a password. */
  for (n = 0; n < sizeof first; n++) p[n] = 0;
  return true;
}

size_t sg_wifi_list_pack(const sg_wifi_list *list, uint8_t *out, size_t cap) {
  size_t at = 1, len;
  uint8_t i;
  if (cap < 1 || list->count > SG_WIFI_KNOWN_MAX) return 0;
  out[0] = FORM_VERSION;
  for (i = 0; i < list->count; i++) {
    if (at >= cap) return 0;
    len = sg_wifi_pair_pack(list->net[i].ssid, list->net[i].password, out + at + 1, cap - at - 1);
    if (len == 0) return 0;
    out[at] = (uint8_t)len;
    at += 1 + len;
  }
  return at;
}

bool sg_wifi_list_unpack(const uint8_t *in, size_t len, sg_wifi_list *list) {
  size_t at = 1;
  memset(list, 0, sizeof *list);
  if (len < 1 || in[0] != FORM_VERSION) return false;
  while (at < len) {
    size_t one = in[at];
    if (list->count == SG_WIFI_KNOWN_MAX || one > len - at - 1 ||
        !sg_wifi_pair_unpack(in + at + 1, one, list->net[list->count].ssid, list->net[list->count].password)) {
      memset(list, 0, sizeof *list);
      return false;
    }
    list->count++;
    at += 1 + one;
  }
  return true;
}

void sg_wifi_turn_start(sg_wifi_turn *t, uint8_t count) {
  memset(t, 0, sizeof *t);
  t->count = count;
}

uint32_t sg_wifi_turn_lost(sg_wifi_turn *t, bool was_up) {
  if (was_up) {
    t->tried = 0;
    /* Its one more try is this pause; a single network goes on from it (1 s, 2 s, 4 s). */
    t->pause_ms = t->count > 1 ? 0 : SG_WIFI_PAUSE_MS;
    return SG_WIFI_PAUSE_MS;
  }
  if (t->count > 1) t->index = (uint8_t)((t->index + 1) % t->count);
  if (++t->tried < t->count) return SG_WIFI_PAUSE_MS;
  t->tried = 0;
  t->pause_ms = t->pause_ms ? t->pause_ms * 2 : SG_WIFI_PAUSE_MS;
  if (t->pause_ms > SG_WIFI_PAUSE_MAX_MS) t->pause_ms = SG_WIFI_PAUSE_MAX_MS;
  return t->pause_ms;
}
