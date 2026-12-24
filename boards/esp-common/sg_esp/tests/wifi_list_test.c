/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the known networks: their order and stored form (../wifi_list.c), whose turn it is to be tried, and how
 * they are kept in storage (../known_networks.c), with storage and the network layer as stand-ins.
 * Build: from boards/esp-common/sg_esp,
 *   cc -Wall -Wextra -Werror -I tests/stubs -I . -I ../../../core/include tests/wifi_list_test.c wifi_list.c wifi_pair.c \
 *     known_networks.c ../../../core/src/sg_sha256.c ../../../core/src/sg_encode.c -o /tmp/wifi_list_test && /tmp/wifi_list_test
 */
#include <stdio.h>
#include <string.h>

#include "known_networks.h"
#include "net.h"
#include "storage.h"

static int failures, checks;
#define CHECK(cond)                                              \
  do {                                                           \
    checks++;                                                    \
    if (!(cond)) {                                               \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                \
    }                                                            \
  } while (0)

/* ---- the stand-ins ---- */
#define KEYS (SG_KEY_WIFI_KNOWN + 1)
static struct { int len; uint8_t v[600]; } kept[KEYS]; /* len -1: absent */
static sg_store_key fault = KEYS, refuse = KEYS;
static sg_wifi_list given;
static int given_times, joins, refused, writes, refuse_from; /* 0, or how many writes there may be */
static const char *settled;
static uint64_t uptime = 1;

uint64_t sg_uptime_s(void) { return uptime; }

int sg_store_get(sg_store_key key, void *out, size_t cap) {
  memset(out, 0, cap);
  if (key == fault) return SG_STORE_FAULT;
  if (kept[key].len < 0) return SG_STORE_ABSENT;
  if ((size_t)kept[key].len >= cap) return SG_STORE_FAULT;
  memcpy(out, kept[key].v, (size_t)kept[key].len);
  return kept[key].len;
}
esp_err_t sg_store_set(sg_store_key key, const void *value, size_t len) {
  if (key == refuse || (refuse_from && writes >= refuse_from)) {
    refused++;
    return ESP_FAIL;
  }
  writes++;
  kept[key].len = (int)len;
  memcpy(kept[key].v, value, len);
  return ESP_OK;
}
esp_err_t sg_store_erase(sg_store_key key) {
  kept[key].len = -1;
  return ESP_OK;
}
bool sg_net_join_known(const sg_wifi_list *list, uint32_t timeout_ms) {
  joins++;
  given = *list;
  return timeout_ms != 0;
}
void sg_net_set_known(const sg_wifi_list *list) {
  given = *list;
  given_times++;
}
bool sg_net_settled_elsewhere(char ssid[SG_WIFI_SSID_MAX + 1]) {
  if (!settled) return false;
  snprintf(ssid, SG_WIFI_SSID_MAX + 1, "%s", settled);
  return true;
}

static void keep_seed(void) {
  kept[SG_KEY_SEED].len = 32;
  memset(kept[SG_KEY_SEED].v, 7, 32);
}
static void empty_store(void) {
  int i;
  for (i = 0; i < KEYS; i++) kept[i].len = -1;
  keep_seed();
  fault = refuse = KEYS;
  settled = NULL;
  given_times = joins = 0;
}
static void keep_pair(const char *ssid, const char *password) {
  kept[SG_KEY_WIFI].len = (int)sg_wifi_pair_pack(ssid, password, kept[SG_KEY_WIFI].v, sizeof kept[SG_KEY_WIFI].v);
}
static bool copy_is(const char *ssid, const char *password) {
  char s[SG_WIFI_SSID_MAX + 1], p[SG_WIFI_PASS_MAX + 1];
  return kept[SG_KEY_WIFI].len > 0 && sg_wifi_pair_unpack(kept[SG_KEY_WIFI].v, (size_t)kept[SG_KEY_WIFI].len, s, p) &&
         strcmp(s, ssid) == 0 && strcmp(p, password) == 0;
}
static bool order_is(const sg_wifi_list *l, const char *names) {
  char got[256] = "";
  int i;
  for (i = 0; i < l->count; i++) {
    strcat(got, l->net[i].ssid);
    strcat(got, " ");
  }
  if (strcmp(got, names) != 0) printf("  order: '%s', expected '%s'\n", got, names);
  return strcmp(got, names) == 0;
}

static void the_order(void) {
  sg_wifi_list l;
  memset(&l, 0, sizeof l);
  CHECK(sg_wifi_list_put_first(&l, "home", "home-pass"));
  CHECK(sg_wifi_list_put_first(&l, "levent", "levent-pass"));
  CHECK(order_is(&l, "levent home "));
  CHECK(sg_wifi_list_put_first(&l, "home", "new-home-pass"));
  CHECK(order_is(&l, "home levent ") && strcmp(l.net[0].password, "new-home-pass") == 0);
  CHECK(sg_wifi_list_put_first(&l, l.net[1].ssid, l.net[1].password)); /* from inside the list */
  CHECK(order_is(&l, "levent home ") && strcmp(l.net[0].password, "levent-pass") == 0);
  (void)sg_wifi_list_put_first(&l, "c", "");
  (void)sg_wifi_list_put_first(&l, "d", "");
  (void)sg_wifi_list_put_first(&l, "e", "");
  CHECK(order_is(&l, "e d c levent home "));
  CHECK(sg_wifi_list_put_first(&l, "f", ""));
  CHECK(order_is(&l, "f e d c levent ")); /* the least recently used went */
  CHECK(!sg_wifi_list_put_first(&l, "", "x") && !sg_wifi_list_put_first(&l, "123456789012345678901234567890123", "x"));
  CHECK(order_is(&l, "f e d c levent "));
}

static void the_form(void) {
  sg_wifi_list l, back;
  uint8_t blob[SG_WIFI_LIST_MAX];
  char name[33], pass[65];
  size_t len, cut;
  int i;
  memset(&l, 0, sizeof l);
  for (i = 0; i < SG_WIFI_KNOWN_MAX; i++) { /* the longest there is */
    memset(name, 'a' + i, 32);
    name[32] = 0;
    memset(pass, '0' + i, 64);
    pass[64] = 0;
    (void)sg_wifi_list_put_first(&l, name, pass);
  }
  len = sg_wifi_list_pack(&l, blob, sizeof blob);
  CHECK(len == SG_WIFI_LIST_MAX);
  CHECK(sg_wifi_list_unpack(blob, len, &back) && memcmp(&l, &back, sizeof l) == 0);
  CHECK(sg_wifi_list_pack(&l, blob, sizeof blob - 1) == 0);
  /* Cut anywhere, it is either refused or, at the end of a network, a shorter list: never half a network. */
  for (cut = 0; cut < len; cut++) {
    bool ok = sg_wifi_list_unpack(blob, cut, &back);
    CHECK(ok == (cut != 0 && (cut - 1) % (1 + SG_WIFI_PAIR_MAX) == 0) && (ok || back.count == 0));
  }
  blob[0] = 2;
  CHECK(!sg_wifi_list_unpack(blob, len, &back) && back.count == 0);
}

static void the_turns(void) {
  sg_wifi_turn t;
  int i;
  static const uint32_t alone[] = {1000, 2000, 4000, 8000, 16000, 30000, 30000};
  sg_wifi_turn_start(&t, 1);
  for (i = 0; i < 7; i++) CHECK(sg_wifi_turn_lost(&t, false) == alone[i] && t.index == 0);
  /* Away from home: every known one is tried within a round, then a longer pause. */
  sg_wifi_turn_start(&t, 3);
  CHECK(sg_wifi_turn_lost(&t, false) == 1000 && t.index == 1);
  CHECK(sg_wifi_turn_lost(&t, false) == 1000 && t.index == 2);
  CHECK(sg_wifi_turn_lost(&t, false) == 1000 && t.index == 0);
  for (i = 0; i < 2; i++) CHECK(sg_wifi_turn_lost(&t, false) == 1000);
  CHECK(sg_wifi_turn_lost(&t, false) == 2000 && t.index == 0);
  /* The network it was on went away: itself once more, then the others. */
  t.index = 2;
  CHECK(sg_wifi_turn_lost(&t, true) == 1000 && t.index == 2);
  CHECK(sg_wifi_turn_lost(&t, false) == 1000 && t.index == 0);
  /* The only one went away: one second, doubling. */
  sg_wifi_turn_start(&t, 1);
  CHECK(sg_wifi_turn_lost(&t, true) == 1000);
  for (i = 1; i < 7; i++) CHECK(sg_wifi_turn_lost(&t, false) == alone[i]);
}

static void the_store(void) {
  sg_wifi_list l;
  bool joined = true;
  int i;
  empty_store();
  CHECK(sg_known_load(&l) == 0 && l.count == 0);
  CHECK(sg_known_join(1000, &joined) == 0 && !joined && joins == 0);

  /* A device from before this list: its network stays when another is added. */
  keep_pair("home", "home-pass");
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "home "));
  CHECK(sg_known_save_joined("levent", "levent-pass"));
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "levent home ") && strcmp(l.net[1].password, "home-pass") == 0);
  CHECK(given_times == 1 && order_is(&given, "levent home "));
  CHECK(sg_known_join(1000, &joined) == 1 && joined && order_is(&given, "levent home "));

  /* Back home: it becomes the first, also for a firmware that reads only the one value. */
  settled = "home";
  sg_known_keep_order();
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "home levent ") && order_is(&given, "home levent "));
  CHECK(memcmp(kept[SG_KEY_WIFI].v + 1, "home", 4) == 0);
  settled = NULL;
  given_times = 0;
  sg_known_keep_order();
  CHECK(given_times == 0);

  /* An earlier firmware saved another one meanwhile: it is the first, the others stay. It is in the list from the first
   * start, so that the next one saved that way does not take its place; a start that finds nothing new writes nothing. */
  keep_pair("office", "office-pass");
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "office home levent "));
  writes = 0;
  CHECK(sg_known_join(1000, &joined) == 1 && writes == 2);
  CHECK(sg_known_join(1000, &joined) == 1 && writes == 2);
  keep_pair("cafe", "");
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "cafe office home levent "));
  CHECK(sg_known_join(1000, &joined) == 1);

  /* The copy could not be written, with a full list and one more, and with a new password: the list is right. */
  CHECK(sg_known_save_joined("hotel", "hotel-pass"));
  refuse = SG_KEY_WIFI;
  CHECK(sg_known_save_joined("airport", "") && sg_known_load(&l) == 1 && order_is(&l, "airport hotel cafe office home "));
  CHECK(sg_known_save_joined("hotel", "new-pass") && sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  CHECK(strcmp(l.net[0].password, "new-pass") == 0);
  refuse = KEYS;
  CHECK(sg_known_join(1000, &joined) == 1 && order_is(&given, "hotel airport cafe office home ") && strcmp(given.net[0].password, "new-pass") == 0);
  CHECK(copy_is("hotel", "hotel-pass"));
  CHECK(sg_known_save_joined("hotel", "new-pass") && copy_is("hotel", "new-pass"));
  CHECK(sg_known_load(&l) == 1 && strcmp(l.net[0].password, "new-pass") == 0);

  /* The password before it is back, saved by an earlier firmware: the copy had been replaced, so this one is new. */
  keep_pair("hotel", "hotel-pass");
  CHECK(sg_known_join(1000, &joined) == 1 && strcmp(given.net[0].password, "hotel-pass") == 0);
  CHECK(sg_known_save_joined("hotel", "new-pass") && sg_known_load(&l) == 1 && strcmp(l.net[0].password, "new-pass") == 0);

  /* The mark was not brought up to date after the copy was replaced: the loop does it, or the next start, once. */
  CHECK(sg_known_save_joined("hotel", "hotel-pass"));
  refuse_from = writes + 2;
  CHECK(sg_known_save_joined("hotel", "new-pass") && copy_is("hotel", "new-pass"));
  /* Refused again: the next try is 30 seconds later, not at the next turn. */
  refuse_from = writes;
  refused = 0;
  sg_known_keep_order();
  sg_known_keep_order();
  CHECK(refused == 1);
  refuse_from = 0;
  writes = 0;
  uptime += 30;
  sg_known_keep_order();
  CHECK(writes == 2);
  uptime += 30;
  sg_known_keep_order();
  CHECK(writes == 2);
  CHECK(sg_known_save_joined("hotel", "hotel-pass"));
  refuse_from = writes + 2;
  CHECK(sg_known_save_joined("hotel", "new-pass"));
  refuse_from = 0;
  writes = 0;
  CHECK(sg_known_join(1000, &joined) == 1 && writes == 2);
  CHECK(sg_known_join(1000, &joined) == 1 && writes == 2);
  keep_pair("hotel", "hotel-pass");
  CHECK(sg_known_load(&l) == 1 && strcmp(l.net[0].password, "hotel-pass") == 0);
  keep_pair("hotel", "new-pass");

  /* The order could not be saved: tried again later, not at every turn, and the network layer keeps the stored one. */
  refuse = SG_KEY_WIFI_KNOWN;
  settled = "home";
  given_times = 0;
  sg_known_keep_order();
  refuse = KEYS;
  sg_known_keep_order();
  CHECK(given_times == 0 && sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  uptime += 30;
  sg_known_keep_order();
  CHECK(given_times == 1 && sg_known_load(&l) == 1 && order_is(&l, "home hotel airport cafe office "));
  /* The same after a start that could not read everything. */
  fault = SG_KEY_WIFI;
  CHECK(sg_known_join(1000, &joined) == 1);
  fault = KEYS;
  settled = NULL;
  uptime += 30;
  sg_known_keep_order(); /* read in full now */
  CHECK(order_is(&given, "home hotel airport cafe office "));
  uptime += 30;
  settled = "cafe"; /* it has held for the 60 seconds */
  refuse = SG_KEY_WIFI_KNOWN;
  refused = 0;
  sg_known_keep_order();
  CHECK(refused == 1 && order_is(&given, "home hotel airport cafe office "));
  refuse = KEYS;
  uptime += 30;
  sg_known_keep_order();
  CHECK(order_is(&given, "cafe home hotel airport office "));
  /* One taken over from an earlier firmware that could not be saved at the start. */
  keep_pair("office", "office-2");
  refuse = SG_KEY_WIFI_KNOWN;
  settled = NULL;
  CHECK(sg_known_join(1000, &joined) == 1 && order_is(&given, "office cafe home hotel airport "));
  refuse = KEYS;
  writes = 0;
  uptime += 30;
  sg_known_keep_order();
  CHECK(writes == 2 && sg_known_load(&l) == 1 && order_is(&l, "office cafe home hotel airport "));
  sg_known_keep_order();
  CHECK(writes == 2);
  for (i = 4; i >= 0; i--) { /* back to the order the rest starts from */
    static const char *const names[] = {"hotel", "airport", "cafe", "office", "home"};
    settled = names[i];
    sg_known_keep_order();
  }
  settled = NULL;

  /* No room for the list: nothing is lost, and it is said. */
  refuse = SG_KEY_WIFI_KNOWN;
  CHECK(!sg_known_save_joined("train", ""));
  refuse = KEYS;
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));

  /* What cannot be read is never written over, costs its networks only until it is read again, and takes none from the
   * network layer that it already has. */
  for (i = 0; i < 3; i++) {
    static const sg_store_key which[] = {SG_KEY_WIFI_KNOWN, SG_KEY_SEED, SG_KEY_WIFI};
    static const char *const first[] = {"hotel ", "hotel ", "hotel airport cafe office home "};
    writes = 0;
    fault = which[i];
    CHECK(sg_known_join(1000, &joined) == 1 && order_is(&given, first[i]));
    CHECK(!sg_known_save_joined("train", ""));
    uptime += 30;
    given_times = 0;
    sg_known_keep_order();
    CHECK(given_times == 0);
    fault = KEYS;
    sg_known_keep_order(); /* not at every turn */
    CHECK(given_times == 0);
    uptime += 30;
    sg_known_keep_order();
    CHECK(given_times == 1 && order_is(&given, "hotel airport cafe office home "));
    uptime += 30;
    sg_known_keep_order();
    CHECK(given_times == 1 && writes == 0);
    /* Settled elsewhere in the same moment: the order waits, the others stay. */
    settled = "cafe";
    fault = which[i];
    sg_known_keep_order();
    CHECK(given_times == 1 && writes == 0);
    fault = KEYS;
    uptime += 30;
    sg_known_keep_order();
    CHECK(order_is(&given, "cafe hotel airport office home "));
    settled = "hotel";
    sg_known_keep_order();
    CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel cafe airport office home "));
    settled = "airport"; /* and back to where the round began */
    sg_known_keep_order();
    settled = "hotel";
    sg_known_keep_order();
    settled = NULL;
    CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  }
  /* The list alone: the copy was never written, or is nothing any firmware writes. */
  (void)sg_store_erase(SG_KEY_WIFI);
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  fault = SG_KEY_WIFI_KNOWN;
  CHECK(sg_known_load(&l) == -1 && l.count == 0); /* not "none" */
  fault = KEYS;
  (void)sg_store_set(SG_KEY_WIFI, "?", 1);
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  CHECK(sg_known_save_joined("hotel", "new-pass") && memcmp(kept[SG_KEY_WIFI].v + 1, "hotel", 5) == 0);

  /* Beside another key it is the last owner's. */
  kept[SG_KEY_SEED].v[31] ^= 1;
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel "));
  CHECK(sg_store_erase(SG_KEY_SEED) == ESP_OK && sg_known_load(&l) == 1 && order_is(&l, "hotel "));
  keep_seed();
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel airport cafe office home "));
  kept[SG_KEY_WIFI_KNOWN].v[16] = 9; /* a form this firmware does not know */
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "hotel "));
  (void)sg_store_set(SG_KEY_WIFI, "?", 1);
  CHECK(sg_known_load(&l) == -1);

  /* The earliest firmware's two values, and a name whose password was never written. */
  empty_store();
  (void)sg_store_set(SG_KEY_SSID, "old", 3);
  CHECK(sg_known_load(&l) == 0);
  (void)sg_store_set(SG_KEY_WIFI_PASS, "old-pass", 8);
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "old ") && strcmp(l.net[0].password, "old-pass") == 0);
  CHECK(sg_known_save_joined("new", "new-pass"));
  CHECK(kept[SG_KEY_SSID].len < 0 && kept[SG_KEY_WIFI_PASS].len < 0);
  CHECK(sg_known_load(&l) == 1 && order_is(&l, "new old "));
}

int main(void) {
  the_order();
  the_form();
  the_turns();
  the_store();
  printf("wifi_list_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
