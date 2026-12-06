/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* What LVGL says, written to standard error as it comes. A line at error level is also counted and starts with
 * SG_LVGL_ERROR_PREFIX: a test fails on it, and on a device the journal can be searched for it. */
#ifndef SG_LVGL_LOG_H
#define SG_LVGL_LOG_H

#include "lvgl.h"

#define SG_LVGL_ERROR_PREFIX "lvgl-error "

/* LVGL's log callback. It is named in lv_conf.h (LV_LOG_PRINT_CB), so it is in place from the first thing lv_init
 * does: a callback registered after lv_init misses what lv_init says, and one registered before is wiped by it. */
void sg_lvgl_log_print(lv_log_level_t level, const char *text);
/* The lines at error level (or above) LVGL has said since the program started. */
unsigned sg_lvgl_errors(void);

#endif
