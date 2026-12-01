/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Every text the screen shows, in Turkish and English. */
#ifndef SG_TEXTS_H
#define SG_TEXTS_H

typedef enum { SG_LANG_TR, SG_LANG_EN, SG_LANG_COUNT } sg_lang;

typedef enum {
  SG_T_DEV_MODE,
  SG_T_STARTING,
  SG_T_JOINING,
  SG_T_NO_NETWORK,
  SG_T_NO_NETWORK_HINT,
  SG_T_NO_CLOCK,
  SG_T_PAIR_TITLE,
  SG_T_PAIR_STEP1,
  SG_T_PAIR_STEP2,
  SG_T_PAIR_FINGERPRINT,
  SG_T_PAIR_REMAINING,
  SG_T_PAIR_WAITING,
  SG_T_PAIRED_TITLE,
  SG_T_PAIRED_BODY,
  SG_T_NOT_OPEN,
  SG_T_BUSY,
  SG_T_UNREACHABLE,
  SG_T_TLS,
  SG_T_REFUSED,
  SG_T_UNEXPECTED,
  SG_T_SETUP_TITLE,
  SG_T_SETUP_STEP,
  SG_T_SETUP_NETWORK,
  SG_T_SETUP_PASSWORD,
  SG_T_SETUP_FAILED,
  SG_T_SETUP_TRYING,
  SG_T_RESET_BUTTON,
  SG_T_RESET_TITLE,
  SG_T_RESET_BODY,
  SG_T_RESET_YES,
  SG_T_RESET_NO,
  SG_T_RNG_FAULT,
  SG_T_STORAGE_FAULT,
  SG_T_RADIO_FAULT,
  SG_T_COUNT
} sg_text;

#ifdef __cplusplus
extern "C" {
#endif
const char *sg_text_of(sg_lang lang, sg_text id);
#ifdef __cplusplus
}
#endif
#endif
