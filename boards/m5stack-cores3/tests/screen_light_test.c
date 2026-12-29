/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of when this board's screen is dark (../main/screen_light.h, spec/device.md 8.5): never by default, in
 * the quiet time 30 s after the last touch, after `screenOff` otherwise; a new touch on a dark screen only lights it,
 * and a finger that stays down does not; a screen that is not calm lights at once; a change of settings starts no
 * count again.
 * Build: from boards/m5stack-cores3,
 *   cc -Wall -Wextra -Werror -I main -I ../../core/include tests/screen_light_test.c ../../core/src/sg_dark.c -o /tmp/screen_light_test
 */
#include <stdio.h>
#include <string.h>

#include "screen_light.h"

static int failures, checks;

#define CHECK(name, cond)                                                \
  do {                                                                   \
    checks++;                                                            \
    if (!(cond)) {                                                       \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                        \
    }                                                                    \
  } while (0)

static sg_device_settings settings(int quiet, uint32_t screen_off_s) {
  sg_device_settings s;
  memset(&s, 0, sizeof s);
  s.quiet = (uint8_t)quiet;
  s.screen_off_s = screen_off_s;
  return s;
}

int main(void) {
  static sg_status_body calm_body, critical_body;
  sg_flow_view status, offline;
  const sg_device_settings defaults = settings(0, 0), quiet = settings(1, 0), five_min = settings(0, 300);
  sg_light l;
  uint64_t t;

  calm_body.level = SG_LEVEL_CALM;
  critical_body.level = SG_LEVEL_CRITICAL;
  memset(&status, 0, sizeof status);
  status.screen = SG_SCREEN_STATUS;
  status.status = &calm_body;
  memset(&offline, 0, sizeof offline);
  offline.screen = SG_SCREEN_OFFLINE;

  /* Which screens are calm. */
  CHECK("the status screen of a calm status is calm", sg_light_calm(&status, 0));
  CHECK("covered by the board's own screen it is not", !sg_light_calm(&status, 1));
  CHECK("the offline screen is not calm", !sg_light_calm(&offline, 0));
  status.status = &critical_body;
  CHECK("a critical status is not calm", !sg_light_calm(&status, 0));
  status.status = NULL;
  CHECK("a status screen without a status is not calm", !sg_light_calm(&status, 0));
  status.status = &calm_body;

  /* The defaults: a calm screen never darkens by itself (screenOff 0 is never, not at once). */
  sg_light_init(&l);
  CHECK("defaults: lit at the start", sg_light_judge(&l, 1, &defaults, 1000) == SG_LIGHT_LIT);
  CHECK("defaults: lit a day later", sg_light_judge(&l, 1, &defaults, 1000 + 86400000ull) == SG_LIGHT_LIT);
  CHECK("no settings at all is the defaults", sg_light_judge(&l, 1, NULL, 2000 + 86400000ull) == SG_LIGHT_LIT);

  /* The quiet time: dark more than 30 s after the last touch, or at once with no touch since the start. */
  sg_light_init(&l);
  CHECK("quiet, no touch since the start: dark", sg_light_judge(&l, 1, &quiet, 1000) == SG_LIGHT_GOES_DARK);
  CHECK("and stays dark", sg_light_judge(&l, 1, &quiet, 1025) == SG_LIGHT_DARK);
  /* A touch on the dark screen is the waking one: it is nothing else, and the next judgement lights the screen, from
   * a view taken then. It counts from when it began, so the quiet time does not darken it again at once. */
  CHECK("a touch on a dark screen is the waking one", sg_light_touch(&l, 1050) == 1);
  CHECK("still dark until judged", l.dark == 1);
  CHECK("judged: it lights", sg_light_judge(&l, 1, &quiet, 1075) == SG_LIGHT_LIGHTS);
  CHECK("then lit", sg_light_judge(&l, 1, &quiet, 1100) == SG_LIGHT_LIT);
  CHECK("still lit at exactly 30 s", sg_light_judge(&l, 1, &quiet, 1050 + 30000) == SG_LIGHT_LIT);
  CHECK("dark just after 30 s", sg_light_judge(&l, 1, &quiet, 1050 + 30001) == SG_LIGHT_GOES_DARK);
  /* A finger that stays down is no new input: the screen that went dark under it stays dark, however long it stays,
   * until it lifts and a new touch comes (nothing is given to sg_light_touch meanwhile). */
  t = 200000;
  CHECK("dark under a finger held since 1050", sg_light_judge(&l, 1, &quiet, t) == SG_LIGHT_DARK);
  CHECK("still dark a minute later, no blink", sg_light_judge(&l, 1, &quiet, t + 60000) == SG_LIGHT_DARK);
  CHECK("a new touch wakes it", sg_light_touch(&l, t + 61000) == 1);
  CHECK("judged: it lights", sg_light_judge(&l, 1, &quiet, t + 61025) == SG_LIGHT_LIGHTS);
  t += 61000;
  CHECK("lit for 30 s from the wake", sg_light_judge(&l, 1, &quiet, t + 30000) == SG_LIGHT_LIT);
  /* A touch on the lit screen is an input from when it began, and does not count as a wake. */
  CHECK("a touch on a lit screen is no wake", sg_light_touch(&l, t + 20000) == 0);
  CHECK("lit 30 s from that touch's beginning", sg_light_judge(&l, 1, &quiet, t + 50000) == SG_LIGHT_LIT);
  CHECK("dark after it", sg_light_judge(&l, 1, &quiet, t + 50001) == SG_LIGHT_GOES_DARK);

  /* Not calm lights it in the same turn, whatever the settings; calm again counts from then. */
  t = 300000;
  CHECK("not calm: lights at once", sg_light_judge(&l, 0, &quiet, t) == SG_LIGHT_LIGHTS);
  CHECK("not calm: stays lit", sg_light_judge(&l, 0, &quiet, t + 120000) == SG_LIGHT_LIT);

  /* screenOff outside the quiet time: from the later of the last touch and the moment the screen became calm. */
  sg_light_init(&l);
  CHECK("calm from 10 s", sg_light_judge(&l, 1, &five_min, 10000) == SG_LIGHT_LIT);
  CHECK("lit at exactly 300 s of calm", sg_light_judge(&l, 1, &five_min, 310000) == SG_LIGHT_LIT);
  CHECK("dark after 300 s of calm", sg_light_judge(&l, 1, &five_min, 310001) == SG_LIGHT_GOES_DARK);
  CHECK("a touch wakes it", sg_light_touch(&l, 320000) == 1);
  CHECK("and the judgement lights it", sg_light_judge(&l, 1, &five_min, 320025) == SG_LIGHT_LIGHTS);
  CHECK("lit 300 s from that touch", sg_light_judge(&l, 1, &five_min, 620000) == SG_LIGHT_LIT);
  CHECK("dark after", sg_light_judge(&l, 1, &five_min, 620001) == SG_LIGHT_GOES_DARK);

  /* A change of settings starts no count again: the period is judged from the same moments. */
  sg_light_init(&l);
  CHECK("calm from 0 under the defaults", sg_light_judge(&l, 1, &defaults, 0) == SG_LIGHT_LIT);
  CHECK("400 s later 300 s are chosen: dark at once", sg_light_judge(&l, 1, &five_min, 400000) == SG_LIGHT_GOES_DARK);
  CHECK("back to never: lights", sg_light_judge(&l, 1, &defaults, 400025) == SG_LIGHT_LIGHTS);

  /* A screen of the board's own (setup, the guard's offline screen) ends the calm: the count starts again after it. */
  sg_light_init(&l);
  CHECK("calm from 0", sg_light_judge(&l, 1, &five_min, 0) == SG_LIGHT_LIT);
  CHECK("covered at 290 s", sg_light_judge(&l, sg_light_calm(&status, 1), &five_min, 290000) == SG_LIGHT_LIT);
  CHECK("calm again at 291 s", sg_light_judge(&l, 1, &five_min, 291000) == SG_LIGHT_LIT);
  CHECK("lit 300 s later, though 591 s passed since the first calm", sg_light_judge(&l, 1, &five_min, 591000) == SG_LIGHT_LIT);
  CHECK("and dark after", sg_light_judge(&l, 1, &five_min, 591001) == SG_LIGHT_GOES_DARK);

  printf("screen_light_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
