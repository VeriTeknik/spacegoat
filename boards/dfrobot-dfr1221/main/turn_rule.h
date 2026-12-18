/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * What the loop's turn decides about the setup network and a question, as pure steps the host can run
 * (tests/turn_rule_test.c), as sleep_rule.h does for sleep. The loop (app_main.c) gives them how the setup session
 * stands (setup_net.h) and the times, and does what they say: it starts the session, closes it, asks the flow for its
 * reset question and stops on a fault. Nothing here touches the radio, storage or the screen.
 *
 * The setup network has the screen (spec/device.md section 5: while it is open the device shows no status and sends
 * nothing) while it is asked for, while its task runs (opening, open, being tried, and closing until the task has
 * closed it: the flow is never stepped while the task still runs, so no erase can meet the task's own use of
 * storage), and while the outcome of a session is said.
 */
#ifndef SG_TURN_RULE_H
#define SG_TURN_RULE_H
#include <stdbool.h>
#include <stdint.h>

#include "press.h"
#include "setup_net.h"
#include "sg/core.h"

/* How long the outcome of a session stands on the screen. */
#define SG_SETUP_NOTE_MS 5000u
/* A saved network that does not answer yet is waited for this long after start before the setup network is offered
 * in its place (spec/device.md section 5). */
#define SG_SETUP_SAVED_WAIT_MS (300u * 1000u)
/* How long a hold waits for a views call that was given up on before the setup network opens anyway: opening it
 * drops the station, which ends that call, and nothing new is sent after. */
#define SG_SETUP_LATE_CALL_WAIT_MS 10000u

/* What the setup screen offers to touch. */
typedef enum {
  SG_SETUP_OFFER_NONE,
  SG_SETUP_OFFER_CANCEL_RESET, /* asked for, opening or open: SG_SETUP_ITEM_RESET asks the reset question,
                                * SG_SETUP_ITEM_CANCEL closes it */
  SG_SETUP_OFFER_DISMISS       /* the session could not be opened: item 0 takes the note away */
} sg_setup_offer;

/* The two items of SG_SETUP_OFFER_CANCEL_RESET. They stand side by side, "Reset" on the left: where the reset
 * question it leads to has its "cancel", never where it has "erase", so that a second tap on "Reset" erases nothing
 * (spec/device.md section 8, "Every way into the reset question"). */
#define SG_SETUP_ITEM_RESET 0
#define SG_SETUP_ITEM_CANCEL 1

/* What choosing an item asks of the loop. */
typedef enum {
  SG_SETUP_DO_NOTHING,
  SG_SETUP_DO_CLOSE_SESSION /* call sg_setup_net_close; if it refuses (a network is being tried), sg_setup_gate_refused */
} sg_setup_do;

typedef struct {
  bool wanted;        /* asked for, and the session not started yet */
  bool closing;       /* the person closed it (or chose the reset), and the session still runs */
  bool reset_after;   /* the reset was chosen: the flow asks its question once the setup network is off the screen */
  uint64_t wanted_ms; /* when it was asked for */
  uint64_t note_until_ms;
  sg_setup_net_phase note_phase; /* what the note says: SG_SETUP_NET_JOINED or SG_SETUP_NET_UNAVAILABLE */
  uint32_t session_read; /* the last session whose outcome was read */
  bool auto_done;        /* the start's own wait for the saved network is over */
  uint64_t saved_wait_until_ms;
} sg_setup_gate;

/* At start. `have_saved`: a saved network is being joined (it is waited for SG_SETUP_SAVED_WAIT_MS); without one the
 * setup network is asked for at once. */
void sg_setup_gate_init(sg_setup_gate *g, bool have_saved, uint64_t now_ms);
/* Once a turn, with the session as it stands now. Reads the outcome of a session that ended, once (said for
 * SG_SETUP_NOTE_MS, unless the person had closed it); the start's wait for the saved network; when the note ends.
 * SG_SETUP_READ_FAULT when the session ended on SG_SETUP_NET_FAULT: the device stops (the loop stops this turn, before
 * the flow is stepped). SG_SETUP_READ_JOINED when it ended joined: the form's language is the device's now. */
#define SG_SETUP_READ_NONE 0
#define SG_SETUP_READ_FAULT 1
#define SG_SETUP_READ_JOINED 2
int sg_setup_gate_read(sg_setup_gate *g, const sg_setup_net_state *st, bool net_up, uint64_t now_ms);
/* Five seconds on the glass, on a screen that is not "stopped": asked for, unless a session still runs. */
void sg_setup_gate_hold(sg_setup_gate *g, const sg_setup_net_state *st, uint64_t now_ms);
/* Whether the loop starts the session now: asked for, none running, and the flow waits on nothing from the hub (a
 * views call given up on is waited for SG_SETUP_LATE_CALL_WAIT_MS). */
bool sg_setup_gate_may_start(const sg_setup_gate *g, const sg_setup_net_state *st, bool worker_waiting, bool worker_running,
                             uint64_t now_ms);
/* The loop tried to start it: `ok` as sg_setup_net_start said, `after` the session as it stands after. Either way the
 * request is spent: a start that failed is said once (SG_SETUP_NOTE_MS, dismissible) and not tried again until it is
 * asked for again. */
void sg_setup_gate_started(sg_setup_gate *g, bool ok, const sg_setup_net_state *after, uint64_t now_ms);
/* Whether the setup network has the screen (and the flow stands still). */
bool sg_setup_gate_on(const sg_setup_gate *g, const sg_setup_net_state *st);
/* Whether the person closed it and the session has not ended yet; or the session is ending on its own. The screen says
 * it is closing, without the password or the code. */
bool sg_setup_gate_closing(const sg_setup_gate *g, const sg_setup_net_state *st);
sg_setup_offer sg_setup_gate_offer(const sg_setup_gate *g, const sg_setup_net_state *st);
/* The person touched item `item` (-1: none) of what sg_setup_gate_offer offers now. */
sg_setup_do sg_setup_gate_choose(sg_setup_gate *g, const sg_setup_net_state *st, int item);
/* sg_setup_net_close refused: a network was already being tried. Nothing was closed and no reset is asked. */
void sg_setup_gate_refused(sg_setup_gate *g);
/* 1 once, on the first turn the setup network is off the screen after the reset was chosen: the loop asks the flow's
 * reset question then (sg_flow_ask_reset), and the answer is the person's, on that screen. */
int sg_setup_gate_take_reset(sg_setup_gate *g, const sg_setup_net_state *st);

/* 1 when the flow's screen is a question (the company, or the reset) and it was not the one up before: a new screen,
 * or the company's name changed. A finger already on the glass then answers nothing on it (sg_press_void_before):
 * it came down on another screen. */
int sg_question_is_new(sg_screen before, const char *before_company, sg_screen now, const char *now_company);
/* The flow's screen changes under a finger the loop has already read this turn: a new question, or the flow uncovered
 * after the setup network. The finger came down before that screen whatever its time says (a reading and the turn's
 * tick can fall in the same millisecond), so it is spent: its release and its hold answer nothing. */
void sg_turn_spend_finger(sg_press *finger);
/* The setup network took the screen this turn (`seen`, at any moment of the turn: a session can be chosen closed in
 * the turn it came up) and was not on it the turn before (`shown_before`): a reset question that stood is over
 * (sg_flow_drop_reset). Leaving setup goes back to the device's own screen, never to "erase": a tap on the setup
 * screen's "Cancel" and a second one at the same spot cannot meet the erase button. The setup screen's own "Reset"
 * still asks the question, after the session has closed (sg_setup_gate_take_reset). */
void sg_turn_setup_took_screen(sg_flow *flow, bool shown_before, bool seen);
/* Whose the input taken this turn is: the setup screen's when the setup network had the screen the turn before
 * (`shown_before`, app.setup_shown) or has it now (`on_now`). One that left the screen this turn (its note ran out, its
 * session ended) still had it when the finger was on the glass: that input answers nothing on the flow's screen, which
 * was not on the glass, and the flow never takes it (a tap on a setup note that runs out is no silencing of
 * reminders). */
bool sg_turn_input_is_setups(bool shown_before, bool on_now);
/* A dark screen lights again: the views start from the status view (spec/device.md 10, "Turning starts from the
 * status view ... when a dark screen lights again while it is still calm"), not from the hub view that stood when it
 * went dark. Called on the reading that lit it, before the turn that draws it. */
void sg_turn_lit_again(sg_rotation *rotation, uint64_t now_ms);

#endif
