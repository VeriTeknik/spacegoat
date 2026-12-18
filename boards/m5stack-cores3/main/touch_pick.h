/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * What a click on the screen answers (ui.cpp, sg_ui_poll), as a pure step the host checks (tests/touch_pick_test.c).
 * Only a button that commits something (erase, "correct", pair again) waits out the guard of its screen: a press that
 * began before `taps_from_us` (the moment the screen was drawn and its guard) does not reach it. A button that commits
 * nothing (cancel, "not my company?") and a tap on no button are taken at once (core.h, SG_FLOW_COMMIT_GUARD_MS).
 */
#ifndef SG_TOUCH_PICK_H
#define SG_TOUCH_PICK_H
#include <stdbool.h>
#include <stdint.h>

#include "ui.h"

static inline sg_touch sg_touch_pick(bool on_primary, bool primary_commits, bool on_secondary, bool secondary_commits,
                                     int64_t from_us, int64_t taps_from_us) {
  const bool early = from_us < taps_from_us;
  if (on_primary) return primary_commits && early ? SG_TOUCH_NONE : SG_TOUCH_PRIMARY;
  if (on_secondary) return secondary_commits && early ? SG_TOUCH_NONE : SG_TOUCH_SECONDARY;
  return SG_TOUCH_TAP;
}
#endif
