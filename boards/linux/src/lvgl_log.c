/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "lvgl_log.h"

#include <stdio.h>

#include "lvgl.h"

/* LVGL draws and logs on the loop's thread only (LV_OS_NONE). */
static unsigned errors;

static void say(lv_log_level_t level, const char *text) {
  /* Above error there is only LV_LOG_USER, which nothing here calls: counted too, rather than missed. */
  if (level >= LV_LOG_LEVEL_ERROR) {
    errors++;
    fputs(SG_LVGL_ERROR_PREFIX, stderr);
  }
  fputs(text, stderr);
}

void sg_lvgl_log_start(void) { lv_log_register_print_cb(say); }

unsigned sg_lvgl_errors(void) { return errors; }
