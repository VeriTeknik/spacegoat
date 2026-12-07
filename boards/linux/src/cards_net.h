/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Cards from other machines on the same network (spec/device.md, section 9.5). Part of the card service, never of
 * the display. Closed until a person opens it at the device; it takes cards and gives nothing back but a status
 * line.
 */
#ifndef SG_CARDS_NET_H
#define SG_CARDS_NET_H
#include <poll.h>
#include <stddef.h>
#include <stdint.h>

#define SG_NET_PORT 8765
#define SG_NET_CONNS 4
#define SG_NET_SENDERS 4

/* What the card service does with a card that was believed. */
typedef enum { SG_NET_TAKEN, SG_NET_NOT_A_CARD, SG_NET_FULL } sg_net_result;
typedef struct {
  sg_net_result (*set)(const char *id, const char *body);
  void (*clear)(const char *id);
} sg_net_sink;

/* `state_dir`: where the senders' secrets and the open/closed setting are kept (this program's own, mode 0700);
 * NULL: nothing is kept and the network stays closed. The port itself is opened by sg_net_turn. */
void sg_net_start(const char *state_dir, const sg_net_sink *sink);
/* Adds what it wants watched to `fds`; returns how many it added (at most 1 + SG_NET_CONNS). */
int sg_net_poll_fds(struct pollfd *fds);
/* Call on every turn of the service's loop: takes connections, reads, answers, drops the slow. The port is open
 * only while `display_present`: with no screen to say the door is open, it is not. Returns 1 when the port opened or
 * closed in this turn: the state should be told to the display again. */
int sg_net_turn(int display_present);
/*
 * A line the display sent: "net on", "net off", "sender new", "sender del <id>". Nothing else is a command.
 * Returns 1 when something changed and the state should be told to the display again. After "sender new",
 * `secret_line` holds "secret <id> <32 hex digits>" to be shown once; otherwise it is empty.
 */
int sg_net_command(const char *line, char *secret_line, size_t cap);
/* "state on|off <id> <id> ...": "on" only while the port is open and listening, not merely chosen. */
void sg_net_state_line(char *out, size_t cap);
#endif
