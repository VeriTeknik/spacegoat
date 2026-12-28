/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Reading the company's status once paired (spec/device.md, "Status"). A pure state machine like enrollment: the
 * board sends the request and reports the answer; when to ask, what may be shown and when to make a sound are
 * decided here, so they are tested on a host.
 */
#include <string.h>

#include "sg/core.h"

static void set_view(sg_status *s) {
  if (s->have) s->view = s->confirmed ? SG_SVIEW_STATUS : SG_SVIEW_CONFIRM;
  else s->view = s->fault;
}

static void drop_data(sg_status *s) {
  sg_wipe(&s->body, sizeof s->body);
  s->have = 0;
}

static void forget_alert(sg_status *s) {
  s->alert_critical = 0;
  s->alert_count = 0;
  s->muted = 0;
}

/* What was read too long ago is no longer known. Called wherever time is seen, not only where the board asks what
 * to do next: an answer that took long to come, or to fail, must not leave the old status standing. */
static void age(sg_status *s, uint64_t now_s) {
  /* Unsigned on purpose: a clock that went backwards makes the difference huge, and the data stale. */
  if (s->have && now_s - s->last_ok_at >= SG_STATUS_STALE_S) {
    drop_data(s);
    if (s->fault == SG_SVIEW_CONNECTING) s->fault = s->resync ? SG_SVIEW_NO_CLOCK : SG_SVIEW_UNREACHABLE;
    /* The view goes with the data, here: a caller that draws `view` next must not find "status" over nothing. */
    set_view(s);
  }
}

/* Refused, or answered in a newer version: nothing short of an answer that is read changes that. */
static int held(const sg_status *s) {
  return !s->have && (s->fault == SG_SVIEW_REFUSED || s->fault == SG_SVIEW_UPDATE_NEEDED);
}

void sg_status_init(sg_status *s, int confirmed) {
  memset(s, 0, sizeof *s);
  s->confirmed = confirmed ? 1 : 0;
  s->fault = SG_SVIEW_CONNECTING;
  set_view(s);
}

void sg_status_clock_synced(sg_status *s) { s->resync = 0; }

void sg_status_confirm(sg_status *s) {
  /* Only a name that is on the screen can be confirmed. */
  if (!s->have || s->confirmed) return;
  s->confirmed = 1;
  drop_data(s);
  s->fault = SG_SVIEW_CONNECTING;
  s->next_at = 0;
  set_view(s);
}

sg_status_action sg_status_next(sg_status *s, uint64_t now_s, int clock_known) {
  age(s, now_s);
  /* No wait is longer than the longest one this file plans; one that is was planned on a clock that has since
   * run backwards, and is dropped. */
  if (s->next_at > now_s + SG_STATUS_BACKOFF_MAX_S + SG_STATUS_BACKOFF_MAX_S / 4u) s->next_at = now_s;
  set_view(s);
  if (!clock_known) {
    if (!s->have && !held(s)) s->view = SG_SVIEW_NO_CLOCK;
    return SG_STATUS_NEED_CLOCK;
  }
  if (s->resync) return SG_STATUS_NEED_CLOCK;
  return now_s < s->next_at ? SG_STATUS_WAIT : SG_STATUS_POLL;
}

static void wait_for(sg_status *s, uint64_t now_s, uint32_t step, uint32_t jitter) {
  s->next_at = now_s + step + jitter % (step / 4u + 1u);
}

static void back_off(sg_status *s, uint64_t now_s, uint32_t jitter, sg_status_view fault) {
  if (held(s)) {
    /* The screen and the slow pace stay: a busy hub or a lost connection says nothing new about this device. */
    wait_for(s, now_s, SG_STATUS_REFUSED_POLL_S, jitter);
    return;
  }
  uint32_t step = s->backoff_s ? s->backoff_s * 2u : SG_STATUS_BACKOFF_MIN_S;
  if (step > SG_STATUS_BACKOFF_MAX_S) step = SG_STATUS_BACKOFF_MAX_S;
  s->backoff_s = step;
  s->fault = fault;
  wait_for(s, now_s, step, jitter);
}

/* A status body was read. */
static unsigned accept(sg_status *s, const sg_status_body *parsed, uint64_t now_s) {
  unsigned events = 0;
  const int had = s->have;
  uint32_t pace = parsed->next_poll_s;
  if (pace < SG_STATUS_POLL_MIN_S) pace = SG_STATUS_POLL_MIN_S;
  if (pace > SG_STATUS_POLL_MAX_S) pace = SG_STATUS_POLL_MAX_S;
  s->next_at = now_s + pace;
  s->last_ok_at = now_s;
  s->reads++;
  s->backoff_s = 0;
  s->unauthorized = 0;
  s->fault = SG_SVIEW_CONNECTING;
  s->have = 1;
  if (!s->confirmed) {
    /* Only the name, to be confirmed. The rest is not kept anywhere a board could draw it from. */
    sg_wipe(&s->body, sizeof s->body);
    memcpy(s->body.company, parsed->company, sizeof s->body.company);
    return 0;
  }
  s->body = *parsed;
  if (parsed->level == SG_LEVEL_CRITICAL) {
    if (!s->alert_critical || parsed->count > s->alert_count) {
      events |= SG_EV_ALERT_CRITICAL;
      s->reminder_at = now_s + SG_STATUS_REMINDER_S;
    } else if (!had) {
      /* Still critical after a time the hub could not be read: the reminders start over, not at once. */
      s->reminder_at = now_s + SG_STATUS_REMINDER_S;
    }
    s->alert_critical = 1;
    s->alert_count = parsed->count;
  } else {
    /* "Recovered" is said only when the hub says so: unknown is not good news. */
    if (s->alert_critical && (parsed->level == SG_LEVEL_CALM || parsed->level == SG_LEVEL_DECISION_PENDING)) {
      events |= SG_EV_ALERT_RECOVERED;
    }
    forget_alert(s);
  }
  return events;
}

unsigned sg_status_on_reply(sg_status *s, const sg_status_reply *reply, uint64_t now_s, uint32_t jitter) {
  unsigned events = 0;

  age(s, now_s);
  if (reply->transport != SG_TRANSPORT_OK) {
    back_off(s, now_s, jitter,
             reply->transport == SG_TRANSPORT_NETWORK ? SG_SVIEW_UNREACHABLE
             : reply->transport == SG_TRANSPORT_TLS ? SG_SVIEW_TLS : SG_SVIEW_UNEXPECTED);
  } else if (reply->http_status == 401) {
    /* A wrong clock and a revoked device look the same. Sync once and ask again; a second 401 in a row is a
     * refusal: nothing of the company stays, and the device only asks slowly from then on. The count is cleared
     * by an answer that was read, nothing else. */
    if (s->unauthorized < 255) s->unauthorized++;
    if (s->unauthorized == 1) {
      s->resync = 1;
      s->next_at = now_s;
    } else {
      drop_data(s);
      forget_alert(s);
      s->fault = SG_SVIEW_REFUSED;
      wait_for(s, now_s, SG_STATUS_REFUSED_POLL_S, jitter);
    }
  } else if (reply->http_status == 200) {
    sg_status_body parsed;
    sg_parse_result result = SG_PARSE_MALFORMED;
    if (reply->body && reply->body_len <= SG_STATUS_BODY_MAX) result = sg_status_parse(reply->body, reply->body_len, &parsed);
    if (result == SG_PARSE_OK) {
      events = accept(s, &parsed, now_s);
    } else if (result == SG_PARSE_VERSION) {
      drop_data(s);
      forget_alert(s);
      s->unauthorized = 0;
      s->backoff_s = 0;
      s->fault = SG_SVIEW_UPDATE_NEEDED;
      wait_for(s, now_s, SG_STATUS_REFUSED_POLL_S, jitter);
    } else {
      back_off(s, now_s, jitter, SG_SVIEW_UNEXPECTED);
    }
    sg_wipe(&parsed, sizeof parsed);
  } else if (reply->http_status == 429 && reply->retry_after_s > 0 && !held(s)) {
    uint32_t step = reply->retry_after_s > SG_STATUS_BACKOFF_MAX_S ? SG_STATUS_BACKOFF_MAX_S : reply->retry_after_s;
    if (step < SG_STATUS_POLL_MIN_S) step = SG_STATUS_POLL_MIN_S;
    s->fault = SG_SVIEW_BUSY;
    wait_for(s, now_s, step, jitter);
  } else if (reply->http_status == 429 || reply->http_status == 503) {
    back_off(s, now_s, jitter, SG_SVIEW_BUSY);
  } else if (reply->http_status == 404) {
    back_off(s, now_s, jitter, SG_SVIEW_NOT_OPEN);
  } else {
    back_off(s, now_s, jitter, SG_SVIEW_UNEXPECTED);
  }
  set_view(s);
  return events;
}

uint64_t sg_status_shown_until(const sg_status *s) { return s->have ? s->last_ok_at + SG_STATUS_STALE_S : 0; }

int sg_status_reminder_due(sg_status *s, uint64_t now_s) {
  age(s, now_s);
  if (!s->confirmed || !s->have || !s->alert_critical || s->muted || now_s < s->reminder_at) return 0;
  /* Every 10 minutes from the alert, counted from when the reminder fell due, not from when it was asked for: a loop
   * held up for a few seconds does not move the next one. One asked for a whole interval late starts over from now. */
  s->reminder_at += SG_STATUS_REMINDER_S;
  if (s->reminder_at <= now_s) s->reminder_at = now_s + SG_STATUS_REMINDER_S;
  return 1;
}

void sg_status_mute(sg_status *s) {
  if (s->alert_critical) s->muted = 1;
}
