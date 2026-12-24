/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of what the station does next (../wifi_seek.c): against single events, and against a stand-in driver whose
 * events come late or are lost and that does not always take what it is told.
 * Build: from boards/esp-common/sg_esp,
 *   cc -Wall -Wextra -Werror -I . tests/wifi_seek_test.c wifi_seek.c wifi_list.c wifi_pair.c -o /tmp/wifi_seek_test && \
 *     /tmp/wifi_seek_test
 */
#include <stdio.h>
#include <string.h>

#include "wifi_seek.h"

static int failures, checks;
#define CHECK(cond)                                              \
  do {                                                           \
    checks++;                                                    \
    if (!(cond)) {                                               \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      failures++;                                                \
    }                                                            \
  } while (0)

static sg_wifi_seek up_on_first(uint8_t count) {
  sg_wifi_seek s;
  memset(&s, 0, sizeof s);
  CHECK(sg_seek_begin(&s, count, 0, false) == SG_SEEK_CONNECT && s.turn.index == 0);
  CHECK(sg_seek_look(&s, 100, true, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_NO_ADDRESS);
  CHECK(sg_seek_look(&s, 200, true, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_UP && s.up_since_ms == 200);
  return s;
}

static void single_events(void) {
  sg_wifi_seek s;
  memset(&s, 0, sizeof s);
  CHECK(sg_seek_wait_ms(&s, 0) == UINT32_MAX && sg_seek_look(&s, 0, true, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_IDLE);

  /* The network goes away while its address was on the way: the late address changes nothing, and the search goes on. */
  s = up_on_first(2);
  CHECK(sg_seek_dropped(&s, 1000, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE);
  CHECK(sg_seek_look(&s, 1001, false, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE && sg_seek_wait_ms(&s, 1001) == 999);
  CHECK(sg_seek_look(&s, 2000, false, false) == SG_SEEK_CONNECT && s.turn.index == 0); /* itself once more */
  CHECK(sg_seek_dropped(&s, 2100, false) == SG_SEEK_NOTHING);
  CHECK(sg_seek_look(&s, 3100, false, false) == SG_SEEK_CONNECT && s.turn.index == 1);

  /* It went away and nobody said so. */
  s = up_on_first(2);
  CHECK(sg_seek_wait_ms(&s, 300) == SG_SEEK_LOOK_MS);
  CHECK(sg_seek_look(&s, 5200, false, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE);

  /* The address runs out on a network that stays: twenty seconds, then the others; told again when it is not left. */
  s = up_on_first(2);
  CHECK(sg_seek_look(&s, 5000, true, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_NO_ADDRESS);
  CHECK(sg_seek_look(&s, 24999, true, false) == SG_SEEK_NOTHING);
  CHECK(sg_seek_look(&s, 25000, true, false) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_LEAVING && s.turn.index == 1);
  CHECK(sg_seek_look(&s, 26000, true, false) == SG_SEEK_NOTHING);
  CHECK(sg_seek_look(&s, 27000, true, false) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_LEAVING);
  CHECK(sg_seek_dropped(&s, 27100, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE);
  CHECK(sg_seek_look(&s, 28100, false, false) == SG_SEEK_CONNECT && s.turn.index == 1);
  /* It comes back in time. */
  s = up_on_first(2);
  (void)sg_seek_look(&s, 5000, true, false);
  CHECK(sg_seek_look(&s, 9000, true, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_UP && s.up_since_ms == 9000);
  /* The only network there is stays, and is looked at, not spun on. */
  s = up_on_first(1);
  (void)sg_seek_look(&s, 5000, true, false);
  CHECK(sg_seek_look(&s, 90000, true, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_NO_ADDRESS);
  CHECK(sg_seek_wait_ms(&s, 90000) == SG_SEEK_LOOK_MS);

  /* Another set while on a network: the end of the old one is not the failure of the new one. */
  s = up_on_first(1);
  CHECK(sg_seek_begin(&s, 3, 1000, true) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_LEAVING);
  CHECK(sg_seek_look(&s, 1001, true, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_LEAVING);
  CHECK(sg_seek_dropped(&s, 1050, false) == SG_SEEK_CONNECT && s.turn.index == 0 && s.turn.tried == 0);
  /* The same after a leave whose end was not said yet; without one, at once. */
  s = up_on_first(1);
  CHECK(sg_seek_end(&s, true) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_IDLE);
  CHECK(sg_seek_begin(&s, 2, 1000, false) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_LEAVING);
  CHECK(sg_seek_look(&s, 3000, false, false) == SG_SEEK_CONNECT && s.turn.index == 0); /* never said */
  s = up_on_first(1);
  (void)sg_seek_end(&s, true);
  CHECK(sg_seek_dropped(&s, 900, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_IDLE);
  CHECK(sg_seek_begin(&s, 2, 1000, false) == SG_SEEK_CONNECT);

  /* The word about a network before may come at any time later: it ends nothing of this one, on the way to it, without
   * an address or with one. This one's own failure does, however the leave before went. */
  s = up_on_first(1);
  (void)sg_seek_end(&s, true);
  (void)sg_seek_begin(&s, 3, 1000, false);
  (void)sg_seek_look(&s, 3000, false, false);
  CHECK(sg_seek_dropped(&s, 3100, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_JOINING && s.turn.index == 0);
  (void)sg_seek_look(&s, 3500, true, false);
  CHECK(sg_seek_dropped(&s, 3600, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_NO_ADDRESS);
  CHECK(sg_seek_look(&s, 3700, true, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_UP && s.turn.index == 0);
  CHECK(sg_seek_dropped(&s, 3800, true) == SG_SEEK_NOTHING && s.phase == SG_SEEK_UP);
  (void)sg_seek_begin(&s, 3, 4000, true);
  (void)sg_seek_look(&s, 6000, false, false);
  CHECK(sg_seek_dropped(&s, 6100, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE && s.turn.index == 1);
  /* It was this one after all: the look finds it gone. */
  s = up_on_first(2);
  (void)sg_seek_dropped(&s, 300, true);
  CHECK(sg_seek_look(&s, 300, false, false) == SG_SEEK_NOTHING && s.phase == SG_SEEK_PAUSE);

  /* The pauses of the attempts before an address do not count after it, however it was lost. */
  memset(&s, 0, sizeof s);
  (void)sg_seek_begin(&s, 1, 0, false);
  (void)sg_seek_dropped(&s, 100, false);
  (void)sg_seek_look(&s, 1100, false, false);
  (void)sg_seek_dropped(&s, 1200, false);
  (void)sg_seek_look(&s, 3200, false, false);
  (void)sg_seek_look(&s, 3300, true, true);
  (void)sg_seek_look(&s, 9000, true, false);
  (void)sg_seek_dropped(&s, 9100, false);
  CHECK(s.phase == SG_SEEK_PAUSE && sg_seek_wait_ms(&s, 9100) == 1000);

  /* The driver does not take a network: the same one again, then the next. */
  memset(&s, 0, sizeof s);
  (void)sg_seek_begin(&s, 2, 0, false);
  CHECK(sg_seek_refused(&s, 0) == SG_SEEK_DISCONNECT && s.phase == SG_SEEK_LEAVING);
  (void)sg_seek_look(&s, 2000, false, false);
  CHECK(sg_seek_look(&s, 3000, false, false) == SG_SEEK_CONNECT && s.turn.index == 0);
  CHECK(sg_seek_refused(&s, 3000) == SG_SEEK_DISCONNECT && s.turn.index == 1);

  /* An attempt nobody answers. */
  memset(&s, 0, sizeof s);
  (void)sg_seek_begin(&s, 2, 0, false);
  CHECK(sg_seek_look(&s, 29999, false, false) == SG_SEEK_NOTHING);
  CHECK(sg_seek_look(&s, 30000, false, false) == SG_SEEK_DISCONNECT && s.turn.index == 1);
}

/* ---- a driver that is not on our side ---- */
static uint32_t dice = 1;
static uint32_t roll(uint32_t n) {
  dice = dice * 1103515245u + 12345u;
  return (dice >> 16) % n;
}

typedef struct {
  int on, trying;       /* a network, or -1 */
  uint64_t answer_ms;   /* when the attempt ends */
  uint64_t address_ms;  /* when the address comes */
  uint64_t event_ms;    /* when "dropped" is said; 0: nothing to say */
  bool left;            /* it is about a network the device left */
  int about;            /* the network it is about */
  bool there[SG_WIFI_KNOWN_MAX], gives[SG_WIFI_KNOWN_MAX];
} driver;

static void say_dropped(driver *d, uint64_t now, bool left, int about) {
  if (roll(4) == 0) return; /* one in four is lost */
  d->event_ms = now + 1 + roll(4000);
  d->left = left;
  d->about = about;
}

static void run(sg_wifi_seek *s, driver *d, uint64_t *now, uint64_t ms) {
  uint64_t end = *now + ms, look = *now;
  for (; *now < end; *now += 10) {
    sg_seek_act a = SG_SEEK_NOTHING;
    bool due = *now >= look;
    if (d->on >= 0 && !d->there[d->on]) {
      say_dropped(d, *now, false, d->on);
      d->on = -1;
    }
    if (d->trying >= 0 && *now >= d->answer_ms) {
      if (d->there[d->trying]) {
        d->on = d->trying;
        d->address_ms = *now + 500;
        due = due || roll(4) != 0;
      } else {
        say_dropped(d, *now, false, d->trying);
      }
      d->trying = -1;
    }
    if (d->event_ms && *now >= d->event_ms) {
      d->event_ms = 0;
      a = sg_seek_dropped(s, *now, d->left || d->about != s->turn.index);
      due = true;
    } else if (due) {
      a = sg_seek_look(s, *now, d->on >= 0, d->on >= 0 && d->gives[d->on] && *now >= d->address_ms);
    }
    if (a == SG_SEEK_CONNECT) {
      if (d->on >= 0 || d->trying >= 0 || roll(5) == 0) {
        a = sg_seek_refused(s, *now);
      } else {
        d->trying = s->turn.index;
        d->answer_ms = *now + 200 + roll(3000);
      }
    }
    if (a == SG_SEEK_DISCONNECT && roll(3) != 0) { /* one in three is not taken */
      if (d->on >= 0 || d->trying >= 0) say_dropped(d, *now, true, d->on >= 0 ? d->on : d->trying);
      d->on = d->trying = -1;
    }
    if (due) look = *now + sg_seek_wait_ms(s, *now);
  }
}

static void against_a_driver(void) {
  int round, i;
  for (round = 0; round < 2000; round++) {
    sg_wifi_seek s;
    driver d = {.on = -1, .trying = -1};
    uint64_t now = 1000;
    uint8_t count = (uint8_t)(1 + roll(SG_WIFI_KNOWN_MAX)), good = (uint8_t)roll(count), other;
    memset(&s, 0, sizeof s);
    for (i = 0; i < count; i++) d.there[i] = roll(2) != 0; /* there, and gives no address */
    d.there[good] = d.gives[good] = true;
    if (sg_seek_begin(&s, count, now, false) == SG_SEEK_CONNECT) {
      d.trying = 0;
      d.answer_ms = now + 300;
    }
    run(&s, &d, &now, 1200000);
    CHECK(s.phase == SG_SEEK_UP && s.turn.index == good && d.on == good);
    /* Carried away, to where another one is. */
    other = (uint8_t)roll(count);
    memset(d.there, 0, sizeof d.there);
    memset(d.gives, 0, sizeof d.gives);
    run(&s, &d, &now, 60000);
    CHECK(s.phase != SG_SEEK_UP && s.phase != SG_SEEK_IDLE);
    d.there[other] = d.gives[other] = true;
    run(&s, &d, &now, 1200000);
    CHECK(s.phase == SG_SEEK_UP && s.turn.index == other && d.on == other);
    /* The router stays and stops giving addresses; the first one is back. */
    if (count > 1) {
      uint8_t back = (uint8_t)((other + 1) % count);
      d.gives[other] = false;
      d.there[back] = d.gives[back] = true;
      run(&s, &d, &now, 1200000);
      CHECK(s.phase == SG_SEEK_UP && s.turn.index == back && d.on == back);
    }
  }
}

int main(void) {
  single_events();
  against_a_driver();
  printf("wifi_seek_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
