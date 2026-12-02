/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The two signed requests a display device makes (spec/device.md, sections 3 and 7), over libcurl. */
#ifndef SG_HUB_H
#define SG_HUB_H
#include <stddef.h>

#include "sg/core.h"

#define SG_HUB_URL_MAX 128

typedef struct {
  char origin[SG_HUB_URL_MAX]; /* https://host[:port], nothing after it */
  char ca_file[256];           /* empty: the system's roots. A development build may name a root to trust INSTEAD of them */
} sg_hub_config;

/* 0 when `origin` is https://host[:port] and nothing else. A device is never set up to speak plain HTTP. */
int sg_hub_origin_ok(const char *origin);
/* Once, before any thread is started. */
int sg_hub_global_init(void);
/* `body_buf` holds SG_ENROLL_BODY_MAX + 2 bytes; the reply points into it. */
void sg_hub_enroll(const sg_hub_config *cfg, const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf);
/* `body_buf` holds SG_STATUS_BODY_MAX + 2 bytes. */
void sg_hub_status(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, sg_status_reply *reply, char *body_buf);
#endif
