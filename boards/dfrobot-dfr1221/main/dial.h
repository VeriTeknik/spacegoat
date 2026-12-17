/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The round screen's ground and its boot screen, after Maylo Quota Dial's boot splash (see dial.c). Neither uses a
 * colour of spec/device.md section 10.3: those say how things stand, and the ground says nothing.
 */
#ifndef SG_DIAL_H
#define SG_DIAL_H
#include <stdint.h>

#include "lvgl.h"

/* Draws the ground on LVGL's bottom layer, beneath every screen: a radial gradient and two thin arcs at radius 135,
 * dimmed so that text crossing them stays readable, built once into a 360x360 image in PSRAM. When there is no PSRAM
 * for it the bottom layer stays the plain dark ground it had (the screens stay readable) and the log says so. Call
 * after sg_ui_create, before the first frame. */
void sg_dial_backdrop(lv_display_t *disp);
/* "SpaceGoat" and, under it, the version of this image, on LVGL's top layer for `ms` milliseconds from the moment it is
 * on the glass, with the arcs at full colour, then taken away. Blocks for that long. The first frame sent: the
 * backlight comes on with it. */
void sg_dial_boot(lv_display_t *disp, uint32_t ms);
#endif
