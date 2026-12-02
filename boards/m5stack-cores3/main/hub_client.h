/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_HUB_CLIENT_H
#define SG_HUB_CLIENT_H
#include "sg/core.h"

/* One byte more than the core reads, so that a longer body is seen as longer. */
#define SG_HUB_BODY_BUF (SG_ENROLL_BODY_MAX + 1)

/* Sends one enrollment request for `code` and fills `reply`; `body_buf` (SG_HUB_BODY_BUF bytes) holds the
 * answer body the reply points to. Sends nothing unless the device is joined to a network as a station. */
void sg_hub_enroll(const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf);
#endif
