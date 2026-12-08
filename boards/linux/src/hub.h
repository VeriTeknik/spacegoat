/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The signed requests a display device makes (spec/device.md, sections 3 and 7), over libcurl. */
#ifndef SG_HUB_H
#define SG_HUB_H
#include <stddef.h>
#include <stdint.h>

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
/* The longest path a request names (the artifact's, /api/ops/devices/artifact/ and 64 hex digits, is 90). */
#define SG_HUB_PATH_MAX 127
/* The URL of a request: `origin` then `path`, whole into `out` (`cap` bytes), or -1 and nothing sent: a URL cut short
 * would name another resource than the one the request signs. */
#define SG_HUB_REQUEST_URL_MAX (SG_HUB_URL_MAX + SG_HUB_PATH_MAX + 1)
int sg_hub_url(char *out, size_t cap, const char *origin, const char *path);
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

/* What a streamed answer is handed (sg_hub_stream_get): `head` once, before its first body byte (or at its end when it
 * had none), with its status, Content-Length (-1: none) and Content-Range (NULL: none; "" when it was too long to
 * read); it returns 1 to take the body. `body` takes it piece by piece and returns 0 to stop. */
typedef struct {
  int (*head)(void *ctx, int http_status, int64_t length, const char *content_range);
  int (*body)(void *ctx, const uint8_t *data, size_t len);
} sg_hub_stream;

/* A signed GET on `path` whose body is kept in `body_buf` (cap + 2 bytes; at most cap + 1 are received, so that a
 * longer one is seen as longer). http_status 0: no answer. */
void sg_hub_get(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, char *body_buf,
                size_t cap, int *http_status, size_t *body_len);
/* A signed POST of a JSON body on `path`; its answer's body is dropped. http_status 0: no answer. */
void sg_hub_post(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, const char *body,
                 size_t len, int *http_status);
/* A signed GET on `path` streamed to `stream`, with `Range: bytes=<start>-` when `start` is not -1. No limit on the
 * whole transfer; one that stalls for a minute is lost. 1 when the answer came whole as its framing says. */
int sg_hub_stream_get(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, int64_t start,
                      const sg_hub_stream *stream, void *stream_ctx);
#endif
