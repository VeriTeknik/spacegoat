/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The touch controller (CST816 family, I2C 0x15), read by polling. */
#ifndef SG_TOUCH_H
#define SG_TOUCH_H
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "sdkconfig.h"

/* Resets the controller and opens the I2C bus to it. May be called again after it failed: what the last call opened is
 * closed first. It does not talk to the controller (readings say whether it answers). */
esp_err_t sg_touch_start(void);
/* One reading. `down`: a finger is on the glass; `x` and `y` (0 to 359, panel pixels) are set only then. False on an
 * I2C error (a controller in its low-power state does not answer) or a point outside the panel; nothing is logged. */
bool sg_touch_read(bool *down, int32_t *x, int32_t *y);
/* The controller's auto-sleep off (`awake`: it answers every reading) or on (it sleeps when untouched, and a touch
 * wakes it), then read back: ESP_OK only when the register reads back as written; the I2C error, or
 * ESP_ERR_INVALID_RESPONSE when it reads back otherwise. Nothing is logged here: the caller logs (sg_touch_keeper). */
esp_err_t sg_touch_set_awake(bool awake);
#if CONFIG_SG_DEV_INPUT_TRACE
/* Development only: why readings failed since the last call (an I2C error, the last one's code; a point outside the
 * panel), and the counts start again. */
void sg_touch_trace_take(unsigned *bus_errors, esp_err_t *last_bus_error, unsigned *outside);
/* Why the last reading failed: an I2C error's code, or ESP_ERR_INVALID_SIZE for a point outside the panel. */
esp_err_t sg_touch_trace_last(void);
#endif
#endif
