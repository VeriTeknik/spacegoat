/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The signed requests a display device makes (spec/device.md, sections 3 and 7), over libcurl. */
#ifndef SG_HUB_H
#define SG_HUB_H
#include <stddef.h>

#include "sg/core.h"

#define SG_HUB_URL_MAX 128

typedef struct {
  char origin[SG_HUB_URL_MAX]; /* https://host[:port], nothing after it */
  char ca_file[256];           /* empty: the system's roots. A development build may name a root to trust INSTEAD of them */
} sg_hub_config;

/* How many resolver threads of timed-out name lookups may be out before no request is made: every request (enroll,
 * status, views) then ends at once as "no network" until fewer are (hub.c, lookups_piled_up). */
#define SG_RESOLVER_LEFTOVER_MAX 4

/* 0 when `origin` is https://host[:port] and nothing else. A device is never set up to speak plain HTTP. */
int sg_hub_origin_ok(const char *origin);
/* Once, before any thread is started. */
int sg_hub_global_init(void);
/* `body_buf` holds SG_ENROLL_BODY_MAX + 2 bytes; the reply points into it. */
void sg_hub_enroll(const sg_hub_config *cfg, const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf);
/* `body_buf` holds SG_STATUS_BODY_MAX + 2 bytes. */
void sg_hub_status(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, sg_status_reply *reply, char *body_buf);
/* 1 when this libcurl can keep the views request within SG_HUBVIEWS_TIMEOUT_S, name lookup included: its resolver does
 * not block, and a lookup that runs out of time can be left behind. A device whose libcurl cannot reads no views. */
int sg_hub_views_bounded(void);
/* The views request on `path` (sg_flow_views_path), signed as the status request, the whole exchange within
 * SG_HUBVIEWS_TIMEOUT_S. `body_buf` holds SG_HUBVIEWS_BODY_MAX + 2 bytes; a body longer than SG_HUBVIEWS_BODY_MAX
 * arrives one byte longer, so that it is seen as too long. http_status 0: no answer. */
void sg_hub_views(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path,
                  sg_hubviews_reply *reply, char *body_buf);
#endif
