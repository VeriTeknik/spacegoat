/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "lvgl_log.h"

#include <stdio.h>

#include "lvgl.h"

/* LVGL draws and logs on the loop's thread only (LV_OS_NONE). */
static unsigned errors;

void sg_lvgl_log_print(lv_log_level_t level, const char *text) {
  /* Above error there is only LV_LOG_USER, which nothing here calls: counted too, rather than missed. */
  int error = level >= LV_LOG_LEVEL_ERROR;
  if (error) errors++;
  /* One write for the whole line, so that a line is never split by another writer's. */
  fprintf(stderr, "%s%s", error ? SG_LVGL_ERROR_PREFIX : "", text);
}

unsigned sg_lvgl_errors(void) { return errors; }
