/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* How a card body, or an element of the hub service's views body, becomes a view: shared by sg_view.c, sg_cards.c
 * and sg_hubviews.c. Internal to the core. */
#ifndef SG_VIEW_CARD_H
#define SG_VIEW_CARD_H
#include "sg/core.h"

/* Reads a card body of either format into `out` (which the caller has zeroed) and its time into `ttl_s`. The view
 * is local and has no id yet. 1, or 0 with `out` partly written: the caller wipes it. */
int sg_view_read_card(const char *body, size_t len, sg_view *out, uint32_t *ttl_s);
/* Reads one element of a views body, the `len` bytes of an object, into the hub view it is (`out` zeroed by the
 * caller): checked whole, as sg_view_ok checks a view. 1, or 0 with `out` partly written: the caller wipes it. The
 * caller has checked the whole body's form and depth. */
int sg_view_read_hub(const char *element, size_t len, sg_view *out);
#endif
