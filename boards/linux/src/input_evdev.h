/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Keyboards, a single button and touch screens, read from the kernel's input devices (Linux only). */
#ifndef SG_INPUT_EVDEV_H
#define SG_INPUT_EVDEV_H
#include "app.h"

/* `width`, `height`: the display, to place a touch on it. `button_name`: the name of the input device that is the
 * single button (as /proc/bus/input/devices shows it), or NULL: no device is taken for a button by guessing. */
void sg_input_open(int32_t width, int32_t height, const char *button_name);
/* At most one input per call; SG_RAW_NONE when there is none. Never waits. Devices that come and go are found. */
sg_raw_input sg_input_poll(void);
#endif
