/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The screen flow (spec/device.md, "Screen flow"): which screen stands for which state, what an input means on it,
 * and what a board stores and in which order. A pure state machine over the enrollment and status machines, so
 * that every board draws the same thing for the same state and a rule about what may be shown lives in one place.
 * A board gives it time and inputs, does the one job it is handed, and draws sg_flow_view. The hub views are read
 * here too (spec/device.md, "Views from the hub service"), as the last job in line, and never touch the status.
 */
#include <string.h>

#include "sg/core.h"

static void views_drop(sg_flow *f);
static void tone(sg_flow *f, unsigned bits, uint64_t now_s);

static void halt(sg_flow *f, sg_reason reason, uint64_t now_s) {
  if (f->halted) return;
  /* Under the settings that hold as it stops: they go with the status below. */
  tone(f, SG_FLOW_TONE_ERROR, now_s);
  f->halted = 1;
  f->halt_reason = reason;
  /* Nothing of the company is kept behind a screen that never leaves. */
  sg_wipe(&f->status, sizeof f->status);
  sg_wipe(f->shown_company, sizeof f->shown_company);
  sg_wipe(f->pressed_company, sizeof f->pressed_company);
  views_drop(f);
  f->status_ready = 0;
  f->want_erase_confirmed = f->want_store_id = f->want_erase_code = f->want_store_confirmed = f->want_erase_pairing = f->want_wipe = 0;
}

/* The id the hub gave is stored before any request is made with it: storing it is the next job handed out, and
 * no other job is given while one is out. */
static int paired(const sg_flow *f) { return f->enroll.device_id[0] != 0; }

/* Whether what the status machine holds may still stand on a screen at `now_s`. */
static int fresh(const sg_flow *f, uint64_t now_s) {
  return f->status_ready && f->status.have && now_s < sg_status_shown_until(&f->status);
}

/* The settings of the status held (spec/device.md 7.8): only of a confirmed company, and only while that status is
 * held: within its 60 seconds at `now_s` when `timed`, else as held, aged or not (every sound is raised after the
 * status was aged, so the two agree wherever a sound is concerned). */
static sg_device_settings settings_of(const sg_flow *f, uint64_t now_s, int timed) {
  static const sg_device_settings defaults;
  if (f->halted || f->finished || !f->status_ready || !f->status.confirmed || !f->status.have) return defaults;
  if (timed && !fresh(f, now_s)) return defaults;
  return f->status.body.settings;
}

/* Sound is on exactly when `quiet` is false and `sound` is not off. */
static int sound_allowed(const sg_device_settings *s) { return !s->quiet && s->sound != SG_LOUDNESS_OFF; }

/* The one gate of every sound: one held back is dropped, never made later. */
static void tone(sg_flow *f, unsigned bits, uint64_t now_s) {
  const sg_device_settings s = settings_of(f, now_s, 1);
  if (sound_allowed(&s)) f->tones |= bits;
}

static sg_reason enroll_reason(sg_enroll_view view) {
  switch (view) {
    case SG_VIEW_NO_CLOCK: return SG_REASON_NO_CLOCK;
    case SG_VIEW_NOT_OPEN: return SG_REASON_NOT_OPEN;
    case SG_VIEW_BUSY: return SG_REASON_BUSY;
    case SG_VIEW_UNREACHABLE: return SG_REASON_UNREACHABLE;
    case SG_VIEW_TLS: return SG_REASON_TLS;
    case SG_VIEW_REFUSED: return SG_REASON_REFUSED;
    case SG_VIEW_UNEXPECTED: return SG_REASON_UNEXPECTED;
    case SG_VIEW_STARTING: return SG_REASON_PAIR_WAITING;
    default: return SG_REASON_NONE;
  }
}

static sg_reason offline_reason(int net_up, sg_status_view view) {
  if (!net_up) return SG_REASON_NO_NETWORK;
  switch (view) {
    case SG_SVIEW_NO_CLOCK: return SG_REASON_NO_CLOCK;
    case SG_SVIEW_NOT_OPEN: return SG_REASON_NOT_OPEN;
    case SG_SVIEW_BUSY: return SG_REASON_BUSY;
    case SG_SVIEW_TLS: return SG_REASON_TLS;
    case SG_SVIEW_UNEXPECTED: return SG_REASON_UNEXPECTED;
    default: return SG_REASON_UNREACHABLE;
  }
}

/* The one place that says which screen stands for the state. `reason` may be NULL. */
static sg_screen screen_of(const sg_flow *f, uint64_t now_s, int net_up, sg_reason *reason) {
  sg_reason none;
  if (!reason) reason = &none;
  *reason = SG_REASON_NONE;
  if (f->halted) {
    *reason = f->halt_reason;
    return SG_SCREEN_HALT;
  }
  if (f->finished) return SG_SCREEN_STARTING;
  if (f->asking_reset) return SG_SCREEN_RESET_CONFIRM;
  if (!paired(f)) {
    if (!net_up) {
      *reason = SG_REASON_NO_NETWORK;
      return SG_SCREEN_NO_NETWORK;
    }
    if (!f->enroll.code[0]) return SG_SCREEN_STARTING;
    *reason = enroll_reason(f->enroll.view);
    return SG_SCREEN_PAIRING;
  }
  if (!f->status_ready) return SG_SCREEN_CONNECTING;
  switch (f->status.view) {
    case SG_SVIEW_CONFIRM:
    case SG_SVIEW_STATUS:
      /* Never over data that is gone or too old, whatever the view says. */
      if (!fresh(f, now_s)) {
        *reason = offline_reason(net_up, SG_SVIEW_UNREACHABLE);
        return SG_SCREEN_OFFLINE;
      }
      return f->status.view == SG_SVIEW_CONFIRM ? SG_SCREEN_CONFIRM : SG_SCREEN_STATUS;
    case SG_SVIEW_REFUSED: return SG_SCREEN_REFUSED;
    case SG_SVIEW_UPDATE_NEEDED: return SG_SCREEN_UPDATE_NEEDED;
    case SG_SVIEW_CONNECTING: return SG_SCREEN_CONNECTING;
    default:
      *reason = offline_reason(net_up, f->status.view);
      return SG_SCREEN_OFFLINE;
  }
}

/* ---- hub views ---- */

static void views_drop(sg_flow *f) {
  if (f->views) sg_wipe(f->views, sizeof *f->views);
  f->views_held = 0;
  f->views_named = 0;
}

/* The views held may stand: a board gave memory and a language, and the status is of a confirmed company and fresh.
 * Something in front of the status screen (views_hidden) does not change this; everything else that ends it drops
 * them. */
static int views_may_hold(const sg_flow *f, uint64_t now_s) {
  return f->views && f->views_path[0] && !f->halted && !f->finished && paired(f) && f->status_ready && f->status.confirmed &&
         fresh(f, now_s);
}

/* Something stands in front of the status screen: the reset question, or a cover of the board's own. The views held
 * stay, unread and not shown; their hold time runs on. One rule for both, so that they cannot drift apart. */
static int views_hidden(const sg_flow *f) { return f->asking_reset || f->covered; }

/* The conditions for reading views: the status screen stands, with nothing in front of it. */
static int views_may_read(const sg_flow *f, const sg_flow_tick *t) {
  return views_may_hold(f, t->now_s) && !views_hidden(f) && screen_of(f, t->now_s, t->net_up, NULL) == SG_SCREEN_STATUS;
}

/* Held views last twice the pace kept plus half a minute from the answer taken, whatever happened since. */
static uint64_t views_hold_s(const sg_flow *f) { return 2u * (uint64_t)f->views->next_poll_s + SG_HUBVIEWS_HOLD_EXTRA_S; }

static int views_lapsed(const sg_flow *f, uint64_t now_s) {
  /* Unsigned on purpose: a clock that went backwards makes the difference huge, and the views gone. */
  return now_s - f->views_taken_at >= views_hold_s(f);
}

/* The conditions ended: a request that is out is discarded when it comes back. No wait is shortened: the pace after
 * an answer taken, a back-off and the five minutes after a newer version all run on, and when the conditions hold
 * again a request starts at once only if none of them is running. */
static void views_end(sg_flow *f) {
  if (f->out == SG_JOB_VIEWS) f->views_void = 1;
}

/* The status screen gets something in front of it (views_hidden): the conditions end at this call, not at the next
 * step, so that a cancel or an uncover before that step still discards the answer that is out. */
static void views_hide(sg_flow *f) { views_end(f); }

/* Called wherever time is seen, before anything is decided at that time. */
static void views_age(sg_flow *f, const sg_flow_tick *t) {
  if (!views_may_hold(f, t->now_s)) {
    if (f->views_held) views_drop(f);
    views_end(f);
  } else if (!views_may_read(f, t)) {
    views_end(f);
  }
  /* Service names: a status that allows them while views are held marks those views as possibly named (the setting
   * may have been on when the hub made them); a status that then says they are off drops them at once. The status
   * read here is fresh and of a confirmed company, or the views went above. */
  if (f->views_held && f->status.body.show_names) f->views_named = 1;
  if (f->views_held && f->views_named && !f->status.body.show_names) views_drop(f);
  /* The hold time runs out: the conditions stand, and an answer that comes after this is taken. */
  if (f->views_held && views_lapsed(f, t->now_s)) views_drop(f);
  /* No wait is longer than the longest back-off; one that is was planned on a clock that has since run backwards. */
  if (f->views_next_at > t->now_s + SG_HUBVIEWS_BACKOFF_MAX_S + SG_HUBVIEWS_BACKOFF_MAX_S / 4u) f->views_next_at = t->now_s;
}

/* Whether the views request is due: the last in line, so the caller asks only when nothing else is. */
static int views_due(const sg_flow *f, const sg_flow_tick *t) {
  return views_may_read(f, t) && t->now_s >= f->views_next_at && f->status.next_at >= t->now_s + SG_HUBVIEWS_GAP_S;
}

static void views_wait(sg_flow *f, uint64_t now_s, uint32_t step, uint32_t jitter) {
  f->views_paced = 0;
  f->views_next_at = now_s + step + jitter % (step / 4u + 1u);
}

/* "Not now": what is held stays (its hold time runs on), and the wait doubles. */
static void views_back_off(sg_flow *f, uint64_t now_s, uint32_t jitter) {
  uint32_t step = f->views_backoff_s ? f->views_backoff_s * 2u : SG_HUBVIEWS_BACKOFF_MIN_S;
  if (step > SG_HUBVIEWS_BACKOFF_MAX_S) step = SG_HUBVIEWS_BACKOFF_MAX_S;
  f->views_backoff_s = step;
  views_wait(f, now_s, step, jitter);
}

/* An answer to a request whose conditions held from start to end. Nothing of the status is touched here. */
static void views_answer(sg_flow *f, const sg_hubviews_reply *reply, const sg_flow_tick *t) {
  if (reply && reply->http_status == 200 && reply->body) {
    /* Into the board's memory directly: the parser touches it only when it takes the body. */
    switch (sg_hubviews_parse(reply->body, reply->body_len, f->views)) {
      case SG_HUBVIEWS_OK:
        f->views_held = 1;
        /* The status allowed names when this request started: no status answer comes while a views request is out. */
        f->views_named = f->status.body.show_names;
        f->views_taken_at = t->now_s;
        f->views_backoff_s = 0;
        f->views_next_at = t->now_s + f->views->next_poll_s;
        f->views_paced = 1;
        return;
      case SG_HUBVIEWS_NEWER:
        /* Read, so it forgives; the "update needed" screen is the status's alone. */
        views_drop(f);
        f->views_backoff_s = 0;
        views_wait(f, t->now_s, SG_HUBVIEWS_NEWER_POLL_S, t->jitter);
        return;
      case SG_HUBVIEWS_BAD:
        break;
    }
  } else if (reply && reply->http_status == 401) {
    /* Only the status answer judges a refusal: this drops the views and backs off, nothing more. */
    views_drop(f);
  }
  views_back_off(f, t->now_s, t->jitter);
}

int sg_flow_views(sg_flow *f, struct sg_hubviews *store, const char *lang) {
  char path[sizeof f->views_path];
  int known = lang && (strcmp(lang, "tr") == 0 || strcmp(lang, "en") == 0);
  memset(path, 0, sizeof path);
  if (store && known) {
    memcpy(path, SG_HUBVIEWS_PATH, sizeof SG_HUBVIEWS_PATH - 1);
    memcpy(path + sizeof SG_HUBVIEWS_PATH - 1, lang, 2);
  }
  if (!path[0]) store = NULL;
  if (store != f->views || strcmp(path, f->views_path) != 0) {
    /* Another language, other memory, or none: the conditions end. The pace of the last answer was the hub's for
     * the old path and is over; a back-off and the wait after a newer version are the hub's for any path, and run
     * on. This is the one event that ends a wait. */
    views_drop(f);
    views_end(f);
    if (f->views_paced) {
      f->views_paced = 0;
      f->views_next_at = 0;
    }
    f->views = store;
    memcpy(f->views_path, path, sizeof path);
    /* Nothing that was in the memory before is ever taken for views. */
    if (f->views) sg_wipe(f->views, sizeof *f->views);
  }
  return store || !lang || known ? 0 : -1;
}

const char *sg_flow_views_path(const sg_flow *f) { return f->views ? f->views_path : ""; }

void sg_flow_cover(sg_flow *f, int covered) {
  if (f->covered && !covered) f->anew = 1;
  /* Something of the board's own came in front of the screen: the reset question is over (sg_flow_drop_reset), and
   * what a person pressed on the covered screen and still waits behind a request ("correct", "pair again") is not
   * done later: they saw another screen since. A storage job already handed out is not taken back. */
  if (!f->covered && covered) {
    sg_flow_drop_reset(f);
    f->want_store_confirmed = f->want_erase_pairing = 0;
    sg_wipe(f->pressed_company, sizeof f->pressed_company);
  }
  f->covered = covered ? 1 : 0;
  if (f->covered) views_hide(f);
}

void sg_flow_init(sg_flow *f, const char *code, const char *device_id, const char *confirmed_id,
                  uint8_t (*random_byte)(void *ctx), void *random_ctx, int hold_resets) {
  memset(f, 0, sizeof *f);
  sg_enroll_init(&f->enroll, code, device_id);
  if (confirmed_id && sg_is_device_id(confirmed_id)) memcpy(f->confirmed_id, confirmed_id, 36);
  f->random_byte = random_byte;
  f->random_ctx = random_ctx;
  f->hold_resets = hold_resets ? 1 : 0;
  f->shown = SG_SCREEN_STARTING;
}

const char *sg_flow_code(const sg_flow *f) { return f->fresh_code[0] ? f->fresh_code : f->enroll.code; }
const char *sg_flow_device_id(const sg_flow *f) { return f->enroll.device_id; }

/* The reset question opens over what the person was looking at: what the status screen showed then is kept, so that
 * a critical alert beyond it can close the question (spec/device.md 8.2). Asked again while it stands, it keeps it. */
static void open_reset(sg_flow *f) {
  if (!f->asking_reset) {
    f->reset_from_critical = f->shown_critical;
    f->reset_from_count = f->shown_count;
  }
  f->asking_reset = 1;
}

void sg_flow_ask_reset(sg_flow *f) {
  if (f->halted || f->finished) return;
  open_reset(f);
  views_hide(f);
}

void sg_flow_drop_reset(sg_flow *f) { f->asking_reset = f->want_wipe = 0; }

void sg_flow_shown_anew(sg_flow *f) {
  f->anew = 1;
  /* What was chosen on the frame that is no longer vouched for, and still waits behind a job, is not done later: the
   * input that would have taken it back (a hold, "not my company?") is held back by the same new screen. */
  f->want_wipe = f->want_store_confirmed = f->want_erase_pairing = 0;
  sg_wipe(f->pressed_company, sizeof f->pressed_company);
}

void sg_flow_status_returned(sg_flow *f, uint64_t mono_ms) {
  if (mono_ms > f->shown_at_ms) f->shown_at_ms = mono_ms;
  f->presenting = 1;
}

int sg_flow_input_began_on_shown(const sg_flow *f, uint64_t down_ms) {
  if (f->anew || f->presenting) return 0;
  return !down_ms || down_ms >= f->shown_at_ms;
}

void sg_flow_presented(sg_flow *f, uint64_t now_ms) {
  /* What the status screen showed is what reached the glass, not what was handed out (spec/device.md 8.2). */
  if (f->drawn_pending) {
    f->shown_critical = f->drawn_critical;
    f->shown_count = f->drawn_count;
    f->drawn_pending = 0;
  }
  if (!f->presenting) return;
  f->presenting = 0;
  if (now_ms > f->shown_at_ms) f->shown_at_ms = now_ms;
}

int sg_commit_too_soon(uint64_t shown_ms, uint64_t down_ms) { return down_ms < shown_ms + SG_FLOW_COMMIT_GUARD_MS; }

/* What an input does on a screen, by what it does: 1 when it commits something (stores the confirmation, erases,
 * pairs again), 0 when it commits nothing (cancel, "not my company?" which asks a question, a tap that silences
 * reminders, a hold). */
static int commits(sg_screen screen, sg_input input) {
  switch (screen) {
    case SG_SCREEN_RESET_CONFIRM: return input == SG_IN_SECONDARY; /* erase */
    case SG_SCREEN_CONFIRM: return input == SG_IN_SECONDARY;       /* "correct": the confirmation is stored */
    case SG_SCREEN_REFUSED: return input == SG_IN_PRIMARY;         /* pair again: the pairing is erased */
    default: return 0;
  }
}

unsigned sg_flow_take_tones(sg_flow *f) {
  const sg_device_settings s = settings_of(f, 0, 0);
  unsigned tones = f->tones;
  f->tones = 0;
  /* Raised while sound was on, and sound went off before the board took it: not made, now or later. */
  return sound_allowed(&s) ? tones : 0;
}

sg_device_settings sg_flow_settings(const sg_flow *f, uint64_t now_s) { return settings_of(f, now_s, 1); }

sg_loudness sg_flow_sound(const sg_flow *f, uint64_t now_s) {
  const sg_device_settings s = settings_of(f, now_s, 1);
  return sound_allowed(&s) ? s.sound : SG_LOUDNESS_OFF;
}

static void clock_failed(sg_flow *f, uint64_t now_s) {
  uint32_t step = f->clock_backoff_s ? f->clock_backoff_s * 2u : SG_FLOW_CLOCK_RETRY_MIN_S;
  if (step > SG_FLOW_CLOCK_RETRY_MAX_S) step = SG_FLOW_CLOCK_RETRY_MAX_S;
  f->clock_backoff_s = step;
  f->clock_retry_at = now_s + step;
}

/* What the input means on the screen the person was looking at. Acts only if that screen still stands. */
/* What a person asked for can wait behind a request that is out. It waits only as long as the screen it was asked
 * on stands as it stood: an "erase" whose question was cancelled, a "correct" whose name changed or went or was
 * covered by the reset question, a "pair again" that is no longer offered, are not done later. */
static void lapse(sg_flow *f, const sg_flow_tick *t) {
  sg_screen now_screen = screen_of(f, t->now_s, t->net_up, NULL);
  if (now_screen != SG_SCREEN_RESET_CONFIRM) f->want_wipe = 0;
  /* Against the name that was pressed on, not the one drawn last: a board may draw a new name before it steps. */
  if (now_screen != SG_SCREEN_CONFIRM || strcmp(f->pressed_company, f->status.body.company) != 0) f->want_store_confirmed = 0;
  if (!f->want_store_confirmed) sg_wipe(f->pressed_company, sizeof f->pressed_company);
  if (now_screen != SG_SCREEN_REFUSED) f->want_erase_pairing = 0;
}

static void take_input(sg_flow *f, const sg_flow_tick *t) {
  sg_screen now_screen = screen_of(f, t->now_s, t->net_up, NULL);
  if (t->input == SG_IN_NONE || f->halted || f->finished) return;
  /* An input that began before the screen it ends on was new began on another one: it answers nothing here, not even
   * a tap that would silence reminders or a hold (an input begun on the reset question that a critical alert closed,
   * 8.2). Nor one that ends while the screen is not on the glass yet: handed out new, or drawn but not presented. */
  /* Except "cancel" while an "erase" waits behind a job: the question was on the glass and answered, and whatever has
   * become of the frame since, a person who takes the erase back is never refused. */
  if (f->want_wipe && now_screen == SG_SCREEN_RESET_CONFIRM && t->input == SG_IN_PRIMARY) {
    sg_flow_drop_reset(f);
    return;
  }
  if (!sg_flow_input_began_on_shown(f, t->input_down_ms)) return;
  if (t->input == SG_IN_HOLD) {
    if (f->hold_resets) open_reset(f);
    return;
  }
  if (f->shown != now_screen) return;
  /* A committing button takes no press that began within the guard of its question being put on the glass, and none
   * while a new question is not on the glass yet: handed out new (anew), or drawn but not presented (presenting). */
  /* Nor a press whose end was not seen (input_unconfirmed). */
  if (commits(now_screen, t->input) &&
      (t->input_unconfirmed || f->anew || f->presenting || sg_commit_too_soon(f->shown_at_ms, t->input_down_ms ? t->input_down_ms : t->mono_ms)))
    return;
  switch (now_screen) {
    case SG_SCREEN_RESET_CONFIRM:
      if (t->input == SG_IN_SECONDARY) f->want_wipe = 1;
      if (t->input == SG_IN_PRIMARY) f->asking_reset = f->want_wipe = 0;
      break;
    case SG_SCREEN_CONFIRM:
      /* "Correct" is about the name that was on the screen, not one that came in since. */
      if (t->input == SG_IN_SECONDARY && strcmp(f->shown_company, f->status.body.company) == 0) {
        f->want_store_confirmed = 1;
        memcpy(f->pressed_company, f->shown_company, sizeof f->pressed_company);
      }
      if (t->input == SG_IN_PRIMARY) {
        open_reset(f);
        f->want_store_confirmed = 0;
      }
      break;
    case SG_SCREEN_STATUS:
      /* A touch silences the reminders of this outage; nothing is sent anywhere. */
      if (t->input == SG_IN_TAP) sg_status_mute(&f->status);
      break;
    case SG_SCREEN_REFUSED:
      if (t->input == SG_IN_PRIMARY) f->want_erase_pairing = 1;
      break;
    default:
      break;
  }
}

static sg_job give(sg_flow *f, sg_job job) {
  f->out = job;
  return job;
}

/* What the board should do next, when nothing is out. */
static sg_job next_job(sg_flow *f, const sg_flow_tick *t) {
  /* What a person asked for, and what must be stored before anything else is done, come first. */
  if (f->want_wipe) { f->want_wipe = 0; return give(f, SG_JOB_WIPE_ALL); }
  if (f->want_erase_confirmed) { f->want_erase_confirmed = 0; return give(f, SG_JOB_ERASE_CONFIRMED); }
  if (f->want_store_id) { f->want_store_id = 0; return give(f, SG_JOB_STORE_DEVICE_ID); }
  if (f->want_erase_code) { f->want_erase_code = 0; return give(f, SG_JOB_ERASE_CODE); }
  if (f->want_erase_pairing) { f->want_erase_pairing = 0; return give(f, SG_JOB_ERASE_PAIRING); }
  if (f->want_store_confirmed) { f->want_store_confirmed = 0; return give(f, SG_JOB_STORE_CONFIRMED); }

  if (paired(f) && f->status_ready) {
    switch (sg_status_next(&f->status, t->now_s, t->clock_known)) {
      case SG_STATUS_NEED_CLOCK: return t->now_s >= f->clock_retry_at ? give(f, SG_JOB_CLOCK) : SG_JOB_NONE;
      case SG_STATUS_POLL: return give(f, SG_JOB_STATUS);
      default:
        /* The last in line: nothing stored is waiting, no status read is due, and none is close. */
        if (views_due(f, t)) {
          f->views_void = 0;
          return give(f, SG_JOB_VIEWS);
        }
        return SG_JOB_NONE;
    }
  }
  if (paired(f) || !t->net_up) return SG_JOB_NONE;
  switch (sg_enroll_next(&f->enroll, t->now_s, t->clock_known)) {
    case SG_ENROLL_NEED_CODE:
      if (!f->random_byte || sg_pairing_code(f->random_byte, f->random_ctx, f->fresh_code) != 0) {
        sg_wipe(f->fresh_code, sizeof f->fresh_code);
        halt(f, SG_REASON_RNG, t->now_s);
        return SG_JOB_NONE;
      }
      return give(f, SG_JOB_STORE_CODE);
    case SG_ENROLL_NEED_CLOCK: return t->now_s >= f->clock_retry_at ? give(f, SG_JOB_CLOCK) : SG_JOB_NONE;
    case SG_ENROLL_POLL: return give(f, SG_JOB_ENROLL);
    default: return SG_JOB_NONE;
  }
}

sg_job sg_flow_step(sg_flow *f, const sg_flow_tick *t) {
  sg_job job = SG_JOB_NONE;
  if (f->halted || f->finished) return SG_JOB_NONE;

  if (paired(f) && !f->status_ready) {
    /* The confirmation holds the device id it was given for: a new pairing is asked about again. */
    sg_status_init(&f->status, f->confirmed_id[0] && strcmp(f->confirmed_id, f->enroll.device_id) == 0);
    f->status_ready = 1;
  }
  take_input(f, t);
  /* After the input: a hold or a "not my company" in this very step takes back what was waiting. */
  lapse(f, t);

  /* Asked on every step, whether or not a request is out: it also drops what is held once it is too old. */
  /* The reminder clock runs whether or not sound is on: asking counts as the reminder made, heard or not, so the first
   * sound after sound comes back is the next reminder, never one held back (spec/device.md 7.8). */
  if (f->status_ready && sg_status_reminder_due(&f->status, t->now_s)) tone(f, SG_FLOW_TONE_REMINDER, t->now_s);
  views_age(f, t);
  if (f->out == SG_JOB_NONE) job = next_job(f, t);

  return job;
}

void sg_flow_done(sg_flow *f, sg_job job, const sg_flow_result *r, const sg_flow_tick *t) {
  static const sg_flow_result failed = {0, NULL, NULL, NULL};
  if (job == SG_JOB_NONE || job != f->out || f->halted || f->finished) return;
  if (!r) r = &failed;
  /* While the job is still out: conditions for views that end at this moment discard its answer. */
  views_age(f, t);
  f->out = SG_JOB_NONE;
  switch (job) {
    case SG_JOB_CLOCK:
      if (r->ok) {
        f->clock_backoff_s = 0;
        f->clock_retry_at = 0;
        if (paired(f) && f->status_ready) sg_status_clock_synced(&f->status);
        else sg_enroll_clock_synced(&f->enroll);
      } else {
        clock_failed(f, t->now_s);
        if (!paired(f)) f->enroll.view = SG_VIEW_NO_CLOCK;
      }
      break;
    case SG_JOB_STORE_CODE:
      if (!r->ok || sg_enroll_set_code(&f->enroll, f->fresh_code) != 0) {
        sg_wipe(f->fresh_code, sizeof f->fresh_code);
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      sg_wipe(f->fresh_code, sizeof f->fresh_code);
      tone(f, SG_FLOW_TONE_READY, t->now_s);
      break;
    case SG_JOB_ENROLL: {
      sg_enroll_reply lost = {0};
      lost.transport = SG_TRANSPORT_NETWORK;
      switch (sg_enroll_on_reply(&f->enroll, r->ok && r->enroll ? r->enroll : &lost, t->now_s, t->jitter)) {
        case SG_ENROLL_PAIRED:
          /* Not confirmed from this moment, in memory as well as in storage. */
          sg_wipe(f->confirmed_id, sizeof f->confirmed_id);
          f->status_ready = 0;
          f->want_erase_confirmed = f->want_store_id = 1;
          break;
        case SG_ENROLL_NEW_CODE: f->want_erase_code = 1; break;
        case SG_ENROLL_KEEP: break;
      }
      break;
    }
    case SG_JOB_ERASE_CONFIRMED:
      /* A new pairing is never taken as confirmed, now or after a restart: what storage held goes before the
       * new id is stored, and the id is not stored if that failed. */
      if (!r->ok) {
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      sg_wipe(f->confirmed_id, sizeof f->confirmed_id);
      break;
    case SG_JOB_STORE_DEVICE_ID:
      if (!r->ok) {
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      f->status_ready = 0;
      f->want_erase_code = 1;
      tone(f, SG_FLOW_TONE_PAIRED, t->now_s);
      break;
    case SG_JOB_ERASE_CODE:
      break;
    case SG_JOB_STATUS: {
      sg_status_reply lost = {0};
      unsigned events;
      lost.transport = SG_TRANSPORT_NETWORK;
      if (!f->status_ready) break;
      const uint32_t reads = f->status.reads;
      {
        /* A reminder that fell due while the request was out, under settings that held sound off: it was held back,
         * so it counts as made and is never played later, whatever this answer says; the clock runs on to the next
         * one (spec/device.md 7.8). Under sound that was on it is left to the next step, which decides it after this
         * answer: made only if the level is still critical and sound still on. */
        const sg_device_settings before = settings_of(f, t->now_s, 1);
        if (!sound_allowed(&before)) (void)sg_status_reminder_due(&f->status, t->now_s);
      }
      events = sg_status_on_reply(&f->status, r->ok && r->status ? r->status : &lost, t->now_s, t->jitter);
      /* Under the settings of this very answer: they apply before the sounds it leads to (spec/device.md 7.8). Only
       * the sound is held back: the flash, the count of alerts and a new screen are as without the settings. */
      if (events & SG_EV_ALERT_CRITICAL) {
        tone(f, SG_FLOW_TONE_CRITICAL, t->now_s);
        f->flash_until_s = t->now_s + SG_FLOW_FLASH_S;
        f->alerts++;
      }
      if (events & SG_EV_ALERT_RECOVERED) tone(f, SG_FLOW_TONE_RECOVERED, t->now_s);
      {
        /* An answer that turns sound off drops what the board has not taken yet: an answer after it that turns sound
         * on again must not bring it back. */
        const sg_device_settings held = settings_of(f, t->now_s, 1);
        if (!sound_allowed(&held)) f->tones = 0;
      }
      /* A new or grown critical alert makes the status screen new at once: an input ending in this turn, before the
       * alert is drawn, answers nothing (it would silence an alert nobody has seen, or open a menu over it). Not while
       * the reset question stands: it is still the screen on the glass, and its "cancel" is taken; an alert that
       * closes it is dealt with below. */
      if ((events & SG_EV_ALERT_CRITICAL) && !f->covered && !f->asking_reset) f->anew = 1;
      if (!f->status.have || f->status.body.level != SG_LEVEL_CRITICAL) f->flash_until_s = 0;
      /* A critical alert closes the reset question on a confirmed device, when it is beyond what the status screen
       * showed as the question opened: critical where that was not, or more of it. An "erase" still waiting goes with
       * it, before another job is handed out; the status screen comes back, as after "cancel" (spec/device.md 8.2).
       * Only on a body read just now: a failed read keeps the last one, which said nothing new. */
      if (f->asking_reset && f->status.reads != reads && f->status.confirmed && f->status.have && f->status.view == SG_SVIEW_STATUS &&
          f->status.body.level == SG_LEVEL_CRITICAL &&
          (!f->reset_from_critical || f->status.body.count > f->reset_from_count)) {
        sg_flow_drop_reset(f);
        /* The status screen is new to the person: a finger still down from the question (a hold ending in this very
         * turn) answers nothing until it is drawn and on the glass. */
        f->anew = 1;
      }
      break;
    }
    case SG_JOB_STORE_CONFIRMED:
      if (!r->ok) {
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      memcpy(f->confirmed_id, f->enroll.device_id, sizeof f->confirmed_id);
      if (f->status_ready && f->status.have && !f->status.confirmed) {
        sg_status_confirm(&f->status);
      } else {
        /* The name went while the confirmation was being stored. Storage says confirmed, so the device is:
         * the status machine starts over as a confirmed one. */
        sg_status_init(&f->status, 1);
        f->status_ready = 1;
      }
      sg_wipe(f->shown_company, sizeof f->shown_company);
      break;
    case SG_JOB_ERASE_PAIRING:
      if (!r->ok) {
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      /* Pair again, by the person's hand: the key stays, the pairing goes. */
      sg_enroll_init(&f->enroll, NULL, NULL);
      sg_wipe(&f->status, sizeof f->status);
      views_drop(f);
      sg_wipe(f->confirmed_id, sizeof f->confirmed_id);
      sg_wipe(f->shown_company, sizeof f->shown_company);
      sg_wipe(f->pressed_company, sizeof f->pressed_company);
      f->want_store_confirmed = 0;
      f->status_ready = 0;
      f->flash_until_s = 0;
      break;
    case SG_JOB_WIPE_ALL:
      if (!r->ok) {
        /* "Erased" is said only when it was. */
        halt(f, SG_REASON_STORAGE, t->now_s);
        break;
      }
      sg_wipe(&f->status, sizeof f->status);
      sg_wipe(&f->enroll, sizeof f->enroll);
      views_drop(f);
      sg_wipe(f->confirmed_id, sizeof f->confirmed_id);
      sg_wipe(f->shown_company, sizeof f->shown_company);
      sg_wipe(f->pressed_company, sizeof f->pressed_company);
      f->want_erase_confirmed = f->want_store_id = f->want_erase_code = f->want_store_confirmed = f->want_erase_pairing = f->want_wipe = 0;
      f->status_ready = 0;
      f->asking_reset = 0;
      f->finished = 1;
      break;
    case SG_JOB_VIEWS:
      /* Discarded whole when the conditions ended at any moment while it was out: nothing is taken, nothing is
       * forgiven, no step is added. */
      if (!f->views_void) views_answer(f, r->ok ? r->views : NULL, t);
      f->views_void = 0;
      break;
    case SG_JOB_NONE:
      break;
  }
  /* What this answer ended (a refusal, a newer version, a pairing gone) takes the views with it now, not at the next
   * step. */
  views_age(f, t);
}

void sg_flow_view_get(sg_flow *f, const sg_flow_tick *t, sg_flow_view *out) {
  memset(out, 0, sizeof *out);
  out->remaining_s = -1;
  out->alerts = f->alerts;
  out->screen = screen_of(f, t->now_s, t->net_up, &out->reason);
  switch (out->screen) {
    case SG_SCREEN_PAIRING:
      out->code = f->enroll.code;
      if (f->enroll.view == SG_VIEW_PAIRING && f->enroll.expires_unix && t->clock_known) {
        out->remaining_s = f->enroll.expires_unix > t->wall_unix
                               ? (f->enroll.expires_unix - t->wall_unix > 0x7fffffffu ? 0x7fffffff : (int32_t)(f->enroll.expires_unix - t->wall_unix))
                               : 0;
      }
      break;
    case SG_SCREEN_CONFIRM:
      out->company = f->status.body.company;
      out->has_primary = out->has_secondary = 1;
      break;
    case SG_SCREEN_STATUS:
      out->status = &f->status.body;
      /* Asked of the time given, not of the last step: views past their hold time are not handed out, even before
       * a step drops them. Nothing is written to the board's memory here. */
      if (f->views_held && views_may_hold(f, t->now_s) && !views_hidden(f) && !views_lapsed(f, t->now_s)) {
        out->hub_views = f->views->view;
        out->hub_count = f->views->n;
      }
      out->item_index = f->status.body.item_count ? (unsigned)((t->mono_ms / SG_FLOW_ITEM_TURN_MS) % f->status.body.item_count) : 0;
      out->flash_on = t->now_s < f->flash_until_s && (t->mono_ms / SG_FLOW_FLASH_HALF_MS) % 2u == 0;
      break;
    case SG_SCREEN_REFUSED:
      out->has_primary = 1;
      break;
    case SG_SCREEN_RESET_CONFIRM:
      out->has_primary = out->has_secondary = 1;
      break;
    default:
      break;
  }  /* A "correct" that is still waiting was for the question as it stood. Once anything else has been drawn, even
   * for a moment, it is not done later: the person has since seen a screen without that question. */
  if (f->want_store_confirmed && (out->screen != SG_SCREEN_CONFIRM || strcmp(f->pressed_company, f->status.body.company) != 0)) {
    f->want_store_confirmed = 0;
    sg_wipe(f->pressed_company, sizeof f->pressed_company);
  }
  /* What the person is looking at when the next input comes, and since when it is new to them: another screen, another
   * name on the company question, or the flow's screen back on the glass after the board's own (sg_flow_shown_anew). */
  /* A critical alert that is new or has grown, against the frame still waiting to reach the glass or, with none, the one
   * on it: a new screen too. Drawing the same frame again is not, nor is fewer or none. */
  const int tracked = !f->covered && out->screen != SG_SCREEN_RESET_CONFIRM;
  const uint8_t crit = out->screen == SG_SCREEN_STATUS && f->status.body.level == SG_LEVEL_CRITICAL;
  const uint32_t count = out->screen == SG_SCREEN_STATUS ? f->status.body.count : 0;
  const uint8_t base_crit = f->drawn_pending ? f->drawn_critical : f->shown_critical;
  const uint32_t base_count = f->drawn_pending ? f->drawn_count : f->shown_count;
  const int is_new = f->anew || f->shown != out->screen || (tracked && crit && (!base_crit || count > base_count)) ||
                     (out->screen == SG_SCREEN_CONFIRM && strcmp(f->shown_company, f->status.body.company) != 0);
  if (is_new) {
    /* The guard runs from when the board says the frame is on the glass (sg_flow_presented); until then, nothing. */
    f->shown_at_ms = t->mono_ms;
    f->presenting = 1;
  }
  /* What the status screen showed, for the reset question to compare with: any other screen of the device's own shows
   * no level; the reset question and a board's cover keep what stood before them, and a frame they replaced before it
   * reached the glass was not seen. A new screen counts once it is presented; less than what stood counts at once. */
  if (!tracked) {
    f->drawn_pending = 0;
  } else if (is_new || f->drawn_pending) {
    f->drawn_critical = crit;
    f->drawn_count = count;
    f->drawn_pending = 1;
  } else {
    f->shown_critical = crit;
    f->shown_count = count;
  }
  f->anew = 0;
  f->shown = out->screen;
  if (out->screen == SG_SCREEN_CONFIRM) memcpy(f->shown_company, f->status.body.company, sizeof f->shown_company);
  else sg_wipe(f->shown_company, sizeof f->shown_company);
  f->shown_until_s = (out->screen == SG_SCREEN_STATUS || out->screen == SG_SCREEN_CONFIRM) ? sg_status_shown_until(&f->status) : 0;
  f->hub_shown_until_s = 0;
  if (out->hub_views) {
    uint64_t hold_end = f->views_taken_at + views_hold_s(f);
    f->hub_shown_until_s = hold_end < f->shown_until_s ? hold_end : f->shown_until_s;
  }
}

uint64_t sg_flow_shown_until(const sg_flow *f) { return f->shown_until_s; }

uint64_t sg_flow_hub_shown_until(const sg_flow *f) { return f->hub_shown_until_s; }
