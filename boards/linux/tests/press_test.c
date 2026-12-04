/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "press.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define KIND(call) ((call).kind)

int main(void) {
  sg_press p;

  /* Keyboard: a key acts once, when it goes down. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_FOCUS, 1, 0)) == SG_RAW_FOCUS_NEXT);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_FOCUS, 2, 300)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_FOCUS, 0, 400)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_SELECT, 1, 500)) == SG_RAW_SELECT);
  /* Enter held down for ten seconds is one Enter, and never a hold: only the hold key starts the five seconds. */
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_SELECT, 2, 6000)) == SG_RAW_NONE);
  CHECK(p.down == 0);
  CHECK(KIND(sg_press_tick(&p, 10500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_SELECT, 0, 10600)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_TAP, 1, 11000)) == SG_RAW_TAP);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_OTHER, 1, 11100)) == SG_RAW_NONE);

  /* The hold key: nothing when it goes down, a hold at five seconds, once, nothing on release. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 1000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 5999)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 6000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_tick(&p, 9000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 0, 9100)) == SG_RAW_NONE);
  /* Let go early: nothing at all, also not later. */
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 10000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 0, 14999)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 20000)) == SG_RAW_NONE);

  /* A single button. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_button(&p, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 999)) == SG_RAW_BUTTON_SHORT);
  CHECK(KIND(sg_press_button(&p, 1, 2000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 2, 2500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 2999)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 3000)) == SG_RAW_BUTTON_LONG);
  CHECK(KIND(sg_press_button(&p, 1, 4000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 8999)) == SG_RAW_BUTTON_LONG);
  /* Held for five seconds: a hold while it is still down, and the release chooses nothing. */
  CHECK(KIND(sg_press_button(&p, 1, 10000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 15000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_tick(&p, 15001)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 16000)) == SG_RAW_NONE);
  /* A release without a press (the program started while it was down) is nothing. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_button(&p, 0, 500)) == SG_RAW_NONE);
  /* A clock that went backwards is not a long press. */
  CHECK(KIND(sg_press_button(&p, 1, 5000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 200)) == SG_RAW_BUTTON_SHORT);

  /* A finger: a touch where it was lifted. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, 10, 20, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 12, 24, 100)) == SG_RAW_NONE);
  {
    sg_raw_input up = sg_press_touch(&p, 0, 0, 0, 200);
    CHECK(up.kind == SG_RAW_TOUCH && up.x == 12 && up.y == 24);
  }
  /* Held: a hold at five seconds; lifting after it touches nothing. */
  CHECK(KIND(sg_press_touch(&p, 1, 50, 60, 1000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 6000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_touch(&p, 1, 50, 60, 6500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 7000)) == SG_RAW_NONE);
  /* The next touch is a touch again. */
  CHECK(KIND(sg_press_touch(&p, 1, 5, 5, 8000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 8100)) == SG_RAW_TOUCH);

  /* Five seconds is never a choice, even when nobody looked at the clock while it was held. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_button(&p, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 5000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_touch(&p, 1, 3, 4, 6000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 12000)) == SG_RAW_HOLD);

  /* A device that went away while held pressed nothing. */
  CHECK(KIND(sg_press_button(&p, 1, 9000)) == SG_RAW_NONE);
  sg_press_drop(&p);
  CHECK(KIND(sg_press_tick(&p, 20000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 20001)) == SG_RAW_NONE);

  /* The hold key repeats while it is held; that does not start its five seconds over. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 1000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 2, 3000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 2, 5500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 6000)) == SG_RAW_HOLD);
  /* Released after five seconds without the clock having been asked: still a hold, once. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 0, 6670)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_tick(&p, 9000)) == SG_RAW_NONE);
  /* Exactly five seconds is a hold. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, 1, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 5000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_touch(&p, 1, 1, 1, 10000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 14999)) == SG_RAW_TOUCH);
  /* A second lift is nothing. */
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 15100)) == SG_RAW_NONE);
  /* A second "down" without an "up" (the up was lost) is the same press: it neither starts over nor acts again. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_button(&p, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 5000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_button(&p, 1, 5100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 9000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 9100)) == SG_RAW_NONE);
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_button(&p, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 1, 4000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_button(&p, 0, 4500)) == SG_RAW_BUTTON_LONG);
  /* A finger or the hold key that went away with its device pressed nothing. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, 9, 9, 0)) == SG_RAW_NONE);
  sg_press_drop(&p);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 200)) == SG_RAW_NONE);
  sg_press_drop(&p);
  CHECK(KIND(sg_press_tick(&p, 9000)) == SG_RAW_NONE);

  /* What an input means on a screen (spec/device.md, section 8.1). */
  {
    int focus = 0;
    /* No buttons: only a tap is anything. */
    CHECK(sg_press_meaning(SG_RAW_SELECT, 0, 0, 0, &focus) == SG_IN_NONE);
    CHECK(sg_press_meaning(SG_RAW_FOCUS_NEXT, 0, 0, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_TAP, 0, 0, 0, &focus) == SG_IN_TAP);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_SHORT, 0, 0, 0, &focus) == SG_IN_TAP);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_LONG, 0, 0, 0, &focus) == SG_IN_NONE);
    CHECK(sg_press_meaning(SG_RAW_TOUCH, 0, 0, 0, &focus) == SG_IN_TAP);
    CHECK(sg_press_meaning(SG_RAW_HOLD, 0, 0, 0, &focus) == SG_IN_HOLD);
    /* One button: nowhere for the focus to go; choosing is the primary. */
    CHECK(sg_press_meaning(SG_RAW_FOCUS_NEXT, 1, 0, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_SHORT, 1, 0, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_SELECT, 1, 0, 0, &focus) == SG_IN_PRIMARY);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_LONG, 1, 0, 0, &focus) == SG_IN_PRIMARY);
    CHECK(sg_press_meaning(SG_RAW_TOUCH, 1, 0, 1, &focus) == SG_IN_PRIMARY);
    CHECK(sg_press_meaning(SG_RAW_TOUCH, 1, 0, 2, &focus) == SG_IN_TAP);
    /* Two buttons: the focus starts on the primary and moves there and back. */
    CHECK(sg_press_meaning(SG_RAW_SELECT, 1, 1, 0, &focus) == SG_IN_PRIMARY);
    CHECK(sg_press_meaning(SG_RAW_FOCUS_NEXT, 1, 1, 0, &focus) == SG_IN_NONE && focus == 1);
    CHECK(sg_press_meaning(SG_RAW_SELECT, 1, 1, 0, &focus) == SG_IN_SECONDARY);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_LONG, 1, 1, 0, &focus) == SG_IN_SECONDARY);
    CHECK(sg_press_meaning(SG_RAW_BUTTON_SHORT, 1, 1, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_TOUCH, 1, 1, 2, &focus) == SG_IN_SECONDARY);
    CHECK(sg_press_meaning(SG_RAW_TAP, 1, 1, 0, &focus) == SG_IN_TAP);
    /* A focus left on a button that is not there chooses the primary. */
    focus = 1;
    CHECK(sg_press_meaning(SG_RAW_SELECT, 1, 0, 0, &focus) == SG_IN_PRIMARY);
  }

  /* Where a touch is on the screen, from what the panel reports and the range it reports it in. */
  CHECK(sg_touch_place(200, 200, 3900, 800) == 0);
  CHECK(sg_touch_place(3900, 200, 3900, 800) == 799);
  CHECK(sg_touch_place(2050, 200, 3900, 800) == 399);
  CHECK(sg_touch_place(100, 200, 3900, 800) == 0);    /* outside the range is the edge, not beyond it */
  CHECK(sg_touch_place(4095, 200, 3900, 800) == 799);
  /* A panel mounted the other way round is a range written the other way round. */
  CHECK(sg_touch_place(3900, 3900, 200, 800) == 0);
  CHECK(sg_touch_place(200, 3900, 200, 800) == 799);
  CHECK(sg_touch_place(4095, 3900, 200, 800) == 0);
  CHECK(sg_touch_place(5, 7, 7, 800) == 0);            /* a range with nothing in it places everything at the start */
  {
    /* The range as a person writes it in the configuration: four numbers, x from, x to, y from, y to. */
    int32_t r[4] = {9, 9, 9, 9};
    CHECK(sg_touch_range_parse("200 3900 470 3900", r) == 0 && r[0] == 200 && r[1] == 3900 && r[2] == 470 && r[3] == 3900);
    CHECK(sg_touch_range_parse("  3900   200 3900 470 ", r) == 0 && r[0] == 3900 && r[3] == 470);
    CHECK(sg_touch_range_parse("200 3900 470", r) != 0);
    CHECK(sg_touch_range_parse("200 3900 470 3900 5", r) != 0);
    CHECK(sg_touch_range_parse("200 200 470 3900", r) != 0);   /* nothing between its ends */
    CHECK(sg_touch_range_parse("200 3900 470 470", r) != 0);
    CHECK(sg_touch_range_parse("-1 3900 470 3900", r) != 0);
    CHECK(sg_touch_range_parse("200 3900 470 70000", r) != 0);
    CHECK(sg_touch_range_parse("200 3900 4x0 3900", r) != 0);
    CHECK(sg_touch_range_parse("", r) != 0);
    CHECK(sg_touch_range_parse(NULL, r) != 0);
  }

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
