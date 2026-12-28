/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The screen going dark: spec/device.md 8.5. */
#include "sg/core.h"
#include "t.h"

static sg_dark_facts facts(int calm, int quiet, uint32_t screen_off_s) {
  sg_dark_facts f;
  memset(&f, 0, sizeof f);
  f.calm = calm;
  f.quiet = quiet;
  f.screen_off_s = screen_off_s;
  return f;
}

static void test_never_dark_unless_calm(void) {
  sg_dark_facts f = facts(0, 1, 300);
  f.now_ms = 10000000u;
  CHECK_INT(sg_dark_due(&f), 0);
  f.quiet = 0;
  CHECK_INT(sg_dark_due(&f), 0);
  CHECK_INT(sg_dark_due(NULL), 0);
}

static void test_zero_is_never(void) {
  /* 0 is never, not "at once": the old board rule (idle >= limit) would have darkened at once. */
  sg_dark_facts f = facts(1, 0, 0);
  f.calm_since_ms = 1000;
  f.now_ms = 1000;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms = 1001;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms = UINT64_MAX;
  CHECK_INT(sg_dark_due(&f), 0);
  f.had_input = 1;
  f.last_input_ms = 5;
  CHECK_INT(sg_dark_due(&f), 0);
  /* The defaults are exactly this: a device that read no settings never darkens a calm screen outside quiet time. */
  {
    sg_dark d;
    static const sg_device_settings none;
    sg_dark_init(&d);
    CHECK_INT(sg_dark_step(&d, 1, &none, 1), 0);
    CHECK_INT(sg_dark_step(&d, 1, &none, 100000000u), 0);
    CHECK_INT(sg_dark_step(&d, 1, NULL, 100000000u), 0);
  }
}

static void test_period(void) {
  /* More than screenOff seconds since the later of the last input and the moment the screen became calm. */
  sg_dark_facts f = facts(1, 0, 300);
  f.calm_since_ms = 1000;
  f.now_ms = 1000 + 300000;
  CHECK_INT(sg_dark_due(&f), 0); /* exactly the limit: still lit */
  f.now_ms++;
  CHECK_INT(sg_dark_due(&f), 1);
  /* An input after the calm start counts from the input. */
  f.had_input = 1;
  f.last_input_ms = 50000;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms = 50000 + 300000;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms++;
  CHECK_INT(sg_dark_due(&f), 1);
  /* An input before the calm start: from the calm start. */
  f.last_input_ms = 10;
  f.calm_since_ms = 2000000;
  f.now_ms = 2000000 + 300000;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms++;
  CHECK_INT(sg_dark_due(&f), 1);
  /* Each period of the table. */
  f = facts(1, 0, 600);
  f.now_ms = 600001;
  CHECK_INT(sg_dark_due(&f), 1);
  f.now_ms = 600000;
  CHECK_INT(sg_dark_due(&f), 0);
  f = facts(1, 0, 1800);
  f.now_ms = 1800001;
  CHECK_INT(sg_dark_due(&f), 1);
  f.now_ms = 1799999;
  CHECK_INT(sg_dark_due(&f), 0);
  /* A clock that went back (a time after now) is no time passed: lit. */
  f = facts(1, 0, 300);
  f.calm_since_ms = 900000;
  f.now_ms = 100;
  CHECK_INT(sg_dark_due(&f), 0);
}

static void test_quiet(void) {
  /* In the quiet time: more than 30 seconds since the last input, whatever screenOff is (0 included). */
  sg_dark_facts f = facts(1, 1, 0);
  f.had_input = 1;
  f.last_input_ms = 1000;
  f.now_ms = 1000 + SG_DARK_QUIET_MS;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms++;
  CHECK_INT(sg_dark_due(&f), 1);
  f.screen_off_s = 1800;
  CHECK_INT(sg_dark_due(&f), 1);
  /* The calm start does not matter in the quiet time: a screen that just became calm darkens 30 s after the input. */
  f.calm_since_ms = f.now_ms;
  CHECK_INT(sg_dark_due(&f), 1);
  /* No input since the start: dark as soon as it is calm. */
  f.had_input = 0;
  f.last_input_ms = 0;
  f.now_ms = 0;
  f.calm_since_ms = 0;
  CHECK_INT(sg_dark_due(&f), 1);
  /* An input at time 0 is an input: had_input, not the time, says whether there was one. */
  f.had_input = 1;
  CHECK_INT(sg_dark_due(&f), 0);
  f.now_ms = SG_DARK_QUIET_MS + 1u;
  CHECK_INT(sg_dark_due(&f), 1);
  /* A last input after now (a clock that went back): lit. */
  f.last_input_ms = f.now_ms + 5u;
  CHECK_INT(sg_dark_due(&f), 0);
}

static void test_tracker(void) {
  sg_dark d;
  sg_device_settings set;
  memset(&set, 0, sizeof set);
  set.screen_off_s = 300;
  sg_dark_init(&d);
  /* Not calm: lit, and no count runs. */
  CHECK_INT(sg_dark_step(&d, 0, &set, 0), 0);
  CHECK_INT(sg_dark_step(&d, 0, &set, 999999), 0);
  /* Calm from 1000 s. */
  CHECK_INT(sg_dark_step(&d, 1, &set, 1000000), 0);
  /* A new calm answer and views taking turns are no change: calm stays calm, the count is not started again. */
  CHECK_INT(sg_dark_step(&d, 1, &set, 1200000), 0);
  /* A change of settings starts no count again either: to 600 and back keeps the count from 1000 s. */
  set.screen_off_s = 600;
  CHECK_INT(sg_dark_step(&d, 1, &set, 1250000), 0);
  set.screen_off_s = 300;
  CHECK_INT(sg_dark_step(&d, 1, &set, 1300000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 1300001), 1);
  /* To 1800 while dark: lit again (the count from 1000 s is not past 1800 s), and dark at 1000 + 1800 s. */
  set.screen_off_s = 1800;
  CHECK_INT(sg_dark_step(&d, 1, &set, 1400000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 2800001), 1);
  /* To 0: never. */
  set.screen_off_s = 0;
  CHECK_INT(sg_dark_step(&d, 1, &set, 9000000), 0);
  /* The quiet time darkens 30 s after the last input; no input yet, so at once. */
  set.quiet = 1;
  CHECK_INT(sg_dark_step(&d, 1, &set, 9000000), 1);
  /* The input that lights it counts: 30 s from it. */
  sg_dark_input(&d, 9000100);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9000200), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9030100), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9030101), 1);
  /* An input given late with an earlier beginning does not move the last input back. */
  sg_dark_input(&d, 9040000);
  sg_dark_input(&d, 9035000);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9070000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9070001), 1);
  /* Out of the quiet time with 300 s: from the later of the input and the calm start (1000 s), so from the input. */
  set.quiet = 0;
  set.screen_off_s = 300;
  CHECK_INT(sg_dark_step(&d, 1, &set, 9070001), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9340001), 1);
  /* Leaving calm lights the screen at once; coming back starts the count from that moment. */
  CHECK_INT(sg_dark_step(&d, 0, &set, 9400000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9500000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9800000), 0);
  CHECK_INT(sg_dark_step(&d, 1, &set, 9800001), 1);
}

void test_dark(void) {
  test_never_dark_unless_calm();
  test_zero_is_never();
  test_period();
  test_quiet();
  test_tracker();
}
