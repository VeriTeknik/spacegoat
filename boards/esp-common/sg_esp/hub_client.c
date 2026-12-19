/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "hub_client.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "net.h"
#include "sdkconfig.h"

static const char *TAG = "sg_hub";
#define ENROLL_PATH "/api/ops/devices/enroll"

#ifdef CONFIG_SG_DEV_EXTRA_CA
extern const char dev_ca_start[] asm("_binary_sg_dev_ca_pem_start");
#define HAS_DEV_CA (CONFIG_SG_DEV_EXTRA_CA[0] != 0)
#else
#define HAS_DEV_CA 0
#endif

/* What one request brought back. */
typedef struct {
  sg_transport transport;
  int http_status;
  size_t received;
  uint32_t retry_after_s;
} exchange_result;

/* Retry-After as a number of seconds; a date, or anything else, is no instruction (0). A number of any length is
 * taken: past 100000 it stays there, which the core holds to its longest wait anyway. */
static esp_err_t on_event(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && event->user_data && strcasecmp(event->header_key, "Retry-After") == 0) {
    const char *p = event->header_value;
    uint32_t seconds = 0;
    if (!*p) return ESP_OK;
    for (; *p; p++) {
      if (*p < '0' || *p > '9') return ESP_OK;
      if (seconds < 100000u) seconds = seconds * 10u + (uint32_t)(*p - '0');
    }
    *(uint32_t *)event->user_data = seconds;
  }
  return ESP_OK;
}

/* The per-operation limit of every request: connecting, the secure channel, each read. */
#define OPERATION_TIMEOUT_MS 10000

/* Milliseconds left of a `budget_ms` budget that started at `start_us`, rounded up; 0 when it is spent. */
static int budget_left_ms(int64_t start_us, uint32_t budget_ms) {
  int64_t left_us = (int64_t)budget_ms * 1000 - (esp_timer_get_time() - start_us);
  if (left_us <= 0) return 0;
  left_us = (left_us + 999) / 1000;
  return left_us < OPERATION_TIMEOUT_MS ? (int)left_us : OPERATION_TIMEOUT_MS;
}

/*
 * One signed request. `body` may be NULL for a request without one. At most `cap` bytes of the answer are kept in
 * `body_buf` (cap + 1 bytes): one more than the core reads, so that a longer body is seen as longer.
 * `label` names the request in the log; nothing else about it is logged.
 * `budget_ms` 0: each operation has OPERATION_TIMEOUT_MS and the whole has no limit. Otherwise each blocking step
 * (connecting with the secure channel, the headers, every read) starts with at most what is left of `budget_ms`,
 * counted from the call, and an answer not complete within it is no answer (SG_TRANSPORT_NETWORK, nothing kept).
 * This bounds the outcome, not the duration: ESP-IDF gives every esp_transport_read inside one fetch_headers or read
 * call the whole timeout again, the name lookup has no timeout, and the handshake is not held to one, so a slow peer
 * can keep the call past `budget_ms`. The caller must not wait on it.
 */
/* Gives the client's next blocking step at most what is left of the budget; 0 when nothing is. */
static int with_budget(esp_http_client_handle_t client, int64_t start_us, uint32_t budget_ms) {
  int left = budget_left_ms(start_us, budget_ms);
  if (left == 0) return 0;
  esp_http_client_set_timeout_ms(client, left);
  return 1;
}

static void exchange(const sg_identity *id, const char *label, esp_http_client_method_t method, const char *method_name,
                     const char *path, const char *url, const char *principal, const char *body, size_t body_len,
                     char *body_buf, size_t cap, uint32_t budget_ms, exchange_result *result) {
  const int64_t start_us = budget_ms ? esp_timer_get_time() : 0;
  char timestamp[24], signature[87];
  esp_http_client_config_t cfg = {0};
  esp_http_client_handle_t client;
  esp_err_t err;
  size_t received = 0;

  memset(result, 0, sizeof *result);
  result->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  /* While the setup network is open, or before a network is joined, nothing goes to the hub service. */
  if (sg_net_mode() != SG_NET_STATION || !sg_net_connected() || !sg_net_clock_known()) return;

  snprintf(timestamp, sizeof timestamp, "%010" PRId64, (int64_t)time(NULL));
  if (sg_sign_request(id, principal, method_name, path, timestamp, (const uint8_t *)(body ? body : ""), body_len, signature) != 0) return;

  cfg.url = url;
  cfg.method = method;
  /* With a budget this is what is left of it, not 10 s: esp-tls sets the socket's receive and send timeouts from it
   * once, at connect (esp_tls.c, SO_RCVTIMEO and SO_SNDTIMEO), so no single wait on the socket is longer. */
  cfg.timeout_ms = OPERATION_TIMEOUT_MS;
  if (budget_ms && (cfg.timeout_ms = budget_left_ms(start_us, budget_ms)) == 0) return;
  cfg.disable_auto_redirect = true; /* the signed headers would go with a redirect */
  cfg.max_redirection_count = 0;
  cfg.keep_alive_enable = false;
  cfg.event_handler = on_event;
  cfg.user_data = &result->retry_after_s;
#ifdef CONFIG_SG_DEV_EXTRA_CA
  if (HAS_DEV_CA) cfg.cert_pem = dev_ca_start;
  else
#endif
    cfg.crt_bundle_attach = esp_crt_bundle_attach;

  client = esp_http_client_init(&cfg);
  if (!client) return;
  if (body) esp_http_client_set_header(client, "Content-Type", "application/json");
  esp_http_client_set_header(client, "X-VT-Principal", principal);
  esp_http_client_set_header(client, "X-VT-Key-Id", SG_KEY_ID);
  esp_http_client_set_header(client, "X-VT-Timestamp", timestamp);
  esp_http_client_set_header(client, "X-VT-Signature", signature);

  /* A request without a body is sent without a Content-Length header. */
  err = esp_http_client_open(client, (int)body_len);
  if (err != ESP_OK) {
    int tls_code = 0, tls_flags = 0;
    esp_http_client_get_and_clear_last_tls_error(client, &tls_code, &tls_flags);
    /* A certificate that did not verify is told apart from "no route": the screen says which. */
    /* Only a failed verification counts: a reset or a timeout inside the handshake is the network's doing, and
     * the screen must not accuse a certificate for it. */
    /* ESP-IDF hands the mbedTLS code over with its sign turned (0x2700 for a failed verification), and sets the
     * flags only when the handshake got as far as keeping the certificate; both are looked at. */
    result->transport = (tls_flags != 0 || tls_code == 0x2700 || tls_code == -0x2700) ? SG_TRANSPORT_TLS : SG_TRANSPORT_NETWORK;
    ESP_LOGW(TAG, "%s: connect failed (%s)", label, result->transport == SG_TRANSPORT_TLS ? "tls" : "network");
    esp_http_client_cleanup(client);
    return;
  }
  /* With a budget, the write and the headers each start with what is left of it; none left is a failed request. */
  if ((budget_ms && !with_budget(client, start_us, budget_ms)) ||
      (body_len && esp_http_client_write(client, body, (int)body_len) != (int)body_len) ||
      (budget_ms && !with_budget(client, start_us, budget_ms)) || esp_http_client_fetch_headers(client) < 0) {
    ESP_LOGW(TAG, "%s: request failed", label);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  /* Headers that arrived past the budget are no answer, whatever their status: the budget is the call's whole time,
   * a 401 included (hub_client.h). */
  if (budget_ms && budget_left_ms(start_us, budget_ms) == 0) {
    ESP_LOGW(TAG, "%s: out of time", label);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  /* A 401 is decided by its status line, whatever its body (spec/device.md sections 3, 7.2 and 7.7): the body is not
   * read, so a connection that closes before the announced length arrived is still a 401, never "no answer". */
  if (esp_http_client_get_status_code(client) == 401) {
    result->transport = SG_TRANSPORT_OK;
    result->http_status = 401;
    result->received = 0;
    ESP_LOGI(TAG, "%s: status 401", label);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  while (received < cap + 1) {
    int n;
    if (budget_ms && !with_budget(client, start_us, budget_ms)) {
      /* No answer within the budget: what was read of it is not kept. */
      ESP_LOGW(TAG, "%s: out of time", label);
      esp_http_client_close(client);
      esp_http_client_cleanup(client);
      sg_wipe(body_buf, cap + 1);
      return;
    }
    n = esp_http_client_read(client, body_buf + received, (int)(cap + 1 - received));
    if (n < 0) {
      /* A reply cut short is not a reply. */
      ESP_LOGW(TAG, "%s: reply not read", label);
      esp_http_client_close(client);
      esp_http_client_cleanup(client);
      sg_wipe(body_buf, cap + 1);
      return;
    }
    if (n == 0) break;
    received += (size_t)n;
  }
  /* A connection closed before the announced length arrived, short of the cap, is also not a reply; nor is one whose
   * last read ended past the budget. */
  if ((received <= cap && !esp_http_client_is_complete_data_received(client)) ||
      (budget_ms && budget_left_ms(start_us, budget_ms) == 0)) {
    ESP_LOGW(TAG, "%s: reply incomplete", label);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    sg_wipe(body_buf, cap + 1);
    return;
  }
  result->transport = SG_TRANSPORT_OK;
  result->http_status = esp_http_client_get_status_code(client);
  result->received = received;
  /* The status code only: a body can carry the device id or the company's data, a request the pairing code. */
  ESP_LOGI(TAG, "%s: status %d", label, result->http_status);
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
}

void sg_hub_enroll(const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf) {
  char public_key[52], body[160];
  exchange_result result;
  size_t body_len;

  memset(reply, 0, sizeof *reply);
  reply->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  sg_public_key_string(id, public_key);
  body_len = sg_enroll_body(public_key, code, body, sizeof body);
  if (body_len == 0) return;
  exchange(id, "enroll", HTTP_METHOD_POST, "POST", ENROLL_PATH, CONFIG_SG_HUB_URL ENROLL_PATH, "device-enroll", body, body_len,
           body_buf, SG_ENROLL_BODY_MAX, SG_HUB_EXCHANGE_BUDGET_MS, &result);
  sg_wipe(body, sizeof body);
  reply->transport = result.transport;
  if (result.transport != SG_TRANSPORT_OK) return;
  reply->http_status = result.http_status;
  reply->body = body_buf;
  reply->body_len = result.received;
}

void sg_hub_status(const sg_identity *id, const char *device_id, sg_status_reply *reply, char *body_buf) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
  exchange_result result;

  memset(reply, 0, sizeof *reply);
  reply->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  if (sg_device_principal(device_id, principal) != 0) return;
  exchange(id, "status", HTTP_METHOD_GET, "GET", SG_STATUS_PATH, CONFIG_SG_HUB_URL SG_STATUS_PATH, principal, NULL, 0, body_buf,
           SG_STATUS_BODY_MAX, SG_HUB_EXCHANGE_BUDGET_MS, &result);
  reply->transport = result.transport;
  if (result.transport != SG_TRANSPORT_OK) return;
  reply->http_status = result.http_status;
  reply->body = body_buf;
  reply->body_len = result.received;
  reply->retry_after_s = result.retry_after_s;
}

void sg_hub_views(const sg_identity *id, const char *device_id, const char *path, sg_hubviews_reply *reply, char *body_buf) {
  char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
  char url[sizeof CONFIG_SG_HUB_URL + SG_HUB_VIEWS_PATH_MAX];
  exchange_result result;
  int n;

  memset(reply, 0, sizeof *reply);
  body_buf[0] = 0;
  if (!path || strncmp(path, SG_HUBVIEWS_PATH, sizeof SG_HUBVIEWS_PATH - 1) != 0 || strlen(path) > SG_HUB_VIEWS_PATH_MAX ||
      sg_device_principal(device_id, principal) != 0)
    return;
  /* The URL names the path that is signed, whole: one cut short would name another resource. */
  n = snprintf(url, sizeof url, "%s%s", CONFIG_SG_HUB_URL, path);
  if (n < 0 || (size_t)n >= sizeof url) return;
  exchange(id, "views", HTTP_METHOD_GET, "GET", path, url, principal, NULL, 0, body_buf, SG_HUBVIEWS_BODY_MAX,
           SG_HUBVIEWS_TIMEOUT_S * 1000u, &result);
  if (result.transport != SG_TRANSPORT_OK) return;
  reply->http_status = result.http_status;
  reply->body = body_buf;
  reply->body_len = result.received;
}
