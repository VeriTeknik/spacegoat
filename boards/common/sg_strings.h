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
  SG_T_READING,
  SG_T_CONFIRM_TITLE,
  SG_T_CONFIRM_BODY,
  SG_T_CONFIRM_YES,
  SG_T_CONFIRM_NO,
  SG_T_HEAD_CALM,
  SG_T_HEAD_DECISIONS,
  SG_T_HEAD_DOWN,
  SG_T_HEAD_NO_MONITORING,
  SG_T_HEAD_PAUSED,
  SG_T_HEAD_STALE,
  SG_T_MORE,
  SG_T_KIND_SERVICE,
  SG_T_KIND_VPS,
  SG_T_KIND_SERVER,
  SG_T_KIND_DOMAIN,
  SG_T_FOR_NOW,
  SG_T_FOR_MIN,
  SG_T_FOR_HOUR,
  SG_T_FOR_DAY,
  SG_T_OFFLINE_TITLE,
  SG_T_OFFLINE_NOTE,
  SG_T_REVOKED_TITLE,
  SG_T_REVOKED_BODY,
  SG_T_REPAIR_BUTTON,
  SG_T_UPDATE_TITLE,
  SG_T_UPDATE_BODY,
  SG_T_NO_NETWORK_HOST_HINT, /* a device whose network the operating system sets up */
  SG_T_RESET_BODY_HOST,
  SG_T_STOPPED,
  SG_T_STORAGE_FAULT_HOST,
  SG_T_CONFIG_FAULT,
  SG_T_CARD_LABEL, /* on every card, so that a card is never taken for the status */
  /* The device's own menu, behind the five-second hold on a board that has one. */
  SG_T_MENU_TITLE,
  SG_T_MENU_NET_ON,       /* the state, and choosing it changes it */
  SG_T_MENU_NET_OFF,
  SG_T_MENU_SENDER_ADD,
  SG_T_MENU_SENDERS,
  SG_T_MENU_CLOSE,
  SG_T_MENU_BACK,
  SG_T_MENU_NO_SERVICE,
  SG_T_SENDER_NEW_TITLE,
  SG_T_SENDER_NEW_BODY,
  SG_T_SENDER_ID,         /* %s */
  SG_T_SENDER_ADDRESS,    /* %s */
  SG_T_SENDER_DONE,
  SG_T_SENDER_REMOVE,     /* %s */
  SG_T_SENDERS_TITLE,
  SG_T_NET_BADGE,
  SG_T_MENU_SETUP,
  SG_T_SETUP_LEFT,
  SG_T_SETUP_JOINED,
  SG_T_SETUP_UNAVAILABLE,
  SG_T_SETUP_OPENING,
  SG_T_SETUP_CLOSING,
  /* The reset item beside "Cancel" on a round board's setup screen, where the two share one line: it asks the reset
   * question (SG_T_RESET_TITLE), nothing more. */
  SG_T_SETUP_RESET,
  /* The status as a view (spec/device.md 10.7). A line's emphasised part sits between two asterisks; `%s` is a
   * number of at most eight code points. */
  SG_T_VIEW_EYEBROW,
  SG_T_VIEW_CALM,          /* %s */
  SG_T_VIEW_DECISIONS,     /* %s */
  SG_T_VIEW_DOWN,          /* %s */
  SG_T_VIEW_NO_MONITORING,
  SG_T_VIEW_PAUSED,        /* %s */
  SG_T_VIEW_STALE,
  SG_T_VIEW_ITEM_NAMED,    /* kind, name */
  SG_T_VIEW_AND_MORE,      /* %s, after the item */
  SG_T_VIEW_FIG_MONITORED, /* figure labels: at most 12 code points */
  SG_T_VIEW_FIG_REACHABLE,
  SG_T_VIEW_FIG_UNREACHABLE,
  SG_T_NO_NETWORK_SETUP_HINT, /* a device whose setup network a five-second hold on the screen opens */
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
