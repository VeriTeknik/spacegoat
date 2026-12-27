/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "t.h"

int t_failed = 0;
int t_checked = 0;

int main(void) {
  test_encode();
  test_identity();
  test_pairing();
  test_enroll();
  test_status_parse();
  test_status();
  test_flow();
  test_view();
  test_hubviews();
  test_cards();
  test_cardnet();
  test_rotation();
  test_shapes();
  test_face();
  test_release();
  test_dark();
  printf("%d checks, %d failed\n", t_checked, t_failed);
  return t_failed ? 1 : 0;
}
