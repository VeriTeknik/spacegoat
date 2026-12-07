/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Keyboards, a single button and touch screens, read from the kernel's input devices (Linux only). */
#ifndef SG_INPUT_EVDEV_H
#define SG_INPUT_EVDEV_H
#include "app.h"

/* `width`, `height`: the display, to place a touch on it. `button_name`: the name of the input device that is the
 * single button (as /proc/bus/input/devices shows it), or NULL: no device is taken for a button by guessing.
 * `touch_name`: the name of an input device that is this display's touch panel although it does not say it is a
 * screen (a resistive panel on SPI does not), or NULL. `touch_range`: for that named panel, the values it reports
 * at the screen's left, right, top and bottom edges, in place of the range the kernel gives; or NULL. */
void sg_input_open(int32_t width, int32_t height, const char *button_name, const char *touch_name, const int32_t *touch_range);
/* At most one input per call; SG_RAW_NONE when there is none. Never waits. Devices that come and go are found. */
sg_raw_input sg_input_poll(void);
/* A different screen is on the glass from now: inputs made before it (a hold aside) are its predecessor's, and are
 * not returned. */
void sg_input_shown(void);
/* The screen was black (the watcher blanked it while the loop stood still) and is drawn again from now. Nothing made
 * before this moment is ever returned, a hold neither: what is still in the kernel's buffer is known by its time
 * stamp, what was already read by the moment it was made, and a key, button or finger still held from before is
 * spent, so its release and its five seconds are nothing. */
void sg_input_blanked(void);
#endif
