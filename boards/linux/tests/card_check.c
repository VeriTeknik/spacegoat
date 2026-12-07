/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * card_check: says whether a card body would be taken, as the device reads it. For the tests only; not installed.
 *   printf '%s' "$body" | card_check
 * One line feed at the end of the input is not part of the body (sg-card --print ends its body with one).
 * Exit: 0 sg_card_parse and sg_view_from_card both take it, 1 they do not (a body longer than a card can be included).
 */
#include <stdio.h>

#include "sg/core.h"

int main(void) {
  static char body[SG_CARD_BODY_MAX + 3];
  static sg_card card;
  static sg_view view;
  size_t n = fread(body, 1, sizeof body - 1, stdin);
  if (n > 0 && body[n - 1] == '\n') n--;
  if (n > SG_CARD_BODY_MAX) return 1;
  body[n] = 0;
  if (sg_card_parse(body, n, &card) != 0) return 1;
  if (sg_view_from_card(body, n, "check", &view) != 0 || !sg_view_ok(&view)) return 1;
  return 0;
}
