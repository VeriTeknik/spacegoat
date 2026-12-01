/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "hub_client.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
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

void sg_hub_enroll(const sg_identity *id, const char *code, sg_enroll_reply *reply, char *body_buf) {
  char public_key[52], body[160], timestamp[24], signature[87];
  esp_http_client_config_t cfg = {0};
  esp_http_client_handle_t client;
  size_t body_len;
  esp_err_t err;
  int received = 0;

  memset(reply, 0, sizeof *reply);
  reply->transport = SG_TRANSPORT_NETWORK;
  body_buf[0] = 0;
  /* While the setup network is open, or before a network is joined, nothing goes to the hub service. */
  if (sg_net_mode() != SG_NET_STATION || !sg_net_connected() || !sg_net_clock_known()) return;

  sg_public_key_string(id, public_key);
  body_len = sg_enroll_body(public_key, code, body, sizeof body);
  snprintf(timestamp, sizeof timestamp, "%010" PRId64, (int64_t)time(NULL));
  if (body_len == 0 || sg_sign_request(id, "device-enroll", "POST", ENROLL_PATH, timestamp, (const uint8_t *)body, body_len, signature) != 0) return;

  cfg.url = CONFIG_SG_HUB_URL ENROLL_PATH;
  cfg.method = HTTP_METHOD_POST;
  cfg.timeout_ms = 10000;
  cfg.disable_auto_redirect = true; /* the signed headers would go with a redirect */
  cfg.max_redirection_count = 0;
  cfg.keep_alive_enable = false;
#ifdef CONFIG_SG_DEV_EXTRA_CA
  if (HAS_DEV_CA) cfg.cert_pem = dev_ca_start;
  else
#endif
    cfg.crt_bundle_attach = esp_crt_bundle_attach;

  client = esp_http_client_init(&cfg);
  if (!client) return;
  esp_http_client_set_header(client, "Content-Type", "application/json");
  esp_http_client_set_header(client, "X-VT-Principal", "device-enroll");
  esp_http_client_set_header(client, "X-VT-Key-Id", SG_KEY_ID);
  esp_http_client_set_header(client, "X-VT-Timestamp", timestamp);
  esp_http_client_set_header(client, "X-VT-Signature", signature);

  err = esp_http_client_open(client, (int)body_len);
  if (err != ESP_OK) {
    int tls_code = 0, tls_flags = 0;
    esp_http_client_get_and_clear_last_tls_error(client, &tls_code, &tls_flags);
    /* A certificate that did not verify is told apart from "no route": the screen says which. */
    /* Only a failed verification counts: a reset or a timeout inside the handshake is the network's doing, and
     * the screen must not accuse a certificate for it. */
    /* ESP-IDF hands the mbedTLS code over with its sign turned (0x2700 for a failed verification), and sets the
     * flags only when the handshake got as far as keeping the certificate; both are looked at. */
    reply->transport = (tls_flags != 0 || tls_code == 0x2700 || tls_code == -0x2700) ? SG_TRANSPORT_TLS : SG_TRANSPORT_NETWORK;
    ESP_LOGW(TAG, "enroll: connect failed (%s)", reply->transport == SG_TRANSPORT_TLS ? "tls" : "network");
    esp_http_client_cleanup(client);
    return;
  }
  if (esp_http_client_write(client, body, (int)body_len) != (int)body_len || esp_http_client_fetch_headers(client) < 0) {
    ESP_LOGW(TAG, "enroll: request failed");
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return;
  }
  /* One byte more than the core accepts is read, so that a longer body is seen as longer and not as truncated. */
  while (received < SG_ENROLL_BODY_MAX + 1) {
    int n = esp_http_client_read(client, body_buf + received, SG_ENROLL_BODY_MAX + 1 - received);
    if (n < 0) {
      /* A reply cut short is not a reply. */
      ESP_LOGW(TAG, "enroll: reply not read");
      esp_http_client_close(client);
      esp_http_client_cleanup(client);
      body_buf[0] = 0;
      return;
    }
    if (n == 0) break;
    received += n;
  }
  /* A connection closed before the announced length arrived, short of the cap, is also not a reply. */
  if (received <= SG_ENROLL_BODY_MAX && !esp_http_client_is_complete_data_received(client)) {
    ESP_LOGW(TAG, "enroll: reply incomplete");
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    body_buf[0] = 0;
    return;
  }
  reply->transport = SG_TRANSPORT_OK;
  reply->http_status = esp_http_client_get_status_code(client);
  reply->body = body_buf;
  reply->body_len = (size_t)received;
  /* The status only: the body can carry the device id and the request carries the code. */
  ESP_LOGI(TAG, "enroll: status %d", reply->http_status);
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
}
