/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* What LVGL says, written to standard error as it comes. A line at error level is also counted and starts with
 * SG_LVGL_ERROR_PREFIX: a test fails on it, and on a device the journal can be searched for it. */
#ifndef SG_LVGL_LOG_H
#define SG_LVGL_LOG_H

#define SG_LVGL_ERROR_PREFIX "lvgl-error "

/* After lv_init. */
void sg_lvgl_log_start(void);
/* The lines at error level (or above) LVGL has said since the program started. */
unsigned sg_lvgl_errors(void);

#endif
