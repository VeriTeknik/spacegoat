/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_UI_H
#define SG_UI_H
#include <stdbool.h>
#include <stdint.h>

#include "sg/core.h"
#include "sg_strings.h"

typedef enum { SG_SOUND_READY, SG_SOUND_PAIRED, SG_SOUND_ERROR, SG_SOUND_CRITICAL, SG_SOUND_RECOVERED, SG_SOUND_REMINDER } sg_sound;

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
/* A sound, at `loudness` (spec/device.md 7.8): SG_LOUDNESS_OFF makes none, the others set the speaker's volume first
 * (low 30, normal 90, high 180 of M5Unified's 0..255). Every sound of the board passes the gate this way: the flow's
 * (sg_flow_take_tones) and the board's own, with the loudness sg_flow_sound gives. */
void sg_ui_tone(sg_sound tone, sg_loudness loudness);
/* The screen's light (spec/device.md 8.5): on is the backlight at 160, off is 0 and the picture is not seen. Changes
 * the backlight only when it is not already so. Draw the frame of a lit screen before turning the light on. */
void sg_ui_light(bool on);
/* What is on the glass is not what the status and pairing screens last drew (the screen was dark): their next call
 * draws them whole. */
void sg_ui_forget(void);
/* SG_TOUCH_TAP: a tap that is on no button. */
typedef enum { SG_TOUCH_NONE, SG_TOUCH_HOLD, SG_TOUCH_PRIMARY, SG_TOUCH_SECONDARY, SG_TOUCH_TAP } sg_touch;
/* The setup network screen: its name and password as text and as a QR code a phone can scan, and the reset button
 * (SG_TOUCH_PRIMARY). `failed`: the last network could not be joined. */
void sg_ui_setup(const char *name, const char *password, bool failed);
/* "Reset this device?" with cancel (SG_TOUCH_PRIMARY, left) and erase (SG_TOUCH_SECONDARY, right). Every button
 * that leads here is on the left. */
void sg_ui_confirm_reset(void);
/* "This device was paired with <company>": the name whole, the fingerprint, "not my company" (SG_TOUCH_PRIMARY,
 * left) and "correct" (SG_TOUCH_SECONDARY, right). "Not my company" leads to sg_ui_confirm_reset, whose cancel
 * button is in the same place: a second tap on the same spot cancels. Nothing else of the company is here. */
void sg_ui_company_confirm(const char *company, const char *fingerprint);
/* The status screen: the face, and under it the status view's eyebrow and line (spec/device.md 10.4, 10.7); when the
 * headline is critical, also the item in turn and how many more. `item_index` picks the item shown when the headline
 * is critical; `now_unix` is the wall clock the "for how long" is counted from; `flash_on` draws the frame of a fresh
 * alert. Redraws only what changed. The eyes move on their own and are drawn again at most about 14 times a second,
 * without the texts: call it on every turn of the loop. */
void sg_ui_status(const sg_status_body *body, unsigned item_index, uint64_t now_unix, bool flash_on);
/* The hub cannot be read: never looks like "calm". The face's eyes nearly closed, in grey; `reason` says why. */
void sg_ui_offline(sg_text reason);
/* Refused: no data, and "pair again" (SG_TOUCH_PRIMARY). */
void sg_ui_refused(void);
/* Reads the touch panel; call often. SG_TOUCH_HOLD: the screen was held for 5 seconds. PRIMARY and SECONDARY are
 * taps on the buttons of the screen last drawn, if it has any. */
sg_touch sg_ui_poll(void);
/* When the press behind the tap or hold sg_ui_poll returned last began, in milliseconds on esp_timer's clock (the flow's
 * mono_ms): the flow's committing buttons take no press that began within their guard (spec/device.md 8.1). */
uint64_t sg_ui_last_down_ms(void);
/* What is on the glass was replaced under a finger that may still be on it: whatever that finger does (its release,
 * its hold) is not taken; sg_ui_poll returns nothing until the panel reports no finger at all. */
void sg_ui_drop_held_touch(void);
/* Whether a press began since the last call, and when, in milliseconds on esp_timer's clock: every touch, also one
 * sg_ui_poll drops or that answers nothing, and one whose beginning the loop did not see (taken as when it was first
 * seen). An input of spec/device.md 8.5. */
bool sg_ui_take_press(uint64_t *began_ms);
/* Whether a finger was on the glass at the last sg_ui_poll. */
bool sg_ui_finger_down(void);
#ifdef __cplusplus
}
#endif
#endif
