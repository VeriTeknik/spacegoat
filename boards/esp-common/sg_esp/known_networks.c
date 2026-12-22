/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "known_networks.h"

#include <string.h>

#include "esp_log.h"
#include "net.h"
#include "sg/core.h"
#include "storage.h"

static const char *TAG = "sg_known";

/* The network used last: one value, or the two of the earliest firmware. 1, 0 or -1 (a fault). */
static int last_used(char ssid[SG_WIFI_SSID_MAX + 1], char password[SG_WIFI_PASS_MAX + 1]) {
  uint8_t blob[SG_WIFI_PAIR_MAX + 1];
  int len = sg_store_get(SG_KEY_WIFI, blob, sizeof blob), name_len, pass_len;
  bool ok;
  if (len == SG_STORE_FAULT) return -1;
  if (len != SG_STORE_ABSENT) {
    ok = sg_wifi_pair_unpack(blob, (size_t)len, ssid, password);
    sg_wipe(blob, sizeof blob);
    return ok ? 1 : -1;
  }
  name_len = sg_store_get(SG_KEY_SSID, ssid, SG_WIFI_SSID_MAX + 1);
  if (name_len == SG_STORE_FAULT) return -1;
  if (name_len <= 0) return 0;
  pass_len = sg_store_get(SG_KEY_WIFI_PASS, password, SG_WIFI_PASS_MAX + 1);
  if (pass_len == SG_STORE_FAULT) return -1;
  /* A name whose password was never written (a power cut between the two) is no network. */
  return pass_len == SG_STORE_ABSENT ? 0 : 1;
}

int sg_known_load(sg_wifi_list *out) {
  uint8_t blob[SG_WIFI_LIST_MAX + 1];
  char ssid[SG_WIFI_SSID_MAX + 1] = "", password[SG_WIFI_PASS_MAX + 1] = "";
  int len = sg_store_get(SG_KEY_WIFI_KNOWN, blob, sizeof blob), last;
  memset(out, 0, sizeof *out);
  if (len != SG_STORE_ABSENT && (len < 0 || !sg_wifi_list_unpack(blob, (size_t)len, out))) {
    ESP_LOGW(TAG, "the list of known networks cannot be read; only the last used one is known");
  }
  sg_wipe(blob, sizeof blob);
  last = last_used(ssid, password);
  if (last == 1 && !sg_wifi_list_put_first(out, ssid, password)) last = -1;
  sg_wipe(ssid, sizeof ssid);
  sg_wipe(password, sizeof password);
  if (last < 0) {
    sg_wipe(out, sizeof *out);
    return -1;
  }
  return out->count > 0;
}

/* The list first, then the last used one: a power cut between the two leaves both networks known. */
static bool save(const sg_wifi_list *list) {
  uint8_t blob[SG_WIFI_LIST_MAX];
  size_t len = sg_wifi_list_pack(list, blob, sizeof blob);
  bool ok;
  if (len == 0 || sg_store_set(SG_KEY_WIFI_KNOWN, blob, len) != ESP_OK) {
    ESP_LOGW(TAG, "the list of known networks could not be saved");
  }
  len = sg_wifi_pair_pack(list->net[0].ssid, list->net[0].password, blob, sizeof blob);
  ok = len != 0 && sg_store_set(SG_KEY_WIFI, blob, len) == ESP_OK;
  sg_wipe(blob, sizeof blob);
  if (ok) {
    /* The earliest firmware's two values go after: the values above are read first. Per-key erases in our own
     * namespace: never the partition. */
    (void)sg_store_erase(SG_KEY_SSID);
    (void)sg_store_erase(SG_KEY_WIFI_PASS);
  }
  return ok;
}

bool sg_known_save_joined(const char *ssid, const char *password) {
  sg_wifi_list list;
  bool ok;
  /* A last used one that cannot be read is replaced, as it always was: the device has just joined this one. */
  (void)sg_known_load(&list);
  ok = sg_wifi_list_put_first(&list, ssid, password) && save(&list);
  if (ok) sg_net_set_known(&list);
  sg_wipe(&list, sizeof list);
  return ok;
}

int sg_known_join(uint32_t timeout_ms, bool *joined) {
  sg_wifi_list list;
  int known = sg_known_load(&list);
  bool up = known == 1 && sg_net_join_known(&list, timeout_ms);
  if (joined) *joined = up;
  sg_wipe(&list, sizeof list);
  return known;
}

void sg_known_keep_order(void) {
  sg_wifi_list list;
  char ssid[SG_WIFI_SSID_MAX + 1];
  uint8_t i;
  if (!sg_net_settled_elsewhere(ssid)) return;
  if (sg_known_load(&list) == 1) {
    for (i = 0; i < list.count && strcmp(list.net[i].ssid, ssid) != 0; i++) {}
    if (i < list.count) {
      (void)sg_wifi_list_put_first(&list, list.net[i].ssid, list.net[i].password);
      (void)save(&list);
      /* Also when it could not be saved: the order in memory is the new one, and this is not tried again every turn. */
      sg_net_set_known(&list);
    }
  }
  sg_wipe(&list, sizeof list);
}
