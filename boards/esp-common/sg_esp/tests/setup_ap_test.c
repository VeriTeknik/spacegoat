/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the setup network's form (../setup_ap.c): "Refresh networks" looks at the air again while the setup
 * network stays up, only for a press on this page, and never once a network was taken; a search the radio refuses
 * leaves the list as it was and says so. The radio and the web server are stand-ins defined here.
 * Build: from boards/esp-common/sg_esp,
 *   cc -Wall -Wextra -Werror -I tests/stubs -I . -I ../../../core/include -I ../../../core/third_party/monocypher \
 *     tests/setup_ap_test.c setup_ap.c wifi_pair.c ../../../core/src/[*].c ../../../core/third_party/monocypher/[*].c -lm \
 *     -o /tmp/setup_ap_test && /tmp/setup_ap_test      ([*] is *)
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "setup_ap.h"

static int failures, checks;
#define CHECK(name, cond)                                                \
  do {                                                                   \
    checks++;                                                            \
    if (!(cond)) {                                                       \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                        \
    }                                                                    \
  } while (0)

/* ---- the system ---- */

static int lock_token, server_token;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &lock_token; }
static bool lock_held;
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) {
  (void)s; (void)wait;
  CHECK("the lock is not taken twice", !lock_held);
  lock_held = true;
  return pdPASS;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { (void)s; lock_held = false; return pdPASS; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out) {
  (void)fn; (void)name; (void)stack; (void)arg; (void)prio;
  *out = NULL;
  return pdPASS;
}
void vTaskDelay(TickType_t ticks) { (void)ticks; }
void vTaskDelete(TaskHandle_t t) { (void)t; }
void esp_fill_random(void *buf, size_t len) { memset(buf, 0x5a, len); }
int64_t esp_timer_get_time(void) { return 0; }
static jmp_buf restarted;
void esp_restart(void) { longjmp(restarted, 1); }

/* ---- the radio ---- */

static wifi_mode_t radio_mode, scanned_in;
static int scans, busy, modes_without_ap;
static bool scan_refused, records_refused, apsta_refused, open_now;
static const char *air[30];
static int on_air;

esp_err_t esp_wifi_set_mode(wifi_mode_t mode) {
  if (apsta_refused && mode == WIFI_MODE_APSTA) return ESP_FAIL;
  radio_mode = mode;
  if (open_now && mode != WIFI_MODE_AP && mode != WIFI_MODE_APSTA) modes_without_ap++;
  return ESP_OK;
}
esp_err_t esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *conf) { (void)interface; (void)conf; return ESP_OK; }
esp_err_t esp_wifi_disconnect(void) { return ESP_OK; }
esp_err_t esp_wifi_scan_start(const void *config, bool block) {
  (void)config;
  if (!block || (radio_mode != WIFI_MODE_STA && radio_mode != WIFI_MODE_APSTA)) return ESP_FAIL;
  if (busy > 0) { busy--; return ESP_ERR_WIFI_STATE; }
  scans++;
  scanned_in = radio_mode;
  return scan_refused ? ESP_FAIL : ESP_OK;
}
esp_err_t esp_wifi_scan_get_ap_records(uint16_t *number, wifi_ap_record_t *records) {
  int i;
  if (records_refused) return ESP_FAIL;
  if (*number > on_air) *number = (uint16_t)on_air;
  for (i = 0; i < *number; i++) snprintf((char *)records[i].ssid, sizeof records[i].ssid, "%s", air[i]);
  return ESP_OK;
}

/* ---- the web server ---- */

static httpd_uri_t handlers[8];
static int handler_count;
static char answer[8192], status[64], location[64], posted[1200], host[32], origin[48], type[64];
static size_t posted_at;
static bool server_alive;
static const char *refused_uri;

bool httpd_uri_match_wildcard(const char *a, const char *b, size_t n) { (void)a; (void)b; (void)n; return false; }
esp_err_t httpd_start(httpd_handle_t *out, const httpd_config_t *cfg) {
  (void)cfg;
  if (server_alive) return ESP_FAIL; /* the port is taken */
  server_alive = true;
  *out = &server_token;
  handler_count = 0;
  return ESP_OK;
}
static int stops_refused;
static void (*while_stopping)(void);
esp_err_t httpd_stop(httpd_handle_t s) {
  void (*run)(void) = while_stopping;
  (void)s;
  CHECK("the server is waited for without the lock its handlers take", !lock_held);
  while_stopping = NULL;
  if (run) run();
  if (stops_refused > 0) { stops_refused--; return ESP_FAIL; }
  server_alive = false;
  return ESP_OK;
}
esp_err_t httpd_register_uri_handler(httpd_handle_t s, const httpd_uri_t *u) {
  (void)s;
  if (refused_uri && strcmp(u->uri, refused_uri) == 0) return ESP_FAIL;
  handlers[handler_count++] = *u;
  return ESP_OK;
}
int httpd_req_recv(httpd_req_t *req, char *buf, size_t len) {
  size_t left = req->content_len - posted_at;
  if (len > left) len = left;
  memcpy(buf, posted + posted_at, len);
  posted_at += len;
  return (int)len;
}
static const char *header(const char *name) {
  if (strcmp(name, "Host") == 0) return host;
  if (strcmp(name, "Origin") == 0) return origin;
  if (strcmp(name, "Content-Type") == 0) return type;
  return "";
}
size_t httpd_req_get_hdr_value_len(httpd_req_t *req, const char *name) { (void)req; return strlen(header(name)); }
esp_err_t httpd_req_get_hdr_value_str(httpd_req_t *req, const char *name, char *out, size_t cap) {
  const char *value = header(name);
  (void)req;
  if (!value[0] || strlen(value) >= cap) return ESP_FAIL;
  strcpy(out, value);
  return ESP_OK;
}
esp_err_t httpd_resp_set_hdr(httpd_req_t *req, const char *name, const char *value) {
  (void)req;
  if (strcmp(name, "Location") == 0) snprintf(location, sizeof location, "%s", value);
  return ESP_OK;
}
esp_err_t httpd_resp_set_status(httpd_req_t *req, const char *value) { (void)req; snprintf(status, sizeof status, "%s", value); return ESP_OK; }
esp_err_t httpd_resp_set_type(httpd_req_t *req, const char *value) { (void)req; (void)value; return ESP_OK; }
esp_err_t httpd_resp_send(httpd_req_t *req, const char *text, ssize_t len) { (void)req; (void)text; (void)len; return ESP_OK; }
esp_err_t httpd_resp_sendstr_chunk(httpd_req_t *req, const char *text) {
  (void)req;
  if (!text) return ESP_OK;
  if (strlen(answer) + strlen(text) >= sizeof answer) { printf("the page does not fit the test\n"); exit(1); }
  strcat(answer, text);
  return ESP_OK;
}
esp_err_t httpd_resp_sendstr(httpd_req_t *req, const char *text) { return httpd_resp_sendstr_chunk(req, text); }

static esp_err_t ask(httpd_method_t method, const char *uri, const char *text) {
  httpd_req_t req = {.content_len = strlen(text), .uri = uri};
  int i;
  answer[0] = location[0] = 0;
  strcpy(status, "200 OK");
  snprintf(posted, sizeof posted, "%s", text);
  posted_at = 0;
  for (i = 0; i < handler_count; i++) {
    if (handlers[i].method == method && strcmp(handlers[i].uri, uri) == 0) return handlers[i].handler(&req);
  }
  printf("no handler for %s\n", uri);
  exit(1);
}
static esp_err_t page(void) { return ask(HTTP_GET, "/", ""); }
static bool says(const char *text) { return strstr(answer, text) != NULL; }

/* What a browser would send for a press on "Refresh networks": the hidden fields of the rendered form, no others. */
static char token_field[96];
static void read_press(void) {
  static const char form[] = "<form id=\"r\" method=\"post\" action=\"/refresh\"><input type=\"hidden\" name=\"token\" value=\"";
  const char *at;
  page();
  at = strstr(answer, form);
  CHECK("the refresh form holds the token and nothing else", at && strncmp(at + sizeof form - 1 + 64, "\"></form></body></html>", 23) == 0);
  snprintf(token_field, sizeof token_field, "token=%.64s", at ? at + sizeof form - 1 : "");
}
static void open_network(void) {
  open_now = false;
  scans = modes_without_ap = 0;
  strcpy(host, "192.168.4.1");
  strcpy(origin, "http://192.168.4.1");
  strcpy(type, "application/x-www-form-urlencoded");
  CHECK("the setup network opens", sg_setup_open("SpaceGoat-1a2B", "abcdefghjkmn", false) == ESP_OK);
  open_now = true;
  read_press();
}
static char late_save[256];
/* What the server still answers after it was told to stop. */
static void late_requests(void) {
  int before = scans;
  open_now = false;
  CHECK("a save that comes while closing is refused, not said to be saved", ask(HTTP_POST, "/save", late_save) == ESP_FAIL && strncmp(status, "503", 3) == 0 && !says("Saved."));
  radio_mode = WIFI_MODE_STA; /* as the closing leaves it when the server could not be stopped */
  CHECK("a press while closing leaves the radio alone", ask(HTTP_POST, "/refresh", token_field) == ESP_OK && scans == before && radio_mode == WIFI_MODE_STA);
}
static void close_network(void) { open_now = false; sg_setup_close(); }

int main(void) {
  sg_setup_result got;
  char save[256];

  /* A network that comes up after the setup network opened is seen after a press. */
  air[0] = "Home"; air[1] = "Home"; air[2] = "A<b"; on_air = 3;
  open_network();
  CHECK("opening looks once, before the network is up", scans == 1 && scanned_in == WIFI_MODE_STA && radio_mode == WIFI_MODE_AP);
  page();
  CHECK("the list names each network once, escaped", says("Networks seen: 2") && says("<option value=\"Home\">") && says("<option value=\"A&lt;b\">"));
  CHECK("the button posts a form of its own, outside the other", says("form=\"r\"") && says("</form><form id=\"r\" method=\"post\" action=\"/refresh\">"));
  CHECK("showing the form does not look again", scans == 1);
  air[1] = "Phone"; busy = 3;
  CHECK("a press is answered", ask(HTTP_POST, "/refresh", token_field) == ESP_OK);
  CHECK("the answer is the form, fetched anew", strncmp(status, "303", 3) == 0 && strcmp(location, "http://192.168.4.1/") == 0);
  CHECK("the search ran beside the setup network", scans == 2 && scanned_in == WIFI_MODE_APSTA && modes_without_ap == 0);
  CHECK("the station interface is down again", radio_mode == WIFI_MODE_AP);
  page();
  CHECK("the new network is listed", says("<option value=\"Phone\">") && says("Networks seen: 3") && !says("Could not look"));

  /* A search without an answer keeps the list and says so; the next one that works takes the word back. */
  air[1] = "Later";
  scan_refused = true;
  ask(HTTP_POST, "/refresh", token_field);
  page();
  CHECK("a refused search keeps the list and says so", says("\"Phone\"") && !says("\"Later\"") && says("Could not look") && radio_mode == WIFI_MODE_AP);
  scan_refused = false; records_refused = true;
  ask(HTTP_POST, "/refresh", token_field);
  page();
  CHECK("so does one whose result cannot be read", says("\"Phone\"") && says("Could not look") && radio_mode == WIFI_MODE_AP);
  records_refused = false; apsta_refused = true;
  ask(HTTP_POST, "/refresh", token_field);
  page();
  CHECK("so does a radio that refuses the mode", says("\"Phone\"") && says("Could not look") && radio_mode == WIFI_MODE_AP);
  apsta_refused = false;
  ask(HTTP_POST, "/refresh", token_field);
  page();
  CHECK("the next search that works is shown", says("\"Later\"") && !says("Could not look"));

  /* Only this page's press looks. */
  scans = 0;
  CHECK("no token", ask(HTTP_POST, "/refresh", "") == ESP_FAIL && strncmp(status, "403", 3) == 0);
  token_field[10] ^= 1;
  CHECK("a wrong token", ask(HTTP_POST, "/refresh", token_field) == ESP_FAIL && strncmp(status, "403", 3) == 0);
  token_field[10] ^= 1;
  strcpy(origin, "http://example.com");
  CHECK("another site", ask(HTTP_POST, "/refresh", token_field) == ESP_FAIL && strncmp(status, "403", 3) == 0);
  strcpy(origin, "http://192.168.4.1");
  strcpy(host, "example.com");
  CHECK("another name", ask(HTTP_POST, "/refresh", token_field) == ESP_FAIL && strncmp(status, "403", 3) == 0);
  strcpy(host, "192.168.4.1");
  strcpy(type, "text/plain");
  CHECK("another type", ask(HTTP_POST, "/refresh", token_field) == ESP_FAIL && strncmp(status, "415", 3) == 0);
  strcpy(type, "application/x-www-form-urlencoded");
  CHECK("none of them looked", scans == 0 && radio_mode == WIFI_MODE_AP);

  /* A save still works, and after it nothing looks. */
  snprintf(save, sizeof save, "%s&ssid=My+Net&pass=secret%%2199&lang=tr", token_field);
  CHECK("a save is taken", ask(HTTP_POST, "/save", save) == ESP_OK && says("Saved."));
  CHECK("a press after it is answered without a search", ask(HTTP_POST, "/refresh", token_field) == ESP_OK && strncmp(status, "303", 3) == 0 && scans == 0);
  CHECK("what was saved is what was typed", sg_setup_take(&got) && strcmp(got.ssid, "My Net") == 0 && strcmp(got.password, "secret!99") == 0 && strcmp(got.lang, "tr") == 0);
  CHECK("nor once the board took it", ask(HTTP_POST, "/refresh", token_field) == ESP_OK && scans == 0);
  close_network();

  /* Closing: what the server still answers, a stop that fails at first, and one that fails for good. */
  open_network();
  snprintf(late_save, sizeof late_save, "%s&ssid=Late&pass=secret%%2199&lang=tr", token_field);
  while_stopping = late_requests;
  stops_refused = 3;
  close_network();
  CHECK("a stop that failed is asked again", !server_alive && radio_mode == WIFI_MODE_STA && !sg_setup_take(&got));
  open_network();
  stops_refused = 20;
  close_network();
  CHECK("the last of the tries counts", !server_alive && radio_mode == WIFI_MODE_STA);
  open_network();
  stops_refused = 1000;
  if (setjmp(restarted) == 0) {
    close_network();
    CHECK("the radio is not handed back beside a server that lives on", false);
  } else {
    CHECK("the device starts again instead, the radio untouched", server_alive && !lock_held && radio_mode == WIFI_MODE_AP);
  }
  stops_refused = 0;
  sg_setup_close();

  refused_uri = "/refresh";
  CHECK("a form whose button would not work is not opened", sg_setup_open("SpaceGoat-1a2B", "abcdefghjkmn", false) != ESP_OK);
  refused_uri = NULL;
  sg_setup_close();

  /* A new opening starts from its own search, not from an old list. */
  scan_refused = true;
  open_network();
  page();
  CHECK("an opening whose search failed lists nothing and says so", says("Networks seen: 0") && says("Could not look"));
  close_network();

  printf("setup_ap_test: %d checks, %d failures\n", checks, failures);
  return failures != 0;
}
