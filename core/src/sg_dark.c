/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * When the screen goes dark (spec/device.md 8.5). One rule for every board that can turn its screen's light off: the
 * board says whether the screen is calm and when the person last did something; the core says dark or lit.
 */
#include <string.h>

#include "sg/core.h"

/* Whether more than `limit_ms` passed from `since_ms` to `now_ms`; a `since_ms` after `now_ms` is no time passed. */
static int past(uint64_t since_ms, uint64_t now_ms, uint64_t limit_ms) {
  return now_ms > since_ms && now_ms - since_ms > limit_ms;
}

int sg_dark_due(const sg_dark_facts *f) {
  uint64_t from;
  if (!f || !f->calm) return 0;
  if (f->quiet) return !f->had_input || past(f->last_input_ms, f->now_ms, SG_DARK_QUIET_MS);
  /* 0 is never: a calm screen does not darken by itself. */
  if (f->screen_off_s == 0) return 0;
  from = f->calm_since_ms;
  if (f->had_input && f->last_input_ms > from) from = f->last_input_ms;
  return past(from, f->now_ms, (uint64_t)f->screen_off_s * 1000u);
}

void sg_dark_init(sg_dark *d) { memset(d, 0, sizeof *d); }

void sg_dark_input(sg_dark *d, uint64_t began_ms) {
  if (!d->had_input || began_ms > d->last_input_ms) d->last_input_ms = began_ms;
  d->had_input = 1;
}

int sg_dark_step(sg_dark *d, int calm, const sg_device_settings *settings, uint64_t now_ms) {
  static const sg_device_settings defaults;
  sg_dark_facts f;
  if (!settings) settings = &defaults;
  if (calm && !d->calm) d->calm_since_ms = now_ms;
  d->calm = calm ? 1 : 0;
  f.calm = d->calm;
  f.quiet = settings->quiet;
  f.screen_off_s = settings->screen_off_s;
  f.had_input = d->had_input;
  f.last_input_ms = d->last_input_ms;
  f.calm_since_ms = d->calm_since_ms;
  f.now_ms = now_ms;
  return sg_dark_due(&f);
}
