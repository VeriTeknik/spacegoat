/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The setup network (spec/device.md section 5): the one case in which the device accepts a connection. It exists
 * to receive the name and password of the network the device should join, and nothing else.
 */
#ifndef SG_SETUP_AP_H
#define SG_SETUP_AP_H
#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define SG_SETUP_SSID_MAX 33
#define SG_SETUP_PASS_LEN 12
#define SG_SETUP_WINDOW_S (15 * 60)

typedef struct {
  char ssid[SG_SETUP_SSID_MAX];
  char password[65];
  char lang[3];
} sg_setup_result;

/* Looks for the networks nearby, then opens its own; the form has a button that looks again. `name` and `password` are what the screen shows. `failed` makes the form
 * say that the last network could not be joined. */
esp_err_t sg_setup_open(const char *name, const char *password, bool failed);
/* True once a form was submitted; `out` then holds what was entered. The caller wipes it. */
bool sg_setup_take(sg_setup_result *out);
void sg_setup_close(void);
#endif
