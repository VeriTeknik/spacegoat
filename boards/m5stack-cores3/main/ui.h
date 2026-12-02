/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_UI_H
#define SG_UI_H
#include <stdbool.h>
#include <stdint.h>

#include "sg/core.h"
#include "sg_strings.h"

typedef enum { SG_TONE_READY, SG_TONE_PAIRED, SG_TONE_ERROR } sg_tone;

#ifdef __cplusplus
extern "C" {
#endif
void sg_ui_init(bool dev_mode, sg_lang lang);
void sg_ui_set_lang(sg_lang lang);
/* A title and a paragraph. */
void sg_ui_message(sg_text title, sg_text body);
/* The pairing screen: the code in two groups of four, the whole fingerprint, the time left (-1: unknown), and a
 * status line (SG_T_COUNT: none). Nothing here is ever printed to the console. */
void sg_ui_pairing(const char *code, const char *fingerprint, int32_t remaining_s, sg_text status);
void sg_ui_tone(sg_tone tone);
typedef enum { SG_TOUCH_NONE, SG_TOUCH_HOLD, SG_TOUCH_PRIMARY, SG_TOUCH_SECONDARY } sg_touch;
/* The setup network screen: its name and password as text and as a QR code a phone can scan, and the reset button
 * (SG_TOUCH_PRIMARY). `failed`: the last network could not be joined. */
void sg_ui_setup(const char *name, const char *password, bool failed);
/* "Reset this device?" with yes (SG_TOUCH_PRIMARY) and cancel (SG_TOUCH_SECONDARY). */
void sg_ui_confirm_reset(void);
/* Reads the touch panel; call often. SG_TOUCH_HOLD: the screen was held for 5 seconds. PRIMARY and SECONDARY are
 * taps on the buttons of the screen last drawn, if it has any. */
sg_touch sg_ui_poll(void);
#ifdef __cplusplus
}
#endif
#endif
