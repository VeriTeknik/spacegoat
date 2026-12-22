/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "known_networks.h"

#include <string.h>

#include "esp_log.h"
#include "net.h"
#include "sg/core.h"
#include "storage.h"

static const char *TAG = "sg_known";

/* The network used last: one value, or the two of the earliest firmware. 1, 0 (none), -1 (a fault) or UNUSABLE (there,
 * and not what any firmware writes). */
#define UNUSABLE (-2)
static int last_used(char ssid[SG_WIFI_SSID_MAX + 1], char password[SG_WIFI_PASS_MAX + 1]) {
  uint8_t blob[SG_WIFI_PAIR_MAX + 1];
  int len = sg_store_get(SG_KEY_WIFI, blob, sizeof blob), name_len, pass_len;
  bool ok;
  if (len == SG_STORE_FAULT) return -1;
  if (len != SG_STORE_ABSENT) {
    ok = sg_wifi_pair_unpack(blob, (size_t)len, ssid, password);
    sg_wipe(blob, sizeof blob);
    return ok ? 1 : UNUSABLE;
  }
  name_len = sg_store_get(SG_KEY_SSID, ssid, SG_WIFI_SSID_MAX + 1);
  if (name_len == SG_STORE_FAULT) return -1;
  if (name_len <= 0) return 0;
  pass_len = sg_store_get(SG_KEY_WIFI_PASS, password, SG_WIFI_PASS_MAX + 1);
  if (pass_len == SG_STORE_FAULT) return -1;
  /* A name whose password was never written (a power cut between the two) is no network. */
  return pass_len == SG_STORE_ABSENT ? 0 : 1;
}

#define MARK_LEN 8
/* Tells one network with its password from another; zeros: none. */
static void mark_of(const char *ssid, const char *password, uint8_t out[MARK_LEN]) {
  uint8_t blob[SG_WIFI_PAIR_MAX], digest[32];
  size_t len = sg_wifi_pair_pack(ssid, password, blob, sizeof blob);
  memset(out, 0, MARK_LEN);
  if (len != 0) {
    sg_sha256(blob, len, digest);
    memcpy(out, digest, MARK_LEN);
  }
  sg_wipe(blob, sizeof blob);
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

typedef struct {
  sg_wifi_list list;       /* the last used first */
  uint8_t copy[MARK_LEN];  /* the mark of what SG_KEY_WIFI holds now */
  bool whole;              /* everything stored was read: nothing is written before that */
  bool to_save;            /* the first one was saved by an earlier firmware and is not in the stored list yet, or that
                              list does not have the mark of the copy that stands now */
} stored;

#define HEAD_LEN (OWNER_LEN + MARK_LEN)

/* The stored list, empty when there is none or it is not this device's: 1, 0 or -1 (a fault). `before`: the mark of the
 * copy that stood in SG_KEY_WIFI when the list was written. */
static int read_list(sg_wifi_list *out, uint8_t before[MARK_LEN]) {
  uint8_t blob[HEAD_LEN + SG_WIFI_LIST_MAX + 1], mine[OWNER_LEN];
  int len = sg_store_get(SG_KEY_WIFI_KNOWN, blob, sizeof blob), key, got = 0;
  memset(out, 0, sizeof *out);
  if (len == SG_STORE_ABSENT) return 0;
  key = len < 0 ? -1 : owner(mine);
  if (key < 0) got = -1;
  else if (key == 1 && len > HEAD_LEN && memcmp(blob, mine, OWNER_LEN) == 0 &&
           sg_wifi_list_unpack(blob + HEAD_LEN, (size_t)len - HEAD_LEN, out)) got = 1;
  else ESP_LOGW(TAG, "the stored list of networks is not one of this device; only the last used one is known");
  if (got == 1) memcpy(before, blob + OWNER_LEN, MARK_LEN);
  sg_wipe(blob, sizeof blob);
  return got;
}

/* 1: there is at least one, 0: none, -1: none that could be read, and something is there. */
static int gather(stored *st) {
  char ssid[SG_WIFI_SSID_MAX + 1] = "", password[SG_WIFI_PASS_MAX + 1] = "";
  uint8_t before[MARK_LEN], first[MARK_LEN];
  int kept, last;
  memset(st, 0, sizeof *st);
  kept = read_list(&st->list, before);
  last = last_used(ssid, password);
  st->whole = kept >= 0 && last != -1;
  if (last == 1) {
    mark_of(ssid, password, st->copy);
    /* Ours: the copy of the list's first, or the one before it, whose replacing was cut short. Any other was saved by
     * an earlier firmware since. */
    if (kept == 1) mark_of(st->list.net[0].ssid, st->list.net[0].password, first);
    if (kept == 1 && memcmp(st->copy, first, MARK_LEN) == 0) {
      st->to_save = memcmp(st->copy, before, MARK_LEN) != 0;
    } else if (kept != 1 || memcmp(st->copy, before, MARK_LEN) != 0) {
      if (sg_wifi_list_put_first(&st->list, ssid, password)) st->to_save = true;
      else last = UNUSABLE;
    }
  }
  sg_wipe(ssid, sizeof ssid);
  sg_wipe(password, sizeof password);
  if (!st->whole) ESP_LOGW(TAG, "not all of the known networks could be read");
  return st->list.count > 0 ? 1 : st->whole && last == 0 ? 0 : -1;
}

/* The list has the mark of the copy before the one that stands now: written again from the loop. */
static bool mark_behind;

/* The list is what counts: one write, whole or not at all. The copy of its first is for an earlier firmware; one that
 * could not be written is known by the mark in the list. */
static bool save(const stored *st) {
  uint8_t blob[HEAD_LEN + SG_WIFI_LIST_MAX], pair[SG_WIFI_PAIR_MAX], first[MARK_LEN];
  size_t len = sg_wifi_list_pack(&st->list, blob + HEAD_LEN, sizeof blob - HEAD_LEN), pair_len;
  bool ok = len != 0 && owner(blob) == 1;
  mark_behind = false;
  memcpy(blob + OWNER_LEN, st->copy, MARK_LEN);
  ok = ok && sg_store_set(SG_KEY_WIFI_KNOWN, blob, HEAD_LEN + len) == ESP_OK;
  if (!ok) {
    ESP_LOGW(TAG, "the list of known networks could not be saved");
  } else {
    pair_len = sg_wifi_pair_pack(st->list.net[0].ssid, st->list.net[0].password, pair, sizeof pair);
    if (pair_len != 0 && sg_store_set(SG_KEY_WIFI, pair, pair_len) == ESP_OK) {
      /* The copy is in place, so the one before it is no longer ours: found there again, an earlier firmware saved it. */
      mark_of(st->list.net[0].ssid, st->list.net[0].password, first);
      if (memcmp(first, st->copy, MARK_LEN) != 0) {
        memcpy(blob + OWNER_LEN, first, MARK_LEN);
        mark_behind = sg_store_set(SG_KEY_WIFI_KNOWN, blob, HEAD_LEN + len) != ESP_OK;
      }
      /* The earliest firmware's two values go after. Per-key erases in our own namespace: never the partition. */
      (void)sg_store_erase(SG_KEY_SSID);
      (void)sg_store_erase(SG_KEY_WIFI_PASS);
    } else {
      ESP_LOGW(TAG, "the copy of the last used network could not be saved");
    }
    sg_wipe(pair, sizeof pair);
  }
  sg_wipe(blob, sizeof blob);
  return ok;
}

/* The network layer has less than what is stored: it is read again from the loop. */
static bool incomplete;
/* What was to be saved was not: tried again from the loop. */
static bool unsaved;
static uint64_t read_again_s;
#define READ_AGAIN_S 30u

int sg_known_load(sg_wifi_list *out) {
  stored st;
  int known = gather(&st);
  *out = st.list;
  sg_wipe(&st, sizeof st);
  return known;
}

bool sg_known_save_joined(const char *ssid, const char *password) {
  stored st;
  bool ok;
  (void)gather(&st);
  ok = st.whole && sg_wifi_list_put_first(&st.list, ssid, password) && save(&st);
  if (ok) sg_net_set_known(&st.list);
  sg_wipe(&st, sizeof st);
  return ok;
}

int sg_known_join(uint32_t timeout_ms, bool *joined) {
  stored st;
  int known = gather(&st);
  bool up;
  incomplete = !st.whole;
  /* Into the list now: another one saved by an earlier firmware would take its place there. */
  unsaved = known == 1 && st.whole && st.to_save && !save(&st);
  read_again_s = incomplete || unsaved || mark_behind ? sg_uptime_s() + READ_AGAIN_S : 0;
  up = known == 1 && sg_net_join_known(&st.list, timeout_ms);
  if (joined) *joined = up;
  sg_wipe(&st, sizeof st);
  return known;
}

void sg_known_keep_order(void) {
  stored st;
  char ssid[SG_WIFI_SSID_MAX + 1];
  bool settled = sg_net_settled_elsewhere(ssid), moved = false;
  uint8_t i;
  if ((!incomplete && !unsaved && !mark_behind && !settled) || sg_uptime_s() < read_again_s) return;
  if (gather(&st) != 1 || !st.whole) {
    /* What the network layer has stays as it is. */
    read_again_s = sg_uptime_s() + READ_AGAIN_S;
  } else {
    for (i = 0; settled && i < st.list.count && !moved; i++) {
      if (strcmp(st.list.net[i].ssid, ssid) == 0) moved = sg_wifi_list_put_first(&st.list, st.list.net[i].ssid, st.list.net[i].password);
    }
    unsaved = (moved || st.to_save) && !save(&st);
    if (unsaved) read_again_s = sg_uptime_s() + READ_AGAIN_S;
    /* The network layer gets the new order only when it is stored: until then it goes on saying where the device has
     * settled. It is not kept from networks it does not have yet, those come in the order they are stored in. */
    if (!unsaved || (incomplete && (!moved || (gather(&st) == 1 && st.whole)))) {
      sg_net_set_known(&st.list);
      incomplete = false;
    }
  }
  sg_wipe(&st, sizeof st);
}
