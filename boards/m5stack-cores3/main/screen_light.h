/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * When this board's screen is dark (spec/device.md 8.5), as pure steps the host checks (tests/screen_light_test.c).
 * The rule is the core's (sg_dark): the quiet time's 30 seconds and the period of `screenOff`, 0 being never. What is
 * this board's: which of its screens are calm, and that a touch on a dark screen only lights it. app_main.c applies
 * the result with the backlight (ui.cpp, sg_ui_light) and draws nothing while it is dark.
 */
#ifndef SG_SCREEN_LIGHT_H
#define SG_SCREEN_LIGHT_H
#include <stdint.h>

#include "sg/core.h"

typedef struct {
  sg_dark rule;
  uint8_t dark; /* the light is off, by the last decision */
} sg_light;

typedef enum {
  SG_LIGHT_LIT,        /* lit, as it was: draw as usual */
  SG_LIGHT_LIGHTS,     /* was dark, lights now: draw the whole screen, then turn the light on */
  SG_LIGHT_GOES_DARK,  /* was lit, goes dark now: turn the light off, draw nothing */
  SG_LIGHT_DARK        /* stays dark: draw nothing */
} sg_light_turn;

static inline void sg_light_init(sg_light *l) {
  sg_dark_init(&l->rule);
  l->dark = 0;
}

/* Calm (8.5) on this board: the flow's status screen with a status of level calm. The flow hands out that screen only
 * for a status read within its 60 seconds, of a confirmed company, with no question of its own in front of it; a calm
 * status has no alert frame. `covered`: one of the board's own screens stands on the glass in place of the flow's (the
 * setup network, or the offline screen the guard drew while the loop waited). This board reads no card port and no
 * menu stands over the status screen, so nothing else can stand in front of it. */
static inline int sg_light_calm(const sg_flow_view *v, int covered) {
  return !covered && v->screen == SG_SCREEN_STATUS && v->status != NULL && v->status->level == SG_LEVEL_CALM;
}

/* A new touch, one that began at `began_ms`: every touch is an input from when it began (8.5), the one that lights a
 * dark screen included. A finger that stays down is not a new touch and is not given here: it lights nothing, and a
 * screen that went dark under it stays dark until it lifts and a new touch comes. Returns 1 when the screen is dark:
 * the touch is the waking one, and is nothing else until it lifts (the board drops it: no tap, no hold). The screen
 * stays dark until the next sg_light_judge, which then lights it (SG_LIGHT_LIGHTS). */
static inline int sg_light_touch(sg_light *l, uint64_t began_ms) {
  sg_dark_input(&l->rule, began_ms);
  return l->dark;
}

/* Judged again, once a turn, on the screen the flow hands out and the settings in force (sg_flow_settings). A change
 * of settings or a new calm answer starts no count again (the core keeps when the screen became calm). */
static inline sg_light_turn sg_light_judge(sg_light *l, int calm, const sg_device_settings *settings, uint64_t now_ms) {
  const int was = l->dark;
  l->dark = sg_dark_step(&l->rule, calm, settings, now_ms) ? 1 : 0;
  if (l->dark) return was ? SG_LIGHT_DARK : SG_LIGHT_GOES_DARK;
  return was ? SG_LIGHT_LIGHTS : SG_LIGHT_LIT;
}
#endif
