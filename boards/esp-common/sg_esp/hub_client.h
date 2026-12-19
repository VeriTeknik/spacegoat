/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_HUB_CLIENT_H
#define SG_HUB_CLIENT_H
#include "sg/core.h"

/* The whole of an enrollment or a status request: each blocking step starts with at most what is left of it, and an
 * answer not complete within it is no answer (transport NETWORK). 20 s, what the Linux board gives the same requests
 * (boards/linux/src/hub.c). The name lookup and the secure channel's setup can still run past it, so a caller that
 * must not wait (the DFR1221's worker) owns the hard bound (SG_HUB_LANE_BOUND_MS). */
#define SG_HUB_EXCHANGE_BUDGET_MS 20000u

/* One byte more than the core reads, so that a longer body is seen as longer. */
#define SG_HUB_BODY_BUF (SG_ENROLL_BODY_MAX + 1)

/* Sends one enrollment request for `code` and fills `reply`; `body_buf` (SG_HUB_BODY_BUF bytes) holds the
 * answer body the reply points to. Sends nothing unless the device is joined to a network as a station. */
void sg_hub_enroll(const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf);

/* One byte more than the contract allows, for the same reason. */
#define SG_HUB_STATUS_BUF (SG_STATUS_BODY_MAX + 1)
/* Sends one status request as the paired device `device_id` and fills `reply`; `body_buf` (SG_HUB_STATUS_BUF bytes)
 * holds the answer body the reply points to. The body is the company's: wipe it once the core has read it. */
void sg_hub_status(const sg_identity *id, const char *device_id, sg_status_reply *reply, char *body_buf);

/* One byte more than the contract allows: a longer body arrives SG_HUBVIEWS_BODY_MAX + 1 bytes long, which
 * sg_hubviews_parse refuses whole. It is never cut to the bound and taken. */
#define SG_HUB_VIEWS_BUF (SG_HUBVIEWS_BODY_MAX + 1)
/* The longest views path sent (as boards/linux/src/hub.h, SG_HUB_PATH_MAX); a longer one is not sent. */
#define SG_HUB_VIEWS_PATH_MAX 127
/* Sends one views request on `path` (sg_flow_views_path: SG_HUBVIEWS_PATH and the language) as the paired device
 * `device_id`, signed as the status request, and fills `reply`; `body_buf` (SG_HUB_VIEWS_BUF bytes) holds the answer
 * body the reply points to. http_status 0: no answer (no network, a certificate that did not verify, a reply cut
 * short), or nothing sent (a path that is not a views path, a device id that is not one). Any status the hub service
 * answers is passed on as it is; the core reads it. Each blocking step starts with at most what is left of
 * SG_HUBVIEWS_TIMEOUT_S, counted from the call, and an answer not complete within it is no answer (http_status 0, no
 * body). That is not a bound on how long the call takes: the name lookup, the secure channel and a peer that trickles
 * its answer can hold it longer, so the caller must not wait on it; the board's worker owns the hard bound. The body
 * is not NUL-terminated (read it by body_len) and is the company's: wipe it once the core has read it. */
void sg_hub_views(const sg_identity *id, const char *device_id, const char *path, sg_hubviews_reply *reply, char *body_buf);
#endif
