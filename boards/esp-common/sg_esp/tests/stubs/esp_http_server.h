/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host stand-in for ESP-IDF's esp_http_server.h: only what setup_ap.c uses. The test defines the functions. */
#ifndef SG_TEST_ESP_HTTP_SERVER_H
#define SG_TEST_ESP_HTTP_SERVER_H
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include "esp_err.h"
typedef void *httpd_handle_t;
typedef enum { HTTP_GET = 1, HTTP_POST = 3 } httpd_method_t;
typedef struct { size_t content_len; const char *uri; } httpd_req_t;
typedef struct { const char *uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t *); } httpd_uri_t;
typedef struct {
  bool (*uri_match_fn)(const char *, const char *, size_t);
  int max_open_sockets, recv_wait_timeout, send_wait_timeout;
  bool lru_purge_enable;
} httpd_config_t;
#define HTTPD_DEFAULT_CONFIG() {0}
bool httpd_uri_match_wildcard(const char *, const char *, size_t);
esp_err_t httpd_start(httpd_handle_t *, const httpd_config_t *);
esp_err_t httpd_stop(httpd_handle_t);
esp_err_t httpd_register_uri_handler(httpd_handle_t, const httpd_uri_t *);
int httpd_req_recv(httpd_req_t *, char *, size_t);
size_t httpd_req_get_hdr_value_len(httpd_req_t *, const char *);
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *, const char *, char *, size_t);
esp_err_t httpd_resp_set_hdr(httpd_req_t *, const char *, const char *);
esp_err_t httpd_resp_set_status(httpd_req_t *, const char *);
esp_err_t httpd_resp_set_type(httpd_req_t *, const char *);
esp_err_t httpd_resp_send(httpd_req_t *, const char *, ssize_t);
esp_err_t httpd_resp_sendstr(httpd_req_t *, const char *);
esp_err_t httpd_resp_sendstr_chunk(httpd_req_t *, const char *);
#endif
