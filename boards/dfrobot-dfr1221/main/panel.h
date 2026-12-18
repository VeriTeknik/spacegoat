/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The 360x360 round panel (ST77916 on QSPI) as an LVGL display, and its backlight. */
#ifndef SG_PANEL_H
#define SG_PANEL_H
#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#define SG_PANEL_SIDE 360

/* Brings up the bus, the panel and an LVGL display of SG_PANEL_SIDE square, RGB565. LVGL draws into two partial
 * buffers of SG_PANEL_SIDE x 36 lines in internal DMA memory; the bytes are swapped for the panel in the flush. The
 * backlight stays off until the first frame has been sent whole. lv_init must have been called. Stops the program
 * (ESP_ERROR_CHECK) when the panel cannot be brought up: without it there is nothing to show a fault on. */
lv_display_t *sg_panel_start(void);
/* 0 (off) to 255. Before the first frame only remembered, and set when the frame is on the panel. */
void sg_panel_backlight(uint8_t level);
/* Returns once every buffer LVGL has handed to the panel has been sent to it, 100 ms at most: after lv_refr_now, the
 * frame is on the glass then. True when all was sent; false when the 100 ms ran out first (not known to be there). */
bool sg_panel_wait_sent(void);
#endif
