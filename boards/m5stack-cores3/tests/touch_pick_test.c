/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of what a click answers (../main/touch_pick.h, CodeRabbit on 37, ui.cpp:696): the guard holds back only a
 * button that commits. Cancel pressed 200 ms after the reset question appeared and lifted at 900 ms is taken, as is
 * "not my company?"; erase, "correct" and pair again pressed that early are not, whenever they are lifted.
 * Build: from boards/m5stack-cores3,
 *   cc -Wall -Wextra -Werror -I main -I ../common -I ../../core/include tests/touch_pick_test.c -o /tmp/touch_pick_test
 */
#include <stdio.h>

#include "touch_pick.h"

static int failures, checks;

#define CHECK(name, cond)                                                \
  do {                                                                   \
    checks++;                                                            \
    if (!(cond)) {                                                       \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                        \
    }                                                                    \
  } while (0)

int main(void) {
  /* The question was drawn at 10 s; its guard ends 700 ms later. */
  const int64_t shown = 10000000, guard = shown + 700000, early = shown + 200000, late = shown + 800000;
  /* The reset question and the company question: cancel / "not my company?" on the left commit nothing, erase /
   * "correct" on the right commit. */
  CHECK("cancel pressed early is taken", sg_touch_pick(true, false, false, true, early, guard) == SG_TOUCH_PRIMARY);
  CHECK("erase pressed early is not", sg_touch_pick(false, false, true, true, early, guard) == SG_TOUCH_NONE);
  CHECK("erase pressed after the guard is", sg_touch_pick(false, false, true, true, late, guard) == SG_TOUCH_SECONDARY);
  CHECK("erase pressed at the guard's end is", sg_touch_pick(false, false, true, true, guard, guard) == SG_TOUCH_SECONDARY);
  /* Refused: pair again (left) commits, there is no right button. */
  CHECK("pair again pressed early is not", sg_touch_pick(true, true, false, false, early, guard) == SG_TOUCH_NONE);
  CHECK("pair again after the guard is", sg_touch_pick(true, true, false, false, late, guard) == SG_TOUCH_PRIMARY);
  /* A tap on no button commits nothing either. */
  CHECK("a tap on no button is taken", sg_touch_pick(false, false, false, true, early, guard) == SG_TOUCH_TAP);
  printf("touch_pick_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
