/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the views request (sg_hub_views) against a stand-in HTTP client that plays one scripted answer and
 * keeps what it was asked: that it is signed as the status request, that every status passes through, that a reply
 * not received whole is no answer, and that a body past SG_HUBVIEWS_BODY_MAX arrives one byte longer and is refused,
 * never cut to the bound. The status and enroll requests check that they still send what they sent, within
 * SG_HUB_EXCHANGE_BUDGET_MS.
 *   cc -Wall -Wextra -Werror -DCONFIG_SG_HUB_URL='"https://hub.example.invalid"' -I tests/stubs -I . \
 *     -I ../../../core/include -I ../../../core/third_party/monocypher tests/hub_client_test.c hub_client.c \
 *     ../../../core/src/[all .c files] ../../../core/third_party/monocypher/monocypher.c \
 *     ../../../core/third_party/monocypher/monocypher-ed25519.c -lm -o /tmp/hub_client_test && /tmp/hub_client_test
 * (from boards/esp-common/sg_esp)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "hub_client.h"
#include "net.h"

static int failures;
#define CHECK(c)                                                         \
  do {                                                                   \
    if (!(c)) {                                                          \
      fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #c);       \
      failures++;                                                        \
    }                                                                    \
  } while (0)

#define DEVICE_ID "0b6f6a2e-3c1d-4e5f-8a9b-0c1d2e3f4a5b"
#define HUB "https://hub.example.invalid"

/* The answer the stand-in plays, and what it was asked. */
static struct {
  /* script */
  esp_err_t open_err;
  int tls_code, tls_flags;
  int status;
  const char *body;
  size_t body_len;
  size_t fail_after; /* a read error once this many body bytes went out; (size_t)-1: none */
  int cut_short;     /* the connection closes before the whole body arrived */
  const char *retry_after;
  int64_t open_us, headers_us, read_us; /* how long the headers and each read take on the fake clock */
  /* record */
  int inits, opens, cleanups;
  char url[512];
  esp_http_client_method_t method;
  int timeout_ms, write_len;
  int redirects_off, keep_alive;
  char principal[64], key_id[32], timestamp[32], signature[100];
  int content_type;
  size_t sent;
  int set_timeouts, fetches, reads;
  int over_budget;        /* a timeout set past what was left of the call's budget */
  uint32_t budget_ms;     /* that budget: the views budget unless a test says otherwise */
  esp_http_client_event_t ev;
  http_event_handle_cb handler;
  void *user_data;
} http;

static struct sg_test_http_client { int unused; } the_client;

/* The fake monotonic clock: it starts at 0 with every script and moves only when the stand-in client says so. */
static int64_t now_us;
int64_t esp_timer_get_time(void) { return now_us; }

static void script(int status, const char *body, size_t len) {
  memset(&http, 0, sizeof http);
  http.status = status;
  http.body = body;
  http.body_len = len;
  http.fail_after = (size_t)-1;
  http.budget_ms = SG_HUBVIEWS_TIMEOUT_S * 1000u;
  now_us = 0;
}

esp_err_t esp_crt_bundle_attach(void *conf) { (void)conf; return ESP_OK; }

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *c) {
  http.inits++;
  snprintf(http.url, sizeof http.url, "%s", c->url);
  http.method = c->method;
  http.timeout_ms = c->timeout_ms;
  http.redirects_off = c->disable_auto_redirect && c->max_redirection_count == 0;
  http.keep_alive = c->keep_alive_enable;
  http.handler = c->event_handler;
  http.user_data = c->user_data;
  return &the_client;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t client, const char *key, const char *value) {
  (void)client;
  if (strcmp(key, "X-VT-Principal") == 0) snprintf(http.principal, sizeof http.principal, "%s", value);
  else if (strcmp(key, "X-VT-Key-Id") == 0) snprintf(http.key_id, sizeof http.key_id, "%s", value);
  else if (strcmp(key, "X-VT-Timestamp") == 0) snprintf(http.timestamp, sizeof http.timestamp, "%s", value);
  else if (strcmp(key, "X-VT-Signature") == 0) snprintf(http.signature, sizeof http.signature, "%s", value);
  else if (strcmp(key, "Content-Type") == 0) http.content_type = 1;
  return ESP_OK;
}

esp_err_t esp_http_client_set_timeout_ms(esp_http_client_handle_t client, int timeout_ms) {
  int64_t left_ms = (int64_t)http.budget_ms - now_us / 1000;
  (void)client;
  http.set_timeouts++;
  if (timeout_ms <= 0 || timeout_ms > left_ms + 1) http.over_budget++;
  return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len) {
  (void)client;
  http.opens++;
  http.write_len = write_len;
  now_us += http.open_us;
  return http.open_err;
}

int esp_http_client_write(esp_http_client_handle_t client, const char *buffer, int len) {
  (void)client; (void)buffer;
  return len;
}

int64_t esp_http_client_fetch_headers(esp_http_client_handle_t client) {
  http.fetches++;
  if (http.retry_after && http.handler) {
    http.ev.event_id = HTTP_EVENT_ON_HEADER;
    http.ev.client = client;
    http.ev.user_data = http.user_data;
    http.ev.header_key = "Retry-After";
    http.ev.header_value = (char *)http.retry_after;
    http.handler(&http.ev);
  }
  now_us += http.headers_us;
  return (int64_t)http.body_len;
}

int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len) {
  size_t left, n;
  (void)client;
  http.reads++;
  now_us += http.read_us;
  if (http.sent >= http.fail_after) return -1;
  left = (http.cut_short ? http.body_len / 2 : http.body_len) - http.sent;
  n = left < (size_t)len ? left : (size_t)len;
  if (n > 700) n = 700; /* in pieces, as a socket hands it over */
  if (http.fail_after != (size_t)-1 && http.sent + n > http.fail_after) n = http.fail_after - http.sent;
  memcpy(buffer, http.body + http.sent, n);
  http.sent += n;
  return (int)n;
}

bool esp_http_client_is_complete_data_received(esp_http_client_handle_t client) {
  (void)client;
  return http.sent == http.body_len;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client) { (void)client; return http.status; }

esp_err_t esp_http_client_get_and_clear_last_tls_error(esp_http_client_handle_t client, int *code, int *flags) {
  (void)client;
  *code = http.tls_code;
  *flags = http.tls_flags;
  return ESP_OK;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t client) { (void)client; return ESP_OK; }
esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client) { (void)client; http.cleanups++; return ESP_OK; }

/* A joined station with a known clock, unless a test says otherwise. */
static int net_station = 1;
sg_net_mode_t sg_net_mode(void) { return net_station ? SG_NET_STATION : SG_NET_SETUP; }
bool sg_net_connected(void) { return true; }
bool sg_net_clock_known(void) { return true; }

static sg_identity id;
static char buf[SG_HUB_VIEWS_BUF];

/* The signature the request carried is the one the core makes of GET `path` with the empty body, the device's
 * principal and the timestamp it was sent with: the canonical string of the status request, on the views path. */
static void check_signed(const char *path, int timeout_ms) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1], expect[87];
  CHECK(sg_device_principal(DEVICE_ID, principal) == 0);
  CHECK(strcmp(http.principal, principal) == 0);
  CHECK(strcmp(http.key_id, SG_KEY_ID) == 0);
  CHECK(strlen(http.timestamp) == 10);
  CHECK(sg_sign_request(&id, principal, "GET", path, http.timestamp, (const uint8_t *)"", 0, expect) == 0);
  CHECK(strcmp(http.signature, expect) == 0);
  CHECK(http.method == HTTP_METHOD_GET);
  CHECK(http.write_len == 0 && !http.content_type);
  CHECK(http.redirects_off && !http.keep_alive);
  CHECK(http.timeout_ms == timeout_ms);
  CHECK(http.inits == http.cleanups);
}

static void views(const char *path, sg_hubviews_reply *r) {
  memset(r, 0xA5, sizeof *r);
  sg_hub_views(&id, DEVICE_ID, path, r, buf);
}

#define BODY_V1 "{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[]}"

/* A views body of exactly `len` bytes that parses whole: spaces before it, which JSON allows. */
static char *padded_body(size_t len) {
  char *b = malloc(len);
  size_t k = sizeof BODY_V1 - 1;
  memset(b, ' ', len - k);
  memcpy(b + len - k, BODY_V1, k);
  return b;
}

int main(void) {
  uint8_t seed[32];
  sg_hubviews_reply r;
  sg_hubviews held;
  static const int statuses[] = {200, 301, 302, 304, 400, 401, 403, 404, 429, 500, 503};
  size_t i;
  char *big;

  memset(seed, 7, sizeof seed);
  sg_identity_from_seed(&id, seed);

  /* 200: the body as received, signed as the status request on the views path, sent to the origin and that path. */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 200);
  CHECK(r.body == buf && r.body_len == sizeof BODY_V1 - 1 && memcmp(r.body, BODY_V1, r.body_len) == 0);
  CHECK(strcmp(http.url, HUB SG_HUBVIEWS_PATH "tr") == 0);
  check_signed(SG_HUBVIEWS_PATH "tr", SG_HUBVIEWS_TIMEOUT_S * 1000);
  memset(&held, 0, sizeof held);
  CHECK(sg_hubviews_parse(r.body, r.body_len, &held) == SG_HUBVIEWS_OK);
  views(SG_HUBVIEWS_PATH "en", &r);
  CHECK(strcmp(http.url, HUB SG_HUBVIEWS_PATH "en") == 0);
  check_signed(SG_HUBVIEWS_PATH "en", SG_HUBVIEWS_TIMEOUT_S * 1000);

  /* Every status the hub service answers is passed on as it is, with what came with it; the core reads it. */
  for (i = 0; i < sizeof statuses / sizeof statuses[0]; i++) {
    script(statuses[i], "{}", 2);
    http.retry_after = "120";
    views(SG_HUBVIEWS_PATH "tr", &r);
    CHECK(r.http_status == statuses[i]);
    /* A 401 is decided by its status line: its body is not read (spec/device.md 7.7), so it comes with none. */
    CHECK(r.body == buf && r.body_len == (statuses[i] == 401 ? 0u : 2u));
    CHECK(http.redirects_off && http.inits == 1); /* a redirect is passed on, never followed */
  }

  /* No answer: http_status 0, no body. A connection that failed, a certificate that did not verify, a reply that
   * could not be read or was cut short. */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.open_err = ESP_FAIL;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0 && buf[0] == 0);
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.open_err = ESP_FAIL;
  http.tls_code = 0x2700;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.fail_after = 10;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);
  for (i = 0; i < sizeof buf; i++) CHECK(buf[i] == 0); /* what was read of it is wiped */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.cut_short = 1;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);

  /* A 401 whose body is cut short, or cannot be read, is still a 401: the body of a 401 is never read (spec/device.md
   * sections 3, 7.2 and 7.7), so the views, the status and the enrollment request all see the refusal. */
  for (i = 0; i < 2; i++) {
    static char status_buf[SG_HUB_STATUS_BUF], enroll_buf[SG_HUB_BODY_BUF];
    sg_status_reply s;
    sg_enroll_reply e;
    script(401, "{\"error\":\"unauthorized\"}", 26);
    if (i) http.fail_after = 0;
    else http.cut_short = 1;
    views(SG_HUBVIEWS_PATH "tr", &r);
    CHECK(r.http_status == 401 && r.body == buf && r.body_len == 0);
    CHECK(http.reads == 0 && http.inits == http.cleanups);
    script(401, "{\"error\":\"unauthorized\"}", 26);
    if (i) http.fail_after = 0;
    else http.cut_short = 1;
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.transport == SG_TRANSPORT_OK && s.http_status == 401 && s.body_len == 0);
    script(401, "{\"error\":\"unauthorized\"}", 26);
    if (i) http.fail_after = 0;
    else http.cut_short = 1;
    sg_hub_enroll(&id, "ACDEFGHJ", &e, enroll_buf);
    CHECK(e.transport == SG_TRANSPORT_OK && e.http_status == 401 && e.body_len == 0);
  }
  /* Any other status cut short is still no answer. */
  script(403, "{\"error\":\"forbidden\"}", 23);
  http.cut_short = 1;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);

  /* The bound: SG_HUBVIEWS_BODY_MAX bytes are a body; one more, or many more, arrive SG_HUBVIEWS_BODY_MAX + 1 bytes
   * long, so that the core refuses them whole and keeps what it held. Never cut to the bound and taken. */
  big = padded_body(SG_HUBVIEWS_BODY_MAX);
  script(200, big, SG_HUBVIEWS_BODY_MAX);
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 200 && r.body_len == SG_HUBVIEWS_BODY_MAX);
  memset(&held, 0, sizeof held);
  CHECK(sg_hubviews_parse(r.body, r.body_len, &held) == SG_HUBVIEWS_OK);
  free(big);
  {
    static const size_t over[] = {SG_HUBVIEWS_BODY_MAX + 1, SG_HUBVIEWS_BODY_MAX + 2, 3 * SG_HUBVIEWS_BODY_MAX};
    for (i = 0; i < sizeof over / sizeof over[0]; i++) {
      sg_hubviews before;
      big = padded_body(over[i]);
      script(200, big, over[i]);
      views(SG_HUBVIEWS_PATH "tr", &r);
      CHECK(r.http_status == 200 && r.body == buf && r.body_len == SG_HUBVIEWS_BODY_MAX + 1);
      CHECK(http.sent == SG_HUBVIEWS_BODY_MAX + 1); /* reading stops there */
      memset(&held, 0x5C, sizeof held);
      before = held;
      CHECK(sg_hubviews_parse(r.body, r.body_len, &held) == SG_HUBVIEWS_BAD);
      CHECK(memcmp(&before, &held, sizeof held) == 0);
      free(big);
    }
  }

  /* SG_HUBVIEWS_TIMEOUT_S: an answer complete within it is taken, and no step is given more time than is left. */
  big = padded_body(2000);
  script(200, big, 2000);
  http.headers_us = 1000000;
  http.read_us = 900000; /* 3 reads of 700 bytes and the one that sees the end: 4.6 s in all */
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 200 && r.body_len == 2000);
  CHECK(http.set_timeouts > 0 && http.over_budget == 0);
  /* Reads that carry it past the budget: no answer, and nothing of the body is kept. */
  script(200, big, 2000);
  http.read_us = 2000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);
  CHECK(http.reads <= 3 && http.over_budget == 0 && http.inits == http.cleanups);
  for (i = 0; i < sizeof buf; i++) CHECK(buf[i] == 0);
  /* The last read ends past the budget, though it brought the whole body: still no answer. */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.read_us = 3000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);
  /* A connection and secure channel that took the whole budget: no header is fetched and nothing is read. */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.open_us = 5000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && http.fetches == 0 && http.reads == 0 && http.inits == http.cleanups);
  /* Headers that arrive past the budget: no read is made. */
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  http.headers_us = 6000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && http.reads == 0);
  /* A 401 is decided from its headers alone, but only within the budget: one whose headers arrive past it is no
   * answer, like the 200 above. */
  script(401, "", 0);
  http.headers_us = 6000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0 && http.reads == 0 && http.inits == http.cleanups);
  /* The same 401 within it is a 401. */
  script(401, "", 0);
  http.headers_us = 1000000;
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(r.http_status == 401 && r.body_len == 0 && http.reads == 0);
  free(big);

  /* Nothing is sent for a path that is not a views path, one too long to send whole, or a device id that is not one. */
  {
    char long_path[SG_HUB_VIEWS_PATH_MAX + 2];
    const char *bad_paths[] = {NULL, "", SG_STATUS_PATH, "/api/ops/devices/view/tr", "/API/ops/devices/views/tr", long_path};
    memset(long_path, 'a', sizeof long_path - 1);
    memcpy(long_path, SG_HUBVIEWS_PATH, sizeof SG_HUBVIEWS_PATH - 1);
    long_path[sizeof long_path - 1] = 0;
    for (i = 0; i < sizeof bad_paths / sizeof bad_paths[0]; i++) {
      script(200, BODY_V1, sizeof BODY_V1 - 1);
      views(bad_paths[i], &r);
      CHECK(http.inits == 0 && http.opens == 0);
      CHECK(r.http_status == 0 && r.body == NULL && r.body_len == 0);
    }
    /* The longest path that is sent is sent whole. */
    long_path[SG_HUB_VIEWS_PATH_MAX] = 0;
    script(200, BODY_V1, sizeof BODY_V1 - 1);
    views(long_path, &r);
    CHECK(http.inits == 1 && r.http_status == 200);
    CHECK(strlen(http.url) == sizeof HUB - 1 + SG_HUB_VIEWS_PATH_MAX && strcmp(http.url + sizeof HUB - 1, long_path) == 0);
  }
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  memset(&r, 0xA5, sizeof r);
  sg_hub_views(&id, "not-a-device-id", SG_HUBVIEWS_PATH "tr", &r, buf);
  CHECK(http.inits == 0 && r.http_status == 0 && r.body == NULL && r.body_len == 0);

  /* While the setup network is open nothing goes to the hub service. */
  net_station = 0;
  script(200, BODY_V1, sizeof BODY_V1 - 1);
  views(SG_HUBVIEWS_PATH "tr", &r);
  CHECK(http.inits == 0 && r.http_status == 0 && r.body == NULL);
  net_station = 1;

  /* The status request: its path, its signature, its body bound and its Retry-After, and SG_HUB_EXCHANGE_BUDGET_MS
   * over the whole exchange, so that the worker's lane (SG_HUB_LANE_BOUND_MS) never waits on it without end. */
  {
    static char status_buf[SG_HUB_STATUS_BUF], enroll_buf[SG_HUB_BODY_BUF];
    sg_status_reply s;
    sg_enroll_reply e;
    script(429, "{}", 2);
    http.budget_ms = SG_HUB_EXCHANGE_BUDGET_MS;
    http.retry_after = "42";
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.transport == SG_TRANSPORT_OK && s.http_status == 429 && s.retry_after_s == 42);
    CHECK(s.body == status_buf && s.body_len == 2);
    CHECK(strcmp(http.url, HUB SG_STATUS_PATH) == 0);
    check_signed(SG_STATUS_PATH, 10000);                   /* each step still at most 10 s */
    CHECK(http.set_timeouts > 0 && http.over_budget == 0); /* and none with more than is left of the whole */
    /* A hub that answers within the budget, however slowly, is heard. */
    script(200, "{}", 2);
    http.budget_ms = SG_HUB_EXCHANGE_BUDGET_MS;
    http.open_us = 8000000;
    http.headers_us = 8000000;
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.transport == SG_TRANSPORT_OK && s.http_status == 200 && s.body_len == 2);
    CHECK(http.over_budget == 0);
    /* Headers past it: no answer, whatever they say. */
    script(200, "{}", 2);
    http.budget_ms = SG_HUB_EXCHANGE_BUDGET_MS;
    http.open_us = 8000000;
    http.headers_us = 13000000;
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.http_status != 200 && s.body_len == 0);
    CHECK(http.over_budget == 0 && http.inits == http.cleanups);
    /* Enrolling has the same budget. */
    script(200, "{}", 2);
    http.budget_ms = SG_HUB_EXCHANGE_BUDGET_MS;
    http.open_us = 8000000;
    http.headers_us = 13000000;
    sg_hub_enroll(&id, "ACDEFGHJ", &e, enroll_buf);
    CHECK(e.http_status != 200 && e.body_len == 0);
    CHECK(http.timeout_ms == 10000 && http.set_timeouts > 0 && http.over_budget == 0);
    big = malloc(SG_STATUS_BODY_MAX + 10);
    memset(big, ' ', SG_STATUS_BODY_MAX + 10);
    script(200, big, SG_STATUS_BODY_MAX + 10);
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.transport == SG_TRANSPORT_OK && s.body_len == SG_STATUS_BODY_MAX + 1);
    free(big);
    script(200, "{}", 2);
    http.open_err = ESP_FAIL;
    http.tls_code = 0x2700;
    sg_hub_status(&id, DEVICE_ID, &s, status_buf);
    CHECK(s.transport == SG_TRANSPORT_TLS && s.http_status == 0);
  }

  sg_identity_wipe(&id);
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("hub client: all checks passed\n");
  return 0;
}
