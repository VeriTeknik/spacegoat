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
  /* A second finger is a gesture, and a gesture touches nothing: not when both came down in one report, not when
   * it came later, and not when it came in the very report in which the first finger was lifted. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch_report(&p, 1, 5, 5, 1, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch_report(&p, 0, 0, 0, 1, 100)) == SG_RAW_NONE);
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch_report(&p, 1, 5, 5, 0, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch_report(&p, 1, 5, 5, 1, 50)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch_report(&p, 0, 0, 0, 1, 100)) == SG_RAW_NONE);
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch_report(&p, 1, 5, 5, 0, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch_report(&p, 0, 0, 0, 1, 100)) == SG_RAW_NONE);
  /* One finger alone is still a touch. */
  CHECK(KIND(sg_press_touch_report(&p, 1, 5, 5, 0, 200)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch_report(&p, 0, 0, 0, 0, 300)) == SG_RAW_TOUCH);

  {
    /* Inputs made before a screen was on the glass answer the screen that went, and are not taken; a hold is. */
    sg_press_queue q;
    sg_raw_input select = {SG_RAW_SELECT, 0, 0, 0, 0}, touch = {SG_RAW_TOUCH, 7, 8, 0, 0}, hold = {SG_RAW_HOLD, 0, 0, 0, 0};
    int i;
    memset(&q, 0, sizeof q);
    sg_press_queue_push(&q, select, 100);
    sg_press_queue_push(&q, hold, 110);
    sg_press_queue_push(&q, touch, 150);
    sg_press_queue_shown(&q, 120);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_HOLD);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_TOUCH);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_NONE);
    /* Sixteen wait at most; a hold takes the place of the newest. */
    for (i = 0; i < 20; i++) sg_press_queue_push(&q, select, 200 + (uint64_t)i);
    sg_press_queue_push(&q, hold, 300);
    for (i = 0; i < 15; i++) CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_SELECT);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_HOLD);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_NONE);
  }

  {
    /* The screen was black (the loop stood still and its watcher blanked it): nothing made before it was drawn again
     * is taken, a hold neither, also what is read from the kernel only later. */
    sg_press_queue q;
    sg_raw_input select = {SG_RAW_SELECT, 0, 0, 0, 0}, hold = {SG_RAW_HOLD, 0, 0, 0, 0}, touch = {SG_RAW_TOUCH, 7, 8, 0, 0};
    memset(&q, 0, sizeof q);
    sg_press_queue_push(&q, select, 100);
    sg_press_queue_push(&q, hold, 110);
    sg_press_queue_blanked(&q, 200);
    sg_press_queue_push(&q, hold, 150); /* read late, made during the blank */
    sg_press_queue_push(&q, select, 199);
    sg_press_queue_push(&q, touch, 200);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_TOUCH);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_NONE);
    /* A later screen does not bring them back. */
    sg_press_queue_shown(&q, 150);
    sg_press_queue_push(&q, hold, 190);
    CHECK(KIND(sg_press_queue_pop(&q)) == SG_RAW_NONE);
  }
  {
    /* Something held down from before the screen came back is spent: its release, its hold and its five seconds are
     * nothing. What comes down after is a press as any other. */
    memset(&p, 0, sizeof p);
    CHECK(KIND(sg_press_touch(&p, 1, 10, 10, 100)) == SG_RAW_NONE);
    sg_press_void_before(&p, 200);
    CHECK(KIND(sg_press_touch(&p, 1, 10, 10, 250)) == SG_RAW_NONE);
    CHECK(KIND(sg_press_touch(&p, 0, 10, 10, 300)) == SG_RAW_NONE);
    CHECK(KIND(sg_press_touch(&p, 1, 10, 10, 400)) == SG_RAW_NONE);
    sg_press_void_before(&p, 200);
    CHECK(KIND(sg_press_touch(&p, 0, 10, 10, 500)) == SG_RAW_TOUCH);
    memset(&p, 0, sizeof p);
    CHECK(KIND(sg_press_button(&p, 1, 100)) == SG_RAW_NONE);
    sg_press_void_before(&p, 200);
    CHECK(KIND(sg_press_tick(&p, 6000)) == SG_RAW_NONE);
    CHECK(KIND(sg_press_button(&p, 0, 6100)) == SG_RAW_NONE);
    memset(&p, 0, sizeof p);
    CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 1, 100)) == SG_RAW_NONE);
    sg_press_void_before(&p, 200);
    CHECK(KIND(sg_press_keyboard(&p, SG_KEYC_HOLD, 0, 6000)) == SG_RAW_NONE);
    /* Nothing held: nothing to spend, and the next press is not touched. */
    memset(&p, 0, sizeof p);
    sg_press_void_before(&p, 200);
    CHECK(KIND(sg_press_button(&p, 1, 300)) == SG_RAW_NONE);
    CHECK(KIND(sg_press_button(&p, 0, 400)) == SG_RAW_BUTTON_SHORT);
  }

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

  /* A swipe (spec/device.md, section 8.1): 60 pixels or more across, and more across than up or down, before the
   * finger is lifted. Right to left is the next view (primary), left to right the previous one (secondary). */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, 400, 200, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 360, 204, 80)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 330, 210, 160)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 200)) == SG_RAW_SWIPE_NEXT);
  CHECK(sg_press_view_input(SG_RAW_SWIPE_NEXT) == SG_IN_PRIMARY);
  CHECK(KIND(sg_press_touch(&p, 1, 100, 200, 1000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 220, 190, 1200)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 1300)) == SG_RAW_SWIPE_PREV);
  CHECK(sg_press_view_input(SG_RAW_SWIPE_PREV) == SG_IN_SECONDARY);
  /* Exactly 60 is a swipe; 59 is a touch, where the finger was lifted. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 100, 2000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 340, 100, 2100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 2200)) == SG_RAW_SWIPE_NEXT);
  CHECK(KIND(sg_press_touch(&p, 1, 400, 100, 3000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 341, 100, 3100)) == SG_RAW_NONE);
  {
    sg_raw_input up = sg_press_touch(&p, 0, 0, 0, 3200);
    CHECK(up.kind == SG_RAW_TOUCH && up.x == 341 && up.y == 100);
  }
  CHECK(KIND(sg_press_touch(&p, 1, 100, 100, 3300)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 159, 100, 3400)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 3500)) == SG_RAW_TOUCH);
  /* A movement that is more up or down than across is a touch, however long; as much of each is a touch too. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 100, 4000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 320, 190, 4100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 4200)) == SG_RAW_TOUCH);
  CHECK(KIND(sg_press_touch(&p, 1, 400, 100, 4300)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 320, 20, 4400)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 4500)) == SG_RAW_TOUCH);
  /* Only where it started and where it was lifted count: a finger that went across and came back touched. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 100, 5000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 250, 100, 5100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 395, 100, 5200)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 5300)) == SG_RAW_TOUCH);
  /* Five seconds with a finger that drifted a little is a hold, at five seconds, and lifting it is nothing. */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, 400, 200, 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 412, 196, 2500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 5000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 5600)) == SG_RAW_NONE);
  /* Five seconds is a hold even when the finger went far across and the clock was not asked: never a swipe. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 200, 10000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, 200, 200, 14000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 15000)) == SG_RAW_HOLD);
  /* Held past five seconds and then swept across: the hold was reported; lifting is nothing. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 200, 20000)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_tick(&p, 25000)) == SG_RAW_HOLD);
  CHECK(KIND(sg_press_touch(&p, 1, 100, 200, 25500)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 26000)) == SG_RAW_NONE);
  /* A second finger made the touch nothing (the input device spends it): a swipe with it is nothing as well. */
  CHECK(KIND(sg_press_touch(&p, 1, 400, 200, 30000)) == SG_RAW_NONE);
  p.spent = 1;
  CHECK(KIND(sg_press_touch(&p, 1, 300, 200, 30100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 30200)) == SG_RAW_NONE);
  /* A flick, only on a board that asks for it: short, at least flick_px across, twice as far across as up or down.
   * The first three are swipes the DFR1221 missed (24.12.2026), the fourth the widest plain tap measured on it. */
  {
    static const struct {
      int32_t flick_px, dx, dy;
      uint32_t held;
      sg_raw_kind kind;
    } f[] = {
        {15, 17, -3, 47, SG_RAW_SWIPE_PREV},  {15, 25, -1, 67, SG_RAW_SWIPE_PREV}, {15, 47, 9, 169, SG_RAW_SWIPE_PREV},
        {15, -8, 0, 190, SG_RAW_TOUCH},       {15, -15, 0, 250, SG_RAW_SWIPE_NEXT}, {15, -15, 0, 251, SG_RAW_TOUCH},
        {15, -14, 0, 100, SG_RAW_TOUCH},      {15, 20, 10, 100, SG_RAW_SWIPE_PREV}, {15, 20, 11, 100, SG_RAW_TOUCH},
        {15, 20, -11, 100, SG_RAW_TOUCH},     {15, -61, 50, 100, SG_RAW_SWIPE_NEXT}, {15, -61, 0, 900, SG_RAW_SWIPE_NEXT},
        {0, 25, -1, 67, SG_RAW_TOUCH},        {0, 0, 0, 67, SG_RAW_TOUCH},
    };
    unsigned i;
    for (i = 0; i < sizeof f / sizeof f[0]; i++) {
      memset(&p, 0, sizeof p);
      p.flick_px = f[i].flick_px;
      CHECK(KIND(sg_press_touch(&p, 1, 200, 200, 1000)) == SG_RAW_NONE);
      CHECK(KIND(sg_press_touch(&p, 1, 200 + f[i].dx, 200 + f[i].dy, 1000 + f[i].held - 10)) == SG_RAW_NONE);
      CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 1000 + f[i].held)) == f[i].kind);
      /* Kept from one finger to the next, and when a touch is dropped. */
      sg_press_drop(&p);
      CHECK(p.flick_px == f[i].flick_px);
    }
  }
  /* Lifted in less than 100 ms, a flick goes less far: the first two are swipes the DFR1221 missed at 15 pixels, the
   * next the widest plain taps measured on it. From 100 ms on it is flick_px again. */
  {
    static const struct {
      int32_t dx, dy;
      uint32_t held;
      sg_raw_kind kind;
    } f[] = {
        {-10, 1, 46, SG_RAW_SWIPE_NEXT}, {-13, 1, 69, SG_RAW_SWIPE_NEXT}, {-2, -3, 85, SG_RAW_TOUCH}, {-8, 0, 190, SG_RAW_TOUCH},
        {8, 4, 99, SG_RAW_SWIPE_PREV},   {8, 5, 99, SG_RAW_TOUCH},        {7, 0, 99, SG_RAW_TOUCH},   {14, 0, 100, SG_RAW_TOUCH},
        {15, 0, 100, SG_RAW_SWIPE_PREV}, {0, 0, 23, SG_RAW_TOUCH},
    };
    unsigned i;
    for (i = 0; i < sizeof f / sizeof f[0]; i++) {
      memset(&p, 0, sizeof p);
      p.flick_px = 15;
      p.flick_quick_px = 8;
      CHECK(KIND(sg_press_touch(&p, 1, 200, 200, 1000)) == SG_RAW_NONE);
      CHECK(KIND(sg_press_touch(&p, 1, 200 + f[i].dx, 200 + f[i].dy, 1000 + f[i].held - 10)) == SG_RAW_NONE);
      CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 1000 + f[i].held)) == f[i].kind);
    }
  }
  /* A resistive panel reports in its own units: the swipe is measured in the pixels they are placed at. On an 800
   * pixel screen whose panel spans 200 to 3900, 270 units across are 59 pixels (a touch), 290 are 63 (a swipe). */
  memset(&p, 0, sizeof p);
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2270, 200, 3900, 800), sg_touch_place(2000, 470, 3900, 480), 0)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2000, 200, 3900, 800), sg_touch_place(2000, 470, 3900, 480), 100)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 200)) == SG_RAW_TOUCH);
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2290, 200, 3900, 800), sg_touch_place(2000, 470, 3900, 480), 300)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2000, 200, 3900, 800), sg_touch_place(2000, 470, 3900, 480), 400)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 500)) == SG_RAW_SWIPE_NEXT);
  /* The same panel mounted the other way round: the same movement of the finger is the other direction. */
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2290, 3900, 200, 800), 100, 600)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 1, sg_touch_place(2000, 3900, 200, 800), 100, 700)) == SG_RAW_NONE);
  CHECK(KIND(sg_press_touch(&p, 0, 0, 0, 800)) == SG_RAW_SWIPE_PREV);

  /* What turns the views while they turn: primary is the next view, secondary the previous one. A key or a button
   * that chooses is the next view; the key that moves the focus to the secondary button on the other screens (Tab,
   * the arrows) is the previous one; a touch, a tap, a short press and a hold are not a turn. */
  CHECK(sg_press_view_input(SG_RAW_SELECT) == SG_IN_PRIMARY);
  CHECK(sg_press_view_input(SG_RAW_BUTTON_LONG) == SG_IN_PRIMARY);
  CHECK(sg_press_view_input(SG_RAW_FOCUS_NEXT) == SG_IN_SECONDARY);
  CHECK(sg_press_view_input(SG_RAW_TOUCH) == SG_IN_NONE);
  CHECK(sg_press_view_input(SG_RAW_TAP) == SG_IN_NONE);
  CHECK(sg_press_view_input(SG_RAW_BUTTON_SHORT) == SG_IN_NONE);
  CHECK(sg_press_view_input(SG_RAW_HOLD) == SG_IN_NONE);
  CHECK(sg_press_view_input(SG_RAW_NONE) == SG_IN_NONE);
  /* On any other screen a swipe is nothing: it never answers a question, not even where a button is. */
  {
    int focus = 0;
    CHECK(sg_press_meaning(SG_RAW_SWIPE_NEXT, 1, 1, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_SWIPE_PREV, 1, 1, 0, &focus) == SG_IN_NONE && focus == 0);
    CHECK(sg_press_meaning(SG_RAW_SWIPE_NEXT, 0, 0, 0, &focus) == SG_IN_NONE);
  }
  /* Every input says when its press began (spec/device.md 8.1: a committing button waits for a press that began after
   * its guard): a key when it went down, a button and a finger when they came down, not when they were lifted. */
  {
    sg_press k, b, f;
    sg_raw_input in;
    memset(&k, 0, sizeof k);
    memset(&b, 0, sizeof b);
    memset(&f, 0, sizeof f);
    in = sg_press_keyboard(&k, SG_KEYC_SELECT, 1, 1234);
    CHECK(in.kind == SG_RAW_SELECT && in.down_ms == 1234);
    (void)sg_press_button(&b, 1, 2000);
    in = sg_press_button(&b, 0, 2300);
    CHECK(in.kind == SG_RAW_BUTTON_SHORT && in.down_ms == 2000);
    (void)sg_press_button(&b, 1, 3000);
    in = sg_press_button(&b, 0, 4500);
    CHECK(in.kind == SG_RAW_BUTTON_LONG && in.down_ms == 3000);
    (void)sg_press_touch(&f, 1, 50, 60, 5000);
    (void)sg_press_touch(&f, 1, 52, 61, 5400);
    in = sg_press_touch(&f, 0, 52, 61, 5900);
    CHECK(in.kind == SG_RAW_TOUCH && in.down_ms == 5000);
    (void)sg_press_touch(&f, 1, 200, 60, 7000);
    (void)sg_press_touch(&f, 1, 100, 60, 7200);
    in = sg_press_touch(&f, 0, 100, 60, 7300);
    CHECK(in.kind == SG_RAW_SWIPE_NEXT && in.down_ms == 7000);
    /* Through the queue as it was made. */
    {
      sg_press_queue q;
      sg_raw_input t = {SG_RAW_TOUCH, 7, 8, 8800, 0};
      memset(&q, 0, sizeof q);
      sg_press_queue_push(&q, t, 9000);
      CHECK(sg_press_queue_pop(&q).down_ms == 8800);
    }
  }

  /* Rereview 12 of 37: after a suspend the loop's clock runs 1000.4 ms ahead, and each clock is read in whole
   * milliseconds. Enter goes down at 5000.1 on the presses' clock (5000); the moved focus is presented at 5000.2
   * (6000.6 on the loop's: 6000); the next turn reads 5033.8 and 6034.2 (5033, 6034). Moved to the loop's clock the
   * press must not land after the millisecond of the presentation. */
  {
    sg_press_clocks c;
    uint64_t at;
    memset(&c, 0, sizeof c);
    CHECK(!sg_press_clocks_turn(&c, 6000, 5000));
    CHECK(!sg_press_clocks_turn(&c, 6034, 5033));
    CHECK(sg_press_clocks_down(&c, 6034, 5033, 5000, &at) == 0 && at <= 6000);
    CHECK(sg_press_focus_refuses(SG_RAW_SELECT, 0, 6000, at, 6034));
    /* On the presses' own clock, as the app compares it: the same millisecond, refused. */
    CHECK(sg_press_focus_refuses(SG_RAW_SELECT, 0, 5000, 5000, 5033));
    /* The guard of a committing button, counted from 6000 (the screen presented at 6000.6): a press at 5699.7 on the
     * presses' clock (5699) is 699.5 ms after it, too soon. The turn reads 5733.8 and 6734.2. */
    CHECK(!sg_press_clocks_turn(&c, 6734, 5733));
    CHECK(sg_press_clocks_down(&c, 6734, 5733, 5699, &at) == 0 && sg_commit_too_soon(6000, at));
  }
  /* A press timed on a clock that stands still while the machine sleeps, moved to the loop's clock, which does not. */
  {
    sg_press_clocks c;
    uint64_t at;
    memset(&c, 0, sizeof c);
    /* The question is on the glass at 10000 on both clocks (the loop's runs 5000 ahead from boot). */
    CHECK(!sg_press_clocks_turn(&c, 15000, 10000));
    CHECK(!sg_press_clocks_turn(&c, 15033, 10033));
    /* A finger on "erase" 200 ms after it appeared, lifted at 10250, and the turn comes at once: 200 ms after, less the
     * millisecond the two clocks' readings may differ by. */
    CHECK(sg_press_clocks_down(&c, 15251, 10251, 10200, &at) == 0 && at == 15199);
    CHECK(sg_commit_too_soon(15000, at));
    /* The same finger, and the machine sleeps two seconds before the turn reads it: not taken at all. Moved by how
     * long ago it began, it would seem to have begun 2.2 s after the question, past the guard. */
    CHECK(sg_press_clocks_turn(&c, 17251, 10251));
    CHECK(sg_press_clocks_down(&c, 17251, 10251, 10200, &at) == -1);
    /* Not the next turn either, nor its release a little later: it began before the sleep. */
    CHECK(!sg_press_clocks_turn(&c, 17284, 10284));
    CHECK(sg_press_clocks_down(&c, 17284, 10284, 10200, &at) == -1);
    /* A press begun after the sleep is taken, at its moment on the loop's clock (a millisecond early, as above). */
    CHECK(sg_press_clocks_down(&c, 17400, 10400, 10300, &at) == 0 && at == 17299);
    /* Not known when it began: 0. A clock read a millisecond apart is no sleep. */
    CHECK(sg_press_clocks_down(&c, 17400, 10400, 0, &at) == 0 && at == 0);
    CHECK(!sg_press_clocks_turn(&c, 17434, 10433));
    CHECK(!sg_press_clocks_turn(&c, 17466, 10466));
  }

  /* Rereview 8 of 37: an input in the turn the board's own screen leaves the glass is that screen's. */
  CHECK(sg_press_board_screen_had_it(1, 0));
  /* Enter and the one button's long press choose by the focus; nothing else does. */
  CHECK(sg_press_selects_by_focus(SG_RAW_SELECT));
  CHECK(sg_press_selects_by_focus(SG_RAW_BUTTON_LONG));
  CHECK(!sg_press_selects_by_focus(SG_RAW_TOUCH));
  CHECK(!sg_press_selects_by_focus(SG_RAW_FOCUS_NEXT));
  CHECK(!sg_press_selects_by_focus(SG_RAW_TAP));
  /* A selection by the focus waits for the moved focus, and takes no press begun before it was on the glass. */
  CHECK(sg_press_focus_refuses(SG_RAW_SELECT, 1, 0, 0, 5000));
  CHECK(sg_press_focus_refuses(SG_RAW_SELECT, 0, 5000, 4999, 6000));
  CHECK(sg_press_focus_refuses(SG_RAW_BUTTON_LONG, 0, 5000, 3000, 6000));
  /* Rereview 11 of 37: begun in the millisecond the frame was presented (5000.1 down, 5000.8 shown) may be before it. */
  CHECK(sg_press_focus_refuses(SG_RAW_SELECT, 0, 5000, 5000, 6000));
  CHECK(sg_press_focus_refuses(SG_RAW_BUTTON_LONG, 0, 5000, 5000, 6000));
  CHECK(!sg_press_focus_refuses(SG_RAW_SELECT, 0, 5000, 5001, 6000));
  CHECK(!sg_press_focus_refuses(SG_RAW_BUTTON_LONG, 0, 5000, 5001, 6000));
  CHECK(!sg_press_focus_refuses(SG_RAW_SELECT, 0, 5000, 0, 6000));
  CHECK(!sg_press_focus_refuses(SG_RAW_TOUCH, 1, 5000, 3000, 6000));
  CHECK(sg_press_board_screen_had_it(0, 1));
  CHECK(sg_press_board_screen_had_it(1, 1));
  CHECK(!sg_press_board_screen_had_it(0, 0));

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
