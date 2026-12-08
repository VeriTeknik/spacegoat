/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "hub.h"

#include <ctype.h>
#include <curl/curl.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define ENROLL_PATH "/api/ops/devices/enroll"

typedef struct {
  char *buf;
  size_t cap, received; /* at most cap + 1 bytes are kept: one more than the core reads, so longer is seen as longer */
  uint32_t retry_after_s;
  /* A streamed answer (sg_hub_stream): the body goes to `stream`, after its `head` has seen the status and these. */
  const sg_hub_stream *stream;
  void *stream_ctx;
  CURL *curl;
  int head_said, refused;
  int64_t length;            /* Content-Length, -1: none */
  char content_range[80];    /* Content-Range's value, "" none */
  int have_range;
  int too_long; /* the body passed cap + 1 bytes and the transfer was stopped there */
} answer;

int sg_hub_origin_ok(const char *origin) {
  const char *p = origin;
  size_t host = 0;
  if (!origin || strlen(origin) >= SG_HUB_URL_MAX || strncmp(p, "https://", 8) != 0) return -1;
  for (p += 8; isalnum((unsigned char)*p) || *p == '.' || *p == '-'; p++) host++;
  if (!host) return -1;
  if (*p == ':') {
    size_t digits = 0;
    unsigned long port = 0;
    for (p++; isdigit((unsigned char)*p); p++) {
      port = port * 10u + (unsigned long)(*p - '0');
      digits++;
    }
    if (!digits || digits > 5 || port == 0 || port > 65535) return -1;
  }
  return *p == 0 ? 0 : -1;
}

int sg_hub_url(char *out, size_t cap, const char *origin, const char *path) {
  int n;
  if (!out || cap == 0) return -1;
  n = snprintf(out, cap, "%s%s", origin, path);
  if (n < 0 || (size_t)n >= cap) {
    out[0] = 0;
    return -1;
  }
  return 0;
}

int sg_hub_global_init(void) {
  /* A TLS library that finds this in its environment writes the session keys to a file. */
  unsetenv("SSLKEYLOGFILE");
  return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1;
}

/* The streamed answer's head, once, before its first body byte or at its end when it had none. */
static int say_head(answer *a) {
  long status = 0;
  if (a->head_said) return !a->refused;
  a->head_said = 1;
  curl_easy_getinfo(a->curl, CURLINFO_RESPONSE_CODE, &status);
  a->refused = !a->stream->head(a->stream_ctx, (int)status, a->length, a->have_range ? a->content_range : NULL);
  return !a->refused;
}

static size_t on_body(char *data, size_t size, size_t count, void *ctx) {
  answer *a = ctx;
  size_t n = size * count, room, keep;
  if (a->stream) {
    /* Nothing reaches the file before the status and the headers were judged; a refusal ends the transfer. */
    if (!say_head(a)) return 0;
    return a->stream->body(a->stream_ctx, (const uint8_t *)data, n) ? n : 0;
  }
  room = a->cap + 1 - a->received;
  keep = n < room ? n : room;
  memcpy(a->buf + a->received, data, keep);
  a->received += keep;
  /* Once one byte more than the cap is kept the body is known to be too long: the transfer stops there, and the
   * request still ends as an answer, with its status and that length (exchange), not as a lost connection. */
  if (keep < n || a->received > a->cap) {
    a->too_long = 1;
    return 0;
  }
  return n;
}

/* Retry-After as a number of seconds; a date, or anything else, is no instruction (0). A number of any length is
 * taken: past 100000 it stays there, which the core holds to its longest wait anyway. */
/* The value of header `name` in the line `data`, without the spaces around it and the line end; NULL when the line is
 * another header. */
static const char *header_value(const char *data, size_t n, const char *name, size_t *len) {
  size_t k = strlen(name), i;
  if (n <= k || strncasecmp(data, name, k) != 0) return NULL;
  for (i = k; i < n && (data[i] == ' ' || data[i] == '\t'); i++) {}
  *len = n - i;
  while (*len && (data[i + *len - 1] == '\r' || data[i + *len - 1] == '\n' || data[i + *len - 1] == ' ')) (*len)--;
  return data + i;
}

static size_t on_header(char *data, size_t size, size_t count, void *ctx) {
  answer *a = ctx;
  size_t n = size * count, i = 12, len;
  uint32_t seconds = 0;
  int digits = 0;
  const char *v;
  if (a->stream) {
    /* A new status line starts a new answer: what an earlier one said is not this one's. */
    if (n >= 5 && strncmp(data, "HTTP/", 5) == 0) {
      a->length = -1;
      a->have_range = 0;
      a->content_range[0] = 0;
    } else if ((v = header_value(data, n, "Content-Length:", &len)) != NULL) {
      int64_t length = 0;
      size_t j;
      for (j = 0; j < len && v[j] >= '0' && v[j] <= '9' && length < 100000000000LL; j++) length = length * 10 + (v[j] - '0');
      a->length = len > 0 && j == len ? length : -1;
    } else if ((v = header_value(data, n, "Content-Range:", &len)) != NULL) {
      /* One that does not fit is unreadable: kept as an empty value, never cut short into another one. */
      a->have_range = 1;
      if (len < sizeof a->content_range) {
        memcpy(a->content_range, v, len);
        a->content_range[len] = 0;
      } else {
        a->content_range[0] = 0;
      }
    }
  }
  if (n < 13 || strncasecmp(data, "Retry-After:", 12) != 0) return n;
  while (i < n && (data[i] == ' ' || data[i] == '\t')) i++;
  for (; i < n && data[i] != '\r' && data[i] != '\n'; i++) {
    if (data[i] < '0' || data[i] > '9') return n;
    if (seconds < 100000u) seconds = seconds * 10u + (uint32_t)(data[i] - '0');
    digits++;
  }
  if (digits) a->retry_after_s = seconds;
  return n;
}

/* The threads of this process now, from /proc; -1 where that cannot be read (not Linux). */
static int thread_count(void) {
  DIR *dir = opendir("/proc/self/task");
  struct dirent *e;
  int n = 0;
  if (!dir) return -1;
  while ((e = readdir(dir)) != NULL) n += e->d_name[0] != '.';
  closedir(dir);
  return n;
}

/*
 * 1 when too many name lookups that ran out of time are still out to start another request. Each one left behind
 * (`quick` below) keeps a resolver thread until the system's resolver gives up, which its settings decide, not this
 * program: a resolver that stays stuck would let them pile up for as long as the program runs. So the threads are
 * counted before every request, against the count before the first one; while SG_RESOLVER_LEFTOVER_MAX or more are
 * left over, no request is made and it ends at once as "no network". The process then never has more than that many
 * threads beside its own, the one of a request that is out included. Said once when it starts and once when it ends.
 * Only the worker makes requests, so this needs no lock.
 */
static int lookups_piled_up(void) {
  static int base = -1, refusing = 0;
  int n = thread_count(), left;
  if (n < 0) return 0;
  if (base < 0) base = n;
  left = n - base;
  if (left >= SG_RESOLVER_LEFTOVER_MAX) {
    if (!refusing) fprintf(stderr, "sg: %d name lookups that ran out of time are still out; no request is made until fewer are\n", left);
    refusing = 1;
    return 1;
  }
  if (refusing) fprintf(stderr, "sg: the name lookups that ran out of time are over; requests are made again\n");
  refusing = 0;
  return 0;
}

/* One signed request. `body` NULL: a request without one, sent without a Content-Length. `connect_ms` bounds the
 * name lookup and the connecting, `total_ms` the whole of it, as wall-clock time: libcurl's own limits, which reach
 * the name lookup only with a resolver that does not block (sg_hub_views_bounded). Even then libcurl waits at the end
 * for a lookup that ran out of time, unless `quick`: then it is left behind, and the request ends at its limit. */
static sg_transport exchange(const sg_hub_config *cfg, const sg_identity *id, const char *method, const char *path,
                             const char *principal, const char *body, size_t body_len, long connect_ms, long total_ms,
                             int quick, answer *a, long *status, const char *extra_header) {
  char url[SG_HUB_REQUEST_URL_MAX], timestamp[24], signature[87], header[160];
  struct curl_slist *headers = NULL;
  sg_transport result = SG_TRANSPORT_NETWORK;
  CURL *curl;
  CURLcode code;
  a->received = 0;
  a->retry_after_s = 0;
  if (a->buf) a->buf[0] = 0;
  a->head_said = a->refused = 0;
  a->length = -1;
  a->have_range = 0;
  a->content_range[0] = 0;
  a->too_long = 0;
  *status = 0;
  if (sg_hub_origin_ok(cfg->origin) != 0 || sg_hub_url(url, sizeof url, cfg->origin, path) != 0 || lookups_piled_up()) return result;
  snprintf(timestamp, sizeof timestamp, "%010lld", (long long)time(NULL));
  if (sg_sign_request(id, principal, method, path, timestamp, (const uint8_t *)(body ? body : ""), body_len, signature) != 0) return result;
  curl = curl_easy_init();
  if (!curl) return result;
  snprintf(header, sizeof header, "X-VT-Principal: %s", principal);
  headers = curl_slist_append(headers, header);
  headers = curl_slist_append(headers, "X-VT-Key-Id: " SG_KEY_ID);
  snprintf(header, sizeof header, "X-VT-Timestamp: %s", timestamp);
  headers = curl_slist_append(headers, header);
  snprintf(header, sizeof header, "X-VT-Signature: %s", signature);
  headers = curl_slist_append(headers, header);
  headers = curl_slist_append(headers, "Accept:");
  headers = curl_slist_append(headers, "Expect:");
  if (body) headers = curl_slist_append(headers, "Content-Type: application/json");
  if (extra_header) headers = curl_slist_append(headers, extra_header);
  curl_easy_setopt(curl, CURLOPT_URL, url);
  curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
  curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L); /* the signed headers would go with a redirect */
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, connect_ms);
  if (total_ms > 0) {
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, total_ms);
  } else {
    /* A file of any size: no limit on the whole, but a transfer that stalls for a minute is lost. */
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 60L);
  }
  a->curl = curl;
#if LIBCURL_VERSION_NUM >= 0x075700
  if (quick) curl_easy_setopt(curl, CURLOPT_QUICK_EXIT, 1L);
#else
  (void)quick;
#endif
  curl_easy_setopt(curl, CURLOPT_NOPROXY, "*");
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "");
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
  curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
  if (cfg->ca_file[0]) {
    /* Instead of the system's roots, not beside them: the directory of roots is switched off as well. */
    curl_easy_setopt(curl, CURLOPT_CAINFO, cfg->ca_file);
    curl_easy_setopt(curl, CURLOPT_CAPATH, NULL);
  }
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, a);
  curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
  curl_easy_setopt(curl, CURLOPT_HEADERDATA, a);
  if (body) {
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body_len);
  }
  code = curl_easy_perform(curl);
  if (a->stream) {
    /* An answer with no body is judged by its head alone; a refusal by `head` or `body` ended the transfer. */
    if (code == CURLE_OK) {
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
      (void)say_head(a);
      result = SG_TRANSPORT_OK;
    } else {
      if (a->head_said) curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
      result = SG_TRANSPORT_NETWORK;
    }
  } else if (code == CURLE_OK || (code == CURLE_WRITE_ERROR && a->too_long)) {
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, status);
    result = SG_TRANSPORT_OK;
  } else {
    /* A certificate that did not verify is told apart from "no route": the screen says which. A reset or a timeout
     * inside the handshake is the network's doing, and the screen must not accuse a certificate for it. A reply
     * cut short is not a reply. */
    result = (code == CURLE_PEER_FAILED_VERIFICATION || code == CURLE_SSL_CACERT_BADFILE || code == CURLE_SSL_ISSUER_ERROR ||
              code == CURLE_SSL_PINNEDPUBKEYNOTMATCH || code == CURLE_SSL_INVALIDCERTSTATUS)
                 ? SG_TRANSPORT_TLS : SG_TRANSPORT_NETWORK;
    if (a->buf) sg_wipe(a->buf, a->cap + 2);
    a->received = 0;
    a->retry_after_s = 0;
  }
  /* The status code only: a body can carry the device id or the company's data, a request the pairing code. */
  fprintf(stderr, "sg: %s %s: %s %ld\n", method, path, result == SG_TRANSPORT_OK ? "status" : result == SG_TRANSPORT_TLS ? "tls" : "network", *status);
  curl_slist_free_all(headers);
  curl_easy_cleanup(curl);
  sg_wipe(signature, sizeof signature);
  return result;
}

void sg_hub_enroll(const sg_hub_config *cfg, const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf) {
  char public_key[52], body[160];
  answer a = {body_buf, SG_ENROLL_BODY_MAX, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  size_t body_len;
  long status = 0;
  memset(reply, 0, sizeof *reply);
  reply->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  sg_public_key_string(id, public_key);
  body_len = sg_enroll_body(public_key, code, body, sizeof body);
  if (body_len == 0) return;
  reply->transport = exchange(cfg, id, "POST", ENROLL_PATH, "device-enroll", body, body_len, 10000L, 20000L, 0, &a, &status, NULL);
  sg_wipe(body, sizeof body);
  if (reply->transport != SG_TRANSPORT_OK) return;
  reply->http_status = (int)status;
  reply->body = body_buf;
  reply->body_len = a.received;
}

void sg_hub_status(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, sg_status_reply *reply, char *body_buf) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
  answer a = {body_buf, SG_STATUS_BODY_MAX, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  long status = 0;
  memset(reply, 0, sizeof *reply);
  reply->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  if (sg_device_principal(device_id, principal) != 0) return;
  /* The worker's one job while it is out: a name lookup that gets no answer is left behind at the limit, not waited
   * for (tests/silent_lookup_test.py). */
  reply->transport = exchange(cfg, id, "GET", SG_STATUS_PATH, principal, NULL, 0, 10000L, 20000L, 1, &a, &status, NULL);
  if (reply->transport != SG_TRANSPORT_OK) return;
  reply->http_status = (int)status;
  reply->body = body_buf;
  reply->body_len = a.received;
  reply->retry_after_s = a.retry_after_s;
}

int sg_hub_views_bounded(void) {
  const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
  /* A resolver that blocks the calling thread cannot be timed out without signals, which a threaded program must not
   * use; and a libcurl too old to leave a timed-out lookup behind waits for it at the end of the request. */
  return v && (v->features & CURL_VERSION_ASYNCHDNS) && v->version_num >= 0x075700 && LIBCURL_VERSION_NUM >= 0x075700;
}

void sg_hub_views(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path,
                  sg_hubviews_reply *reply, char *body_buf) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
  answer a = {body_buf, SG_HUBVIEWS_BODY_MAX, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  const long limit_ms = (long)SG_HUBVIEWS_TIMEOUT_S * 1000L;
  long status = 0;
  memset(reply, 0, sizeof *reply);
  body_buf[0] = 0;
  if (!path || strncmp(path, SG_HUBVIEWS_PATH, sizeof SG_HUBVIEWS_PATH - 1) != 0 || sg_device_principal(device_id, principal) != 0) return;
  /* One limit for the name lookup, the connecting, the secure channel and the answer together; a lookup still
   * running when it is reached is left behind. What comes before the transfer (signing) takes a millisecond. */
  if (exchange(cfg, id, "GET", path, principal, NULL, 0, limit_ms, limit_ms, 1, &a, &status, NULL) != SG_TRANSPORT_OK) return;
  reply->http_status = (int)status;
  reply->body = body_buf;
  reply->body_len = a.received;
}

/* ---- the update requests (spec/update.md, sections 7 to 9), signed as the status request ---- */

void sg_hub_get(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, char *body_buf,
                size_t cap, int *http_status, size_t *body_len) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
  answer a = {body_buf, cap, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  long status = 0;
  *http_status = 0;
  *body_len = 0;
  body_buf[0] = 0;
  if (sg_device_principal(device_id, principal) != 0) return;
  if (exchange(cfg, id, "GET", path, principal, NULL, 0, 10000L, 30000L, 1, &a, &status, NULL) != SG_TRANSPORT_OK) return;
  *http_status = (int)status;
  *body_len = a.received;
}

void sg_hub_post(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, const char *body,
                 size_t len, int *http_status) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1], ignored[66];
  answer a = {ignored, sizeof ignored - 2, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  long status = 0;
  *http_status = 0;
  if (sg_device_principal(device_id, principal) != 0) return;
  if (exchange(cfg, id, "POST", path, principal, body, len, 10000L, 30000L, 1, &a, &status, NULL) != SG_TRANSPORT_OK) return;
  *http_status = (int)status;
}

int sg_hub_stream_get(const sg_hub_config *cfg, const sg_identity *id, const char *device_id, const char *path, int64_t start,
                      const sg_hub_stream *stream, void *stream_ctx) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1], range[48];
  answer a = {NULL, 0, 0, 0, NULL, NULL, NULL, 0, 0, -1, "", 0, 0};
  long status = 0;
  a.stream = stream;
  a.stream_ctx = stream_ctx;
  if (sg_device_principal(device_id, principal) != 0) return 0;
  /* `bytes=<start>-`, digits only: never signed, and the device checks every byte it is sent. */
  if (start >= 0) snprintf(range, sizeof range, "Range: bytes=%lld-", (long long)start);
  return exchange(cfg, id, "GET", path, principal, NULL, 0, 10000L, 0L, 1, &a, &status, start >= 0 ? range : NULL) == SG_TRANSPORT_OK;
}
