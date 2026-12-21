/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "turn_rule.h"

#include <string.h>

void sg_setup_gate_init(sg_setup_gate *g, bool have_saved, uint64_t now_ms) {
  memset(g, 0, sizeof *g);
  if (have_saved) {
    g->saved_wait_until_ms = now_ms + SG_SETUP_SAVED_WAIT_MS;
  } else {
    g->wanted = true;
    g->wanted_ms = now_ms;
    g->auto_done = true;
  }
}

static void note(sg_setup_gate *g, sg_setup_net_phase phase, uint64_t now_ms) {
  g->note_phase = phase;
  g->note_until_ms = now_ms + SG_SETUP_NOTE_MS;
}

int sg_setup_gate_read(sg_setup_gate *g, const sg_setup_net_state *st, bool net_up, uint64_t now_ms) {
  int said = SG_SETUP_READ_NONE;
  /* A session that ended: its outcome is read once. */
  if (!st->running && st->session != g->session_read) {
    g->session_read = st->session;
    if (st->phase == SG_SETUP_NET_FAULT) {
      said = SG_SETUP_READ_FAULT;
    } else if (st->phase == SG_SETUP_NET_JOINED) {
      note(g, st->phase, now_ms);
      said = SG_SETUP_READ_JOINED;
    } else if (st->phase == SG_SETUP_NET_UNAVAILABLE && !g->closing) {
      /* Closed by the person: what it would have said is not said. */
      note(g, st->phase, now_ms);
    }
  }
  if (!st->running) g->closing = false;
  /* The start's own wait for the saved network. */
  if (!g->auto_done) {
    if (net_up) {
      g->auto_done = true;
    } else if (now_ms >= g->saved_wait_until_ms && !st->running && !g->wanted) {
      g->auto_done = true;
      g->wanted = true;
      g->wanted_ms = now_ms;
    }
  }
  if (g->note_until_ms && now_ms >= g->note_until_ms) g->note_until_ms = 0;
  return said;
}

void sg_setup_gate_hold(sg_setup_gate *g, const sg_setup_net_state *st, uint64_t now_ms) {
  if (st->running) return;
  g->wanted = true;
  g->wanted_ms = now_ms;
  g->auto_done = true;
  g->note_until_ms = 0;
}

bool sg_setup_gate_may_start(const sg_setup_gate *g, const sg_setup_net_state *st, bool worker_waiting, bool worker_running,
                             uint64_t now_ms) {
  return g->wanted && !st->running && !worker_waiting &&
         (!worker_running || (now_ms >= g->wanted_ms && now_ms - g->wanted_ms >= SG_SETUP_LATE_CALL_WAIT_MS));
}

void sg_setup_gate_started(sg_setup_gate *g, bool ok, const sg_setup_net_state *after, uint64_t now_ms) {
  /* Spent either way: a start that failed is not tried again on every turn. */
  g->wanted = false;
  if (ok) {
    g->note_until_ms = 0;
    return;
  }
  /* Whatever the session counter says (a task that could not be made ends its session at once; a lock that could not
   * be made starts none), this failure is said once, and that session's outcome is not read again. */
  g->session_read = after->session;
  note(g, SG_SETUP_NET_UNAVAILABLE, now_ms);
}

bool sg_setup_gate_on(const sg_setup_gate *g, const sg_setup_net_state *st) {
  return g->wanted || st->running || g->note_until_ms != 0;
}

bool sg_setup_gate_closing(const sg_setup_gate *g, const sg_setup_net_state *st) {
  if (!st->running) return false;
  return g->closing ||
         !(st->phase == SG_SETUP_NET_OPENING || st->phase == SG_SETUP_NET_OPEN || st->phase == SG_SETUP_NET_TRYING);
}

sg_setup_offer sg_setup_gate_offer(const sg_setup_gate *g, const sg_setup_net_state *st) {
  if (g->note_until_ms) return g->note_phase == SG_SETUP_NET_UNAVAILABLE ? SG_SETUP_OFFER_DISMISS : SG_SETUP_OFFER_NONE;
  if (g->wanted) return SG_SETUP_OFFER_CANCEL_RESET;
  if (st->running && !sg_setup_gate_closing(g, st) && (st->phase == SG_SETUP_NET_OPENING || st->phase == SG_SETUP_NET_OPEN))
    return SG_SETUP_OFFER_CANCEL_RESET;
  return SG_SETUP_OFFER_NONE;
}

sg_setup_do sg_setup_gate_choose(sg_setup_gate *g, const sg_setup_net_state *st, int item) {
  switch (sg_setup_gate_offer(g, st)) {
    case SG_SETUP_OFFER_CANCEL_RESET:
      if (item != SG_SETUP_ITEM_RESET && item != SG_SETUP_ITEM_CANCEL) return SG_SETUP_DO_NOTHING;
      g->reset_after = item == SG_SETUP_ITEM_RESET;
      if (g->wanted) {
        /* Not started yet: nothing to close. */
        g->wanted = false;
        return SG_SETUP_DO_NOTHING;
      }
      g->closing = true;
      return SG_SETUP_DO_CLOSE_SESSION;
    case SG_SETUP_OFFER_DISMISS:
      if (item == 0) g->note_until_ms = 0;
      return SG_SETUP_DO_NOTHING;
    default: return SG_SETUP_DO_NOTHING;
  }
}

void sg_setup_gate_refused(sg_setup_gate *g) {
  g->closing = false;
  g->reset_after = false;
}

int sg_setup_gate_take_reset(sg_setup_gate *g, const sg_setup_net_state *st) {
  if (!g->reset_after || sg_setup_gate_on(g, st)) return 0;
  g->reset_after = false;
  return 1;
}

int sg_question_is_new(sg_screen before, const char *before_company, sg_screen now, const char *now_company) {
  if (now != SG_SCREEN_CONFIRM && now != SG_SCREEN_RESET_CONFIRM) return 0;
  return before != now || strcmp(before_company ? before_company : "", now_company ? now_company : "") != 0;
}

void sg_turn_spend_finger(sg_press *finger) { sg_press_spend(finger); }

void sg_turn_setup_took_screen(sg_flow *flow, bool shown_before, bool seen) {
  if (seen && !shown_before) sg_flow_drop_reset(flow);
}

bool sg_turn_input_is_setups(bool shown_before, bool on_now) { return sg_press_board_screen_had_it(shown_before, on_now) != 0; }

void sg_turn_lit_again(sg_rotation *rotation, uint64_t now_ms) {
  /* Told once that nothing turns: the next call with a calm, fresh status starts the turn from the status. */
  (void)sg_rotation_showing(rotation, SG_LEVEL_UNKNOWN, 0, now_ms, 0, NULL);
}
