/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of when the screen goes dark (../main/sleep_rule.c, plan Review Focus 1 and 2): only while the status is
 * calm and no alert frame, pairing, setup network, menu or question is up, and only after the limit; a level that
 * leaves calm lights it again without a touch; and the touch that wakes a dark screen does nothing else.
 * Build: from boards/dfrobot-dfr1221,
 *   cc -std=c11 -Wall -Werror -I main tests/sleep_rule_test.c main/sleep_rule.c -o /tmp/sleep_rule_test && /tmp/sleep_rule_test
 */
/* The checks are asserts: never compiled away. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>

#include "sleep_rule.h"

int main(void) {
  sg_sleep_facts calm = {1, 0, 0, 0, 0};
  assert(sg_sleep_due(&calm, 600000, 600000));
  assert(!sg_sleep_due(&calm, 599999, 600000));
  sg_sleep_facts f = calm; f.calm = 0;          assert(!sg_sleep_due(&f, 9000000, 600000)); /* Review Focus 2 */
  f = calm; f.alert_frame = 1;                  assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.pairing = 1;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.setup_or_menu = 1;                assert(!sg_sleep_due(&f, 9000000, 600000));
  f = calm; f.confirm = 1;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  assert(sg_sleep_wake_eats_touch(1));          /* Review Focus 1 */
  assert(!sg_sleep_wake_eats_touch(0));
  /* Not a fact the rule knows of: anything but 0 counts as true, so a fact set to 2 keeps the screen lit too. */
  f = calm; f.confirm = 2;                      assert(!sg_sleep_due(&f, 9000000, 600000));
  /* No facts at all is not calm. */
  assert(!sg_sleep_due(NULL, 9000000, 600000));
  printf("sleep_rule_test: ok\n");
  return 0;
}
