/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sleep_rule.h"

#include <stddef.h>

int sg_sleep_due(const sg_sleep_facts *f, uint64_t idle_ms, uint64_t limit_ms) {
  if (!f || !f->calm) return 0;
  if (f->alert_frame || f->pairing || f->setup_or_menu || f->confirm) return 0;
  return idle_ms >= limit_ms;
}

int sg_sleep_wake_eats_touch(int was_dark) { return was_dark != 0; }
