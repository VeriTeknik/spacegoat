/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The display's configuration file, read from its text: what each line says, kept apart until the whole file was read
 * so that a file that is refused changes nothing. Opening the file and deciding whether it may be believed is the
 * program's (main_drm.c). */
#ifndef SG_CONFIG_H
#define SG_CONFIG_H
#include <stddef.h>
#include <stdint.h>

#include "hub.h"
#include "sg_strings.h"

/* The largest file that is read. */
#define SG_CONFIG_MAX 4096

typedef struct {
  sg_hub_config hub;
  sg_lang lang;
  char sound[64], button[96], touch[96];
  int32_t touch_range[4];
  int have_touch_range;
  char views[SG_ROTATION_LINE_MAX + 1]; /* as written; the loop reads it, and says so once when it cannot */
  int have_views;
} sg_settings;

/* `out` all zero before. 0 when the text holds a hub address that fits; -1 when the file is refused: no hub, a value
 * too long for its place, a byte 0 anywhere, or more than SG_CONFIG_MAX bytes. What is wrong with a line that is
 * dropped (not the file) is said on standard error. */
int sg_config_parse(const char *text, size_t len, sg_settings *out);
#endif
