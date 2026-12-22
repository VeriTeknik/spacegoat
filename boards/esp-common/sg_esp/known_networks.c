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

/* The list belongs to the device's key: a part of the key's digest is stored before it. A reset cut short under an
 * earlier firmware, which does not know the list, leaves it beside a new key; it is then the last owner's, and not
 * read. 1, 0 (no key) or -1 (a fault). */
#define OWNER_LEN 8
static int owner(uint8_t out[OWNER_LEN]) {
  static const char what[] = "sg-known-networks\n";
  uint8_t in[sizeof what - 1 + 33], digest[32];
  int len = sg_store_get(SG_KEY_SEED, in + sizeof what - 1, 33);
  memcpy(in, what, sizeof what - 1);
  if (len == 32) {
    sg_sha256(in, sizeof what - 1 + 32, digest);
    memcpy(out, digest, OWNER_LEN);
  }
  sg_wipe(in, sizeof in);
  sg_wipe(digest, sizeof digest);
  return len == 32 ? 1 : len == SG_STORE_ABSENT ? 0 : -1;
}

/* The stored list, empty when there is none or it is not this device's. False when it could not be read (a fault): it
 * may still be whole, so nothing is written over it. */
static bool read_list(sg_wifi_list *out) {
  uint8_t blob[OWNER_LEN + SG_WIFI_LIST_MAX + 1], mine[OWNER_LEN];
  int len = sg_store_get(SG_KEY_WIFI_KNOWN, blob, sizeof blob), key;
  bool ok = true;
  memset(out, 0, sizeof *out);
  if (len == SG_STORE_ABSENT) return true;
  key = len < 0 ? -1 : owner(mine);
  if (key < 0) ok = false;
  else if (key == 0 || len < OWNER_LEN || memcmp(blob, mine, OWNER_LEN) != 0 ||
           !sg_wifi_list_unpack(blob + OWNER_LEN, (size_t)len - OWNER_LEN, out)) {
    ESP_LOGW(TAG, "the stored list of networks is not one of this device; only the last used one is known");
  }
  sg_wipe(blob, sizeof blob);
  return ok;
}

/* Every network known, the last used first. `whole`: the stored list was read, or there is none. Returns last_used(). */
static int gather(sg_wifi_list *out, bool *whole) {
  char ssid[SG_WIFI_SSID_MAX + 1] = "", password[SG_WIFI_PASS_MAX + 1] = "";
  int last;
  *whole = read_list(out);
  last = last_used(ssid, password);
  if (last == 1 && !sg_wifi_list_put_first(out, ssid, password)) last = -1;
  sg_wipe(ssid, sizeof ssid);
  sg_wipe(password, sizeof password);
  return last;
}

/* The list in use lacks the stored one, which could not be read: it is read again from the loop. */
static bool incomplete;
static uint64_t read_again_s;
#define READ_AGAIN_S 30u

static int load(sg_wifi_list *out, bool *whole) {
  int last = gather(out, whole);
  if (!*whole) ESP_LOGW(TAG, "the list of known networks cannot be read; only the last used one is known");
  if (last < 0) {
    sg_wipe(out, sizeof *out);
    return -1;
  }
  return out->count > 0;
}

int sg_known_load(sg_wifi_list *out) {
  bool whole;
  return load(out, &whole);
}

/* The list is what is kept; written whole or not at all. The last used one is a copy of its first for an earlier
 * firmware: when only that copy cannot be written, the older one comes first at the next start, and it is in the list. */
static bool save(const sg_wifi_list *list) {
  uint8_t blob[OWNER_LEN + SG_WIFI_LIST_MAX];
  size_t len = sg_wifi_list_pack(list, blob + OWNER_LEN, sizeof blob - OWNER_LEN);
  bool ok = len != 0 && owner(blob) == 1 && sg_store_set(SG_KEY_WIFI_KNOWN, blob, OWNER_LEN + len) == ESP_OK;
  if (!ok) {
    ESP_LOGW(TAG, "the list of known networks could not be saved");
  } else {
    len = sg_wifi_pair_pack(list->net[0].ssid, list->net[0].password, blob, sizeof blob);
    if (len != 0 && sg_store_set(SG_KEY_WIFI, blob, len) == ESP_OK) {
      /* The earliest firmware's two values go after. Per-key erases in our own namespace: never the partition. */
      (void)sg_store_erase(SG_KEY_SSID);
      (void)sg_store_erase(SG_KEY_WIFI_PASS);
    } else {
      ESP_LOGW(TAG, "the copy of the last used network could not be saved");
    }
  }
  sg_wipe(blob, sizeof blob);
  return ok;
}

bool sg_known_save_joined(const char *ssid, const char *password) {
  sg_wifi_list list;
  bool whole;
  /* Nothing is written over what could not be read: that would drop a network and say nothing. */
  bool ok = gather(&list, &whole) >= 0 && whole && sg_wifi_list_put_first(&list, ssid, password) && save(&list);
  if (ok) sg_net_set_known(&list);
  sg_wipe(&list, sizeof list);
  return ok;
}

int sg_known_join(uint32_t timeout_ms, bool *joined) {
  sg_wifi_list list;
  bool whole;
  int known = load(&list, &whole);
  bool up;
  incomplete = !whole;
  read_again_s = sg_uptime_s() + READ_AGAIN_S;
  up = known == 1 && sg_net_join_known(&list, timeout_ms);
  if (joined) *joined = up;
  sg_wipe(&list, sizeof list);
  return known;
}

void sg_known_keep_order(void) {
  sg_wifi_list list;
  char ssid[SG_WIFI_SSID_MAX + 1];
  uint8_t i;
  bool whole;
  bool again = incomplete && sg_uptime_s() >= read_again_s, settled = sg_net_settled_elsewhere(ssid);
  if (!again && !settled) return;
  read_again_s = sg_uptime_s() + READ_AGAIN_S;
  if (gather(&list, &whole) == 1 && (whole || settled)) {
    if (whole) incomplete = false;
    for (i = 0; settled && i < list.count && strcmp(list.net[i].ssid, ssid) != 0; i++) {}
    if (settled && i < list.count) {
      (void)sg_wifi_list_put_first(&list, list.net[i].ssid, list.net[i].password);
      if (whole) (void)save(&list);
    }
    /* Also when it could not be saved: the order in memory is the new one, and this is not tried again every turn. */
    if (whole || i < list.count) sg_net_set_known(&list);
  }
  sg_wipe(&list, sizeof list);
}
