/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Which of the machine's own addresses the screen gives a person setting up a sender on another machine
 * (README, "Cards from another machine"). Pure: the addresses come from the caller.
 *
 * Only an address the card service answers (a private or link-local one: cards_net.c) and that can be typed as it is
 * shown: a private IPv4 address first, then a unique local IPv6 one, then an IPv4 address the machine gave itself.
 * An IPv6 link-local address needs the sender's own interface name to be used, and is not shown; neither is a public
 * address, which the card service does not answer.
 */
#ifndef SG_NET_ADDRESS_H
#define SG_NET_ADDRESS_H
#include <stddef.h>
#include <sys/socket.h>

/* 0: not to be shown; otherwise the higher, the better. */
int sg_net_address_rank(const struct sockaddr *address);
/* "a.b.c.d:port" or "[v6]:port" into `out`; empty when it does not fit or is not an address. */
void sg_net_address_text(const struct sockaddr *address, unsigned port, char *out, size_t cap);
#endif
