/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The touch controller (CST816 family, I2C 0x15), read by polling. */
#ifndef SG_TOUCH_H
#define SG_TOUCH_H
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/* Resets the controller and opens the I2C bus to it. */
esp_err_t sg_touch_start(void);
/* One reading. `down`: a finger is on the glass; `x` and `y` (0 to 359, panel pixels) are set only then. False on an
 * I2C error (a controller in its low-power state does not answer) or a point outside the panel; nothing is logged. */
bool sg_touch_read(bool *down, int32_t *x, int32_t *y);
#endif
