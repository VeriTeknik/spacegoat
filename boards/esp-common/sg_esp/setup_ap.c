/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "setup_ap.h"

#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "sg/core.h"
#include "wifi_pair.h"

static const char *TAG = "sg_setup";
#define BODY_MAX 1024
/* The whole body, however it is split, must arrive within this. Each read waits at most recv_wait_timeout; without
 * a limit on the sum, a client sending a byte every few seconds would hold the only server task, and with it the
 * closing of the setup network, for over an hour. */
#define BODY_DEADLINE_US (10 * 1000000LL)
#define MAX_NETWORKS 20
#define AP_ADDR_TEXT "192.168.4.1"

static httpd_handle_t server;
static TaskHandle_t dns_task;
static volatile bool dns_run;
static SemaphoreHandle_t lock;
static sg_setup_result pending;
static bool have_pending, show_failed;
/* A network was accepted in this opening. The first one that got the "saved" page is the one tried: a later one,
 * from a second phone, is refused rather than put in its place. */
static bool submitted;
/* The setup network is being closed: from here on no form is taken and a search leaves the radio alone. Read and set
 * under the lock, and the radio's mode is changed from the server's task under it too: the closing task and the
 * station after it then own the radio even if the server could not be stopped. */
static bool closing;
static char token[65];
static char networks[MAX_NETWORKS][SG_SETUP_SSID_MAX];
static int network_count;
static bool scan_failed; /* the last look at the air gave no answer: the list is the one from before it */

/* ---- helpers ---- */

/* Writes `in` to `out` with the five HTML characters escaped. Returns 0 when it does not fit. */
static size_t html_escape(const char *in, char *out, size_t cap) {
  size_t o = 0;
  for (; *in; in++) {
    const char *rep = NULL;
    switch (*in) {
      case '&': rep = "&amp;"; break;
      case '<': rep = "&lt;"; break;
      case '>': rep = "&gt;"; break;
      case '"': rep = "&quot;"; break;
      case '\'': rep = "&#39;"; break;
      default: break;
    }
    if (rep) {
      size_t n = strlen(rep);
      if (o + n + 1 > cap) return 0;
      memcpy(out + o, rep, n);
      o += n;
    } else {
      if (o + 2 > cap) return 0;
      out[o++] = *in;
    }
  }
  out[o] = 0;
  return o;
}

static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Finds `name` in a urlencoded body and decodes its value into `out`. Returns the decoded length, FIELD_ABSENT
 * when there is no such field, FIELD_INVALID when it is malformed or does not fit. The two differ: a password that
 * is not there means an open network, a password that cannot be read must never be taken for one. */
#define FIELD_ABSENT (-1)
#define FIELD_INVALID (-2)
static int form_field(const char *body, const char *name, char *out, size_t cap) {
  size_t name_len = strlen(name);
  const char *p = body;
  while (*p) {
    const char *end = strchr(p, '&');
    size_t len = end ? (size_t)(end - p) : strlen(p);
    if (len > name_len && p[name_len] == '=' && memcmp(p, name, name_len) == 0) {
      size_t i = name_len + 1, o = 0;
      while (i < len) {
        int ch = (unsigned char)p[i];
        if (ch == '+') {
          ch = ' ';
          i++;
        } else if (ch == '%') {
          int hi, lo;
          if (i + 2 >= len) return FIELD_INVALID;
          hi = hex_value(p[i + 1]);
          lo = hex_value(p[i + 2]);
          if (hi < 0 || lo < 0) return FIELD_INVALID;
          ch = hi * 16 + lo;
          i += 3;
        } else {
          i++;
        }
        if (ch == 0 || o + 1 >= cap) return FIELD_INVALID;
        out[o++] = (char)ch;
      }
      out[o] = 0;
      return (int)o;
    }
    if (!end) break;
    p = end + 1;
  }
  return FIELD_ABSENT;
}

static bool same_bytes(const char *a, const char *b, size_t len) {
  /* Constant time: the token is the only thing between another page in the phone's browser and this form. */
  unsigned char diff = 0;
  size_t i;
  for (i = 0; i < len; i++) diff |= (unsigned char)(a[i] ^ b[i]);
  return diff == 0;
}

/* ---- the page ---- */

/* Development only: what a phone asks the setup network for, to find out why a form opens late. */
#if CONFIG_SG_DEV_SETUP_TRACE
#define SG_TRACE(...) ESP_LOGI(TAG, __VA_ARGS__)
static void trace_request(httpd_req_t *req, const char *what) {
  char host[48] = "", agent[40] = "";
  httpd_req_get_hdr_value_str(req, "Host", host, sizeof host);
  httpd_req_get_hdr_value_str(req, "User-Agent", agent, sizeof agent);
  ESP_LOGI(TAG, "%s: %.60s host=%s agent=%s", what, req->uri, host, agent);
}
#else
#define SG_TRACE(...) ((void)0)
#define trace_request(req, what) ((void)0)
#endif

static void common_headers(httpd_req_t *req) {
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'");
  httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
}

/* Every answer but the form itself. */
static void no_referrer(httpd_req_t *req) { httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer"); }

/* The name service gives every name this device's address, so a page from anywhere else, open in the phone's
 * browser, could have its own name point here and then read the form as if it were its own (DNS rebinding). The
 * form and its answer are therefore served under the device's address only, and a save must come from the form. */
static bool own_host(httpd_req_t *req) {
  char host[32] = "";
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof host) != ESP_OK) return false;
  return strcmp(host, AP_ADDR_TEXT) == 0 || strcmp(host, AP_ADDR_TEXT ":80") == 0;
}

static bool own_origin(httpd_req_t *req) {
  char value[48] = "";
  size_t len = httpd_req_get_hdr_value_len(req, "Origin");
  if (len) {
    if (len >= sizeof value || httpd_req_get_hdr_value_str(req, "Origin", value, sizeof value) != ESP_OK) return false;
    /* "null" is what a browser sends for a form posted from a page that asked for no referrer, and what some
     * captive-portal sheets send. It is let through: the host check above already ties the request to this
     * address, and a page from elsewhere cannot read the token. Another site's origin is refused. */
    if (strcmp(value, "http://" AP_ADDR_TEXT) != 0 && strcmp(value, "null") != 0) return false;
  }
  len = httpd_req_get_hdr_value_len(req, "Sec-Fetch-Site");
  if (len) {
    if (len >= sizeof value || httpd_req_get_hdr_value_str(req, "Sec-Fetch-Site", value, sizeof value) != ESP_OK) return false;
    if (strcmp(value, "same-origin") != 0 && strcmp(value, "none") != 0) return false;
  }
  return true;
}

static esp_err_t redirect_get(httpd_req_t *req);
static bool look_around(void);

static const char PAGE_HEAD[] =
    "<!doctype html><html lang=\"tr\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>SpaceGoat</title>"
    "<style>body{font-family:system-ui,sans-serif;margin:24px;max-width:420px}label{display:block;margin:14px 0 4px}"
    "input,select,button{font-size:17px;padding:10px;width:100%;box-sizing:border-box}button{margin-top:20px}.r{margin-top:0}"
    ".e{color:#b00020;margin:12px 0}.h{color:#555;font-size:14px}</style></head><body><h1>SpaceGoat</h1>";

static esp_err_t page_get(httpd_req_t *req) {
  char escaped[SG_SETUP_SSID_MAX * 6], count[128];
  int i;
  trace_request(req, "form");
  if (!own_host(req) || req->content_len != 0) return redirect_get(req);
  /* The form's own page lets the browser name this address as the origin of the save. */
  httpd_resp_set_hdr(req, "Referrer-Policy", "same-origin");
  common_headers(req);
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_sendstr_chunk(req, PAGE_HEAD);
  httpd_resp_sendstr_chunk(req, "<p class=\"h\">Cihazın bağlanacağı ağı seçin. / Choose the network this device should join.</p>");
  if (show_failed) {
    httpd_resp_sendstr_chunk(req, "<p class=\"e\">Ağa bağlanılamadı, parolayı kontrol edin. / Could not join the network; check the password.</p>");
  }
  httpd_resp_sendstr_chunk(req, "<form method=\"post\" action=\"/save\"><input type=\"hidden\" name=\"token\" value=\"");
  httpd_resp_sendstr_chunk(req, token);
  httpd_resp_sendstr_chunk(req, "\"><label for=\"s\">Ağ adı / Network name</label><input id=\"s\" name=\"ssid\" maxlength=\"32\" required list=\"n\" autocapitalize=\"none\" autocorrect=\"off\"><datalist id=\"n\">");
  for (i = 0; i < network_count; i++) {
    if (!html_escape(networks[i], escaped, sizeof escaped)) continue;
    httpd_resp_sendstr_chunk(req, "<option value=\"");
    httpd_resp_sendstr_chunk(req, escaped);
    httpd_resp_sendstr_chunk(req, "\">");
  }
  httpd_resp_sendstr_chunk(req,
      "</datalist>");
  /* The button belongs to the form at the end of the page: a form inside this one is not allowed, and a press here
   * sends the token only, not a password typed below. */
  snprintf(count, sizeof count, "<p class=\"h\">Görünen ağ: %d / Networks seen: %d</p>", network_count, network_count);
  httpd_resp_sendstr_chunk(req, count);
  if (scan_failed) {
    httpd_resp_sendstr_chunk(req, "<p class=\"e\">Ağlar aranamadı, yeniden deneyin. / Could not look for networks; try again.</p>");
  }
  httpd_resp_sendstr_chunk(req,
      "<button type=\"submit\" form=\"r\" class=\"r\">Ağları yenile / Refresh networks</button>"
      "<p class=\"h\">Yalnız 2,4 GHz ağlar görünür. Arama birkaç saniye sürer. Ağınız listede yoksa adını yazın. / "
      "Only 2.4 GHz networks are seen. A search takes a few seconds. If yours is not listed, type its name.</p>"
      "<label for=\"p\">Parola / Password</label>"
      "<input id=\"p\" name=\"pass\" type=\"password\" maxlength=\"64\" autocomplete=\"off\">"
      "<p class=\"h\">8 ile 63 karakter ya da 64 haneli onaltılık anahtar. / 8 to 63 characters, or a 64-digit hexadecimal key.</p>"
      "<label for=\"l\">Dil / Language</label><select id=\"l\" name=\"lang\"><option value=\"tr\">Türkçe</option>"
      "<option value=\"en\">English</option></select><button type=\"submit\">Kaydet / Save</button></form>"
      "<form id=\"r\" method=\"post\" action=\"/refresh\"><input type=\"hidden\" name=\"token\" value=\"");
  httpd_resp_sendstr_chunk(req, token);
  httpd_resp_sendstr_chunk(req, "\"></form></body></html>");
  return httpd_resp_sendstr_chunk(req, NULL);
}

static esp_err_t refuse(httpd_req_t *req, const char *status, const char *text) {
  common_headers(req);
  no_referrer(req);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_sendstr(req, text);
  /* An error after the answer makes the server close the connection at once. Returning success would make it
   * read the rest of the declared body first, however large and however slowly it comes; one client could hold
   * the only server task for as long as it liked, and with it the closing of the setup network. */
  return ESP_FAIL;
}

/* One body at a time: the server has one task. */
static char body[BODY_MAX + 1];

/* Reads the body of a form this page posted into `body` and checks that it is one: from this
 * address, of the form's type, with this opening's token. Anything but ESP_OK is the handler's result, the answer
 * already sent and `body` wiped. */
static esp_err_t read_form(httpd_req_t *req) {
  char type[64] = "", sent_token[80];
  size_t got = 0;
  int64_t until = esp_timer_get_time() + BODY_DEADLINE_US;

  /* Too large is refused unread (the connection is then cut, which may cost the client the answer). Anything
   * that fits is read first, so that every other refusal reaches the client as an answer and not as a reset. */
  if (req->content_len > BODY_MAX) return refuse(req, "413 Content Too Large", "too large");
  while (got < req->content_len) {
    int n = httpd_req_recv(req, body + got, req->content_len - got);
    if (n <= 0) { sg_wipe(body, sizeof body); return ESP_FAIL; }
    got += (size_t)n;
    /* Checked after every receive, the last one too: a body whose last bytes came after the deadline is refused. */
    if (esp_timer_get_time() > until) { sg_wipe(body, sizeof body); return ESP_FAIL; }
  }
  body[got] = 0;
  if (!own_host(req) || !own_origin(req)) { sg_wipe(body, sizeof body); return refuse(req, "403 Forbidden", "forbidden"); }
  if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof type) != ESP_OK ||
      strncmp(type, "application/x-www-form-urlencoded", 33) != 0) {
    sg_wipe(body, sizeof body);
    return refuse(req, "415 Unsupported Media Type", "unsupported");
  }
  /* A NUL inside the body would hide what follows it from the parser. */
  if (strlen(body) != got) { sg_wipe(body, sizeof body); return refuse(req, "400 Bad Request", "bad request"); }

  /* The token first: a page in the phone's browser can post here, but it cannot read the form. */
  if (form_field(body, "token", sent_token, sizeof sent_token) != 64 || !same_bytes(sent_token, token, 64)) {
    sg_wipe(body, sizeof body);
    return refuse(req, "403 Forbidden", "forbidden");
  }
  return ESP_OK;
}

static esp_err_t save_post(httpd_req_t *req) {
  char ssid[SG_SETUP_SSID_MAX], pass[65], lang[8];
  int ssid_len, pass_len, i;
  esp_err_t result = read_form(req);
  if (result != ESP_OK) return result;
  ssid_len = form_field(body, "ssid", ssid, sizeof ssid);
  pass_len = form_field(body, "pass", pass, sizeof pass);
  if (form_field(body, "lang", lang, sizeof lang) < 0) lang[0] = 0;
  sg_wipe(body, sizeof body);
  result = ESP_OK;
  if (pass_len == FIELD_ABSENT) { pass_len = 0; pass[0] = 0; }
  if (pass_len < 0) { pass_len = 0; pass[0] = 0; result = ESP_FAIL; }
  if (ssid_len < 1 || ssid_len > 32) result = ESP_FAIL;
  for (i = 0; result == ESP_OK && i < ssid_len; i++) {
    if ((unsigned char)ssid[i] < 0x20 || ssid[i] == 0x7f) result = ESP_FAIL;
  }
  /* A WPA2 passphrase of 8 to 63 printable ASCII characters, or its raw key in 64 hexadecimal digits; empty means
   * an open network. */
  if (!sg_wifi_password_ok(pass, (size_t)pass_len)) result = ESP_FAIL;
  if (strcmp(lang, "tr") != 0 && strcmp(lang, "en") != 0) result = ESP_FAIL;
  if (result != ESP_OK) {
    sg_wipe(pass, sizeof pass);
    return refuse(req, "400 Bad Request", "bad request");
  }

  xSemaphoreTake(lock, portMAX_DELAY);
  if (closing) {
    /* A save that waited behind a search: nobody will take it any more, so it is not said to be saved. */
    xSemaphoreGive(lock);
    sg_wipe(pass, sizeof pass);
    return refuse(req, "503 Service Unavailable", "Kurulum ağı kapanıyor, kaydedilmedi. / The setup network is closing; nothing was saved.");
  }
  if (submitted) {
    xSemaphoreGive(lock);
    sg_wipe(pass, sizeof pass);
    /* In both languages, as every other page of the form: the person at this phone did nothing wrong. */
    common_headers(req);
    no_referrer(req);
    httpd_resp_set_status(req, "409 Conflict");
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_sendstr_chunk(req, PAGE_HEAD);
    httpd_resp_sendstr_chunk(req, "<p>Bu cihaz bir ağı zaten aldı ve onu deniyor; sonucu cihazın ekranında görürsünüz. "
                                  "Başka bir ağ için kurulum ağı yeniden açılınca tekrar deneyin.</p>"
                                  "<p>This device already took a network and is trying it; its screen shows the result. "
                                  "For another network, try again when the setup network opens again.</p></body></html>");
    return httpd_resp_sendstr_chunk(req, NULL);
  }
  submitted = true;
  memset(&pending, 0, sizeof pending);
  memcpy(pending.ssid, ssid, (size_t)ssid_len);
  memcpy(pending.password, pass, (size_t)pass_len);
  memcpy(pending.lang, lang, 2);
  have_pending = true;
  xSemaphoreGive(lock);
  sg_wipe(pass, sizeof pass);
  ESP_LOGI(TAG, "a network was submitted"); /* never its name or password */

  common_headers(req);
  no_referrer(req);
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_sendstr_chunk(req, PAGE_HEAD);
  httpd_resp_sendstr_chunk(req, "<p>Kaydedildi. Cihaz şimdi ağa bağlanmayı deniyor; ekranına bakın.</p>"
                                "<p>Saved. The device is now trying to join the network; look at its screen.</p></body></html>");
  return httpd_resp_sendstr_chunk(req, NULL);
}

/* "Refresh networks": looks at the air again while the setup network stays open, then shows the form anew. It runs on
 * the server's only task, which answers nothing else for those seconds; closing the setup network waits for that task,
 * so the radio's mode is never changed from two places at once. */
static esp_err_t refresh_post(httpd_req_t *req) {
  bool look, found = false;
  esp_err_t result = read_form(req);
  if (result != ESP_OK) return result;
  sg_wipe(body, sizeof body);
  xSemaphoreTake(lock, portMAX_DELAY);
  /* Once a network was taken the setup network is about to close for it: nothing holds that up. */
  look = !submitted && !closing;
  if (look) found = esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK;
  xSemaphoreGive(lock);
  if (look) {
    scan_failed = !(found && look_around());
    xSemaphoreTake(lock, portMAX_DELAY);
    if (!closing && esp_wifi_set_mode(WIFI_MODE_AP) != ESP_OK) ESP_LOGW(TAG, "the station interface stayed up after a search");
    xSemaphoreGive(lock);
    ESP_LOGI(TAG, "networks looked for again: %s, %d listed", scan_failed ? "failed" : "done", network_count); /* never their names */
  }
  common_headers(req);
  no_referrer(req);
  /* 303: the browser gets the form with a GET, so that reloading the page does not search again. */
  httpd_resp_set_status(req, "303 See Other");
  httpd_resp_set_hdr(req, "Location", "http://" AP_ADDR_TEXT "/");
  return httpd_resp_send(req, NULL, 0);
}

/* Anything else a phone asks for (its connectivity probes) is sent to the form. */
static esp_err_t redirect_get(httpd_req_t *req) {
  trace_request(req, "redirect");
  common_headers(req);
  no_referrer(req);
  httpd_resp_set_status(req, "302 Found");
  httpd_resp_set_hdr(req, "Location", "http://" AP_ADDR_TEXT "/");
  httpd_resp_set_hdr(req, "Connection", "close");
  httpd_resp_send(req, NULL, 0);
  /* A probe is one request: its connection is closed, so the few sockets stay free for the form, and a body sent
   * with it is never read. */
  return ESP_FAIL;
}

/* ---- name service: every name is this device, inside the setup network only ---- */

static void dns_loop(void *arg) {
  struct sockaddr_in addr = {0};
  int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  struct timeval tv = {.tv_sec = 1, .tv_usec = 0};
  (void)arg;
  addr.sin_family = AF_INET;
  addr.sin_port = htons(53);
  /* Bound to the setup network's own address, not to every interface. */
  addr.sin_addr.s_addr = inet_addr(AP_ADDR_TEXT);
  if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof addr) != 0) {
    ESP_LOGW(TAG, "name service could not start");
    if (sock >= 0) close(sock);
    dns_task = NULL;
    vTaskDelete(NULL);
    return;
  }
  setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  while (dns_run) {
    uint8_t packet[512 + 16];
    struct sockaddr_in from;
    socklen_t from_len = sizeof from;
    int n = recvfrom(sock, packet, 512, 0, (struct sockaddr *)&from, &from_len), q;
    static const uint8_t answer[16] = {0xc0, 0x0c, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 168, 4, 1};
    bool is_a;
    if (n < 17) continue;
    /* One question, a query: skip its name, keep the type and class, append one A record. */
    if ((packet[2] & 0x80) || packet[4] != 0 || packet[5] != 1) continue;
    q = 12;
    while (q < n && packet[q] != 0) {
      if (packet[q] & 0xc0) { q = n; break; }
      q += packet[q] + 1;
    }
    if (q + 5 > n) continue;
    q += 5;
    /* Only an address question gets the address. Any other type (IPv6 address, HTTPS record) gets an empty
     * "no such record" answer at once: a phone left without one waits for it before it shows the form. */
    SG_TRACE("name question type %u, %d bytes", (unsigned)(packet[q - 4] << 8 | packet[q - 3]), n);
    is_a = packet[q - 4] == 0 && packet[q - 3] == 1 && packet[q - 2] == 0 && packet[q - 1] == 1;
    packet[2] = 0x81; packet[3] = 0x80;       /* response, recursion available, no error */
    packet[6] = 0; packet[7] = is_a ? 1 : 0;  /* one answer, or none */
    packet[8] = packet[9] = packet[10] = packet[11] = 0;
    if (is_a) memcpy(packet + q, answer, sizeof answer);
    sendto(sock, packet, (size_t)q + (is_a ? sizeof answer : 0), 0, (struct sockaddr *)&from, from_len);
  }
  close(sock);
  dns_task = NULL;
  vTaskDelete(NULL);
}

/* ---- open and close ---- */

/* Fills the form's list with what is on the air. False, and the list as it was, when the radio gives
 * no answer. A search needs the station interface: the caller sets STA before the setup network opens and APSTA while it
 * is open, where the driver returns to the setup network's channel between two others so that a phone can stay on it. */
static bool look_around(void) {
  static wifi_ap_record_t records[MAX_NETWORKS];
  uint16_t count = MAX_NETWORKS, i;
  int j;
  esp_err_t err;
  /* Refused while the driver is still busy with the network it was told to leave: it is told again. */
  for (j = 0; (err = esp_wifi_scan_start(NULL, true)) == ESP_ERR_WIFI_STATE && j < 20; j++) {
    (void)esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  if (err != ESP_OK || esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) return false;
  network_count = 0;
  for (i = 0; i < count && network_count < MAX_NETWORKS; i++) {
    const char *name = (const char *)records[i].ssid;
    bool seen = false;
    if (!name[0] || strlen(name) > 32) continue;
    for (j = 0; j < network_count; j++) seen |= strcmp(networks[j], name) == 0;
    if (!seen) strcpy(networks[network_count++], name);
  }
  return true;
}

esp_err_t sg_setup_open(const char *name, const char *password, bool failed) {
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  wifi_config_t ap = {0};
  uint8_t raw[32];
  esp_err_t err;
  static const httpd_uri_t page = {.uri = "/", .method = HTTP_GET, .handler = page_get};
  static const httpd_uri_t save = {.uri = "/save", .method = HTTP_POST, .handler = save_post};
  static const httpd_uri_t refresh = {.uri = "/refresh", .method = HTTP_POST, .handler = refresh_post};
  static const httpd_uri_t other = {.uri = "/*", .method = HTTP_GET, .handler = redirect_get};

  if (!lock) lock = xSemaphoreCreateMutex();
  if (!lock) return ESP_ERR_NO_MEM;
  if (strlen(name) > 32 || strlen(password) < 8 || strlen(password) > 63) return ESP_ERR_INVALID_ARG;
  show_failed = failed;
  have_pending = false;
  submitted = false;
  closing = false;
  esp_fill_random(raw, sizeof raw);
  sg_hex(token, raw, sizeof raw);

  network_count = 0;
  scan_failed = esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || !look_around();

  /* The device's own network only: the station interface is down, so nothing can go to the hub service. A search from
   * the form brings it up for those seconds, joined to nothing. */
  memcpy(ap.ap.ssid, name, strlen(name));
  ap.ap.ssid_len = (uint8_t)strlen(name);
  memcpy(ap.ap.password, password, strlen(password));
  ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
  ap.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
  ap.ap.max_connection = 2;
  ap.ap.channel = 6;
  if ((err = esp_wifi_set_mode(WIFI_MODE_AP)) != ESP_OK) return err;
  if ((err = esp_wifi_set_config(WIFI_IF_AP, &ap)) != ESP_OK) return err;
  sg_wipe(&ap, sizeof ap);

  cfg.uri_match_fn = httpd_uri_match_wildcard;
  cfg.max_open_sockets = 4;
  cfg.lru_purge_enable = true;
  cfg.recv_wait_timeout = 5;
  cfg.send_wait_timeout = 5;
  if ((err = httpd_start(&server, &cfg)) != ESP_OK) return err;
  if ((err = httpd_register_uri_handler(server, &page)) != ESP_OK) return err;
  if ((err = httpd_register_uri_handler(server, &save)) != ESP_OK) return err;
  if ((err = httpd_register_uri_handler(server, &refresh)) != ESP_OK) return err;
  if ((err = httpd_register_uri_handler(server, &other)) != ESP_OK) return err;

  dns_run = true;
  if (xTaskCreate(dns_loop, "sg_dns", 4096, NULL, 4, &dns_task) != pdPASS) {
    dns_task = NULL;
    dns_run = false;
    return ESP_ERR_NO_MEM;
  }
  ESP_LOGI(TAG, "setup network open");
  return ESP_OK;
}

bool sg_setup_take(sg_setup_result *out) {
  bool taken = false;
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (have_pending) {
    *out = pending;
    sg_wipe(&pending, sizeof pending);
    have_pending = false;
    taken = true;
  }
  xSemaphoreGive(lock);
  return taken;
}

void sg_setup_close(void) {
  int i;
  if (lock) {
    xSemaphoreTake(lock, portMAX_DELAY);
    closing = true;
    xSemaphoreGive(lock);
  }
  if (server) {
    /* It waits for the handler that runs, a search among them. It fails, without waiting, only when its message to
     * the server could not be sent. A server that never stops could still use the radio and hold the port, so the radio
     * is never handed back beside it: the device starts again. What it knows is kept, a form not yet tried is not. */
    esp_err_t err = httpd_stop(server);
    for (i = 0; err != ESP_OK && i < 20; i++) {
      vTaskDelay(pdMS_TO_TICKS(100));
      err = httpd_stop(server);
    }
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "the setup form's server did not stop: starting again");
      esp_restart();
    }
    server = NULL;
  }
  dns_run = false;
  while (dns_task) vTaskDelay(pdMS_TO_TICKS(50));
  sg_wipe(token, sizeof token);
  if (lock) {
    xSemaphoreTake(lock, portMAX_DELAY);
    sg_wipe(&pending, sizeof pending);
    have_pending = false;
    xSemaphoreGive(lock);
  }
  esp_wifi_set_mode(WIFI_MODE_STA);
  ESP_LOGI(TAG, "setup network closed");
}
