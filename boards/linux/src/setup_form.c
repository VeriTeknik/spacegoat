/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "setup_form.h"

#include <stdio.h>
#include <string.h>

/* ---- the head of a request ---- */

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

/* The value of a header line `name: value`, without the spaces around it, when the line is that header. */
static int header_value(const char *line, size_t len, const char *name, const char **value, size_t *value_len) {
  size_t i, n = strlen(name);
  if (len <= n || line[n] != ':') return 0;
  for (i = 0; i < n; i++) if (lower((unsigned char)line[i]) != lower((unsigned char)name[i])) return 0;
  line += n + 1;
  len -= n + 1;
  while (len && (*line == ' ' || *line == '\t')) { line++; len--; }
  while (len && (line[len - 1] == ' ' || line[len - 1] == '\t')) len--;
  *value = line;
  *value_len = len;
  return 1;
}

static int is(const char *value, size_t len, const char *text) { return len == strlen(text) && memcmp(value, text, len) == 0; }

static int starts(const char *value, size_t len, const char *text) {
  size_t i, n = strlen(text);
  if (len < n) return 0;
  for (i = 0; i < n; i++) if (lower((unsigned char)value[i]) != text[i]) return 0;
  return 1;
}

sg_setup_req sg_setup_parse_head(const char *buf, size_t len, const char *own, size_t *head_len, size_t *body_len) {
  const char *end = NULL, *line, *line_end, *path, *path_end;
  char origin[80];
  size_t i, declared = 0;
  int is_get, own_host = 0, have_host = 0, have_origin = 0, have_length = 0, form_type = 0, foreign = 0;
  *head_len = 0;
  *body_len = 0;
  for (i = 0; i + 3 < len && i + 4 <= SG_SETUP_HEAD_MAX; i++) {
    if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') { end = buf + i; break; }
  }
  if (!end) {
    /* Lines end in CR LF; a head that could never end, or is longer than a head may be, is not waited for. */
    for (i = 0; i < len; i++) if (buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r')) return SG_SETUP_REQ_BAD;
    return len >= SG_SETUP_HEAD_MAX ? SG_SETUP_REQ_BAD : SG_SETUP_REQ_MORE;
  }
  *head_len = (size_t)(end - buf) + 4;
  /* An LF is the end of CR LF and nothing else, as a CR is its start. */
  for (i = 1; i < *head_len; i++) if (buf[i] == '\n' && buf[i - 1] != '\r') return SG_SETUP_REQ_BAD;
  if (buf[0] == '\n') return SG_SETUP_REQ_BAD;
  line_end = memchr(buf, '\r', (size_t)(end - buf) + 1);
  if (line_end[1] != '\n') return SG_SETUP_REQ_BAD;
  /* "GET <path> HTTP/1.x" or "POST <path> HTTP/1.x". */
  if (line_end - buf > 4 && memcmp(buf, "GET ", 4) == 0) { is_get = 1; path = buf + 4; }
  else if (line_end - buf > 5 && memcmp(buf, "POST ", 5) == 0) { is_get = 0; path = buf + 5; }
  else return SG_SETUP_REQ_BAD;
  path_end = memchr(path, ' ', (size_t)(line_end - path));
  if (!path_end || line_end - path_end != 9 || memcmp(path_end, " HTTP/1.", 8) != 0 || (path_end[8] != '0' && path_end[8] != '1')) return SG_SETUP_REQ_BAD;
  snprintf(origin, sizeof origin, "http://%s", own);
  for (line = line_end + 2; line < end + 2; line = line_end + 2) {
    const char *value;
    size_t value_len, line_len;
    const char *colon;
    line_end = memchr(line, '\r', (size_t)(end + 1 - line));
    /* A CR is the start of CR LF and nothing else: a line cannot hide a second line in itself. */
    if (!line_end || line_end[1] != '\n') return SG_SETUP_REQ_BAD;
    line_len = (size_t)(line_end - line);
    /* "name: value", the name right before its colon: a header this parser would not know by its name is not let
     * through under another spelling of it. */
    colon = memchr(line, ':', line_len);
    if (!colon || colon == line || colon[-1] == ' ' || colon[-1] == '\t') return SG_SETUP_REQ_BAD;
    if (header_value(line, line_len, "host", &value, &value_len)) {
      if (have_host) return SG_SETUP_REQ_BAD;
      have_host = 1;
      own_host = is(value, value_len, own);
    }
    else if (header_value(line, line_len, "content-length", &value, &value_len)) {
      if (have_length || value_len == 0 || value_len > 4) return SG_SETUP_REQ_BAD;
      for (i = 0, declared = 0; i < value_len; i++) {
        if (value[i] < '0' || value[i] > '9') return SG_SETUP_REQ_BAD;
        declared = declared * 10 + (size_t)(value[i] - '0');
      }
      have_length = 1;
    } else if (header_value(line, line_len, "transfer-encoding", &value, &value_len)) return SG_SETUP_REQ_BAD;
    else if (header_value(line, line_len, "content-type", &value, &value_len)) {
      form_type = starts(value, value_len, "application/x-www-form-urlencoded") &&
                  (value_len == 33 || value[33] == ';' || value[33] == ' ');
    } else if (header_value(line, line_len, "origin", &value, &value_len)) {
      if (have_origin) return SG_SETUP_REQ_BAD;
      have_origin = 1;
      if (!is(value, value_len, origin)) foreign = 1;
    } else if (header_value(line, line_len, "sec-fetch-site", &value, &value_len)) {
      if (!is(value, value_len, "same-origin") && !is(value, value_len, "none")) foreign = 1;
    }
  }
  if (is_get) {
    if (have_length && declared != 0) return SG_SETUP_REQ_BAD;
    return own_host && path_end - path == 1 && path[0] == '/' ? SG_SETUP_REQ_PAGE : SG_SETUP_REQ_ELSEWHERE;
  }
  if (!own_host || foreign || !form_type || !have_length || declared == 0 || declared > SG_SETUP_BODY_MAX ||
      path_end - path != 5 || memcmp(path, "/save", 5) != 0) return SG_SETUP_REQ_BAD;
  *body_len = declared;
  return SG_SETUP_REQ_SAVE;
}

/* ---- the form ---- */

static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

/* Finds `name` in a urlencoded body and decodes its value. Returns the decoded length, FIELD_ABSENT when there is
 * no such field, FIELD_INVALID when it is malformed or does not fit: a password that is not there means an open
 * network, one that cannot be read must never be taken for that. */
#define FIELD_ABSENT (-1)
#define FIELD_INVALID (-2)
static int form_field(const char *body, size_t body_len, const char *name, char *out, size_t cap) {
  size_t name_len = strlen(name), at = 0;
  while (at < body_len) {
    const char *p = body + at, *amp = memchr(p, '&', body_len - at);
    size_t len = amp ? (size_t)(amp - p) : body_len - at;
    /* The name alone, without its "=", is a form no browser sends for this page. */
    if (len == name_len && memcmp(p, name, name_len) == 0) return FIELD_INVALID;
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
    at += len + 1;
  }
  return FIELD_ABSENT;
}

int sg_setup_parse_save(const char *body, size_t len, const char *token, sg_setup_entry *out) {
  char sent[SG_SETUP_TOKEN_LEN + 2];
  unsigned char diff = 0;
  int ssid_len, pass_len, i, ok;
  memset(out, 0, sizeof *out);
  if (len == 0 || len > SG_SETUP_BODY_MAX || strlen(token) != SG_SETUP_TOKEN_LEN) return -1;
  ok = form_field(body, len, "token", sent, sizeof sent) == SG_SETUP_TOKEN_LEN;
  /* In constant time: the token is all that stands between another page in the phone's browser and this form. */
  for (i = 0; ok && i < SG_SETUP_TOKEN_LEN; i++) diff |= (unsigned char)(sent[i] ^ token[i]);
  ok = ok && diff == 0;
  ssid_len = form_field(body, len, "ssid", out->ssid, sizeof out->ssid);
  pass_len = form_field(body, len, "pass", out->pass, sizeof out->pass);
  ok = ok && ssid_len >= 1;
  for (i = 0; ok && i < ssid_len; i++) if ((unsigned char)out->ssid[i] < 0x20 || out->ssid[i] == 0x7f) ok = 0;
  if (pass_len == FIELD_ABSENT) pass_len = 0;
  /* A passphrase of 8 to 63 printable characters, or 64 characters that are the raw key in hexadecimal: 64 is never
   * a passphrase, and NetworkManager takes it as the key. */
  ok = ok && (pass_len == 0 || (pass_len >= 8 && pass_len <= 63) || pass_len == 64);
  for (i = 0; ok && i < pass_len; i++) {
    if (pass_len == 64 ? hex_value(out->pass[i]) < 0 : (out->pass[i] < 0x20 || out->pass[i] > 0x7e)) ok = 0;
  }
  if (!ok) {
    memset(out, 0, sizeof *out);
    return -1;
  }
  if (pass_len == 0) out->pass[0] = 0;
  return 0;
}

/* ---- the answers ---- */

#define COMMON_HEADERS \
  "Cache-Control: no-store\r\nX-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\n" \
  "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'\r\n" \
  "Connection: close\r\n"

static size_t html_escape(const char *text, char *out, size_t cap) {
  size_t o = 0;
  for (; *text; text++) {
    const char *as = NULL;
    switch (*text) {
      case '<': as = "&lt;"; break;
      case '>': as = "&gt;"; break;
      case '&': as = "&amp;"; break;
      case '"': as = "&quot;"; break;
      case '\'': as = "&#39;"; break;
      default: break;
    }
    if ((unsigned char)*text < 0x20 || *text == 0x7f) return 0;
    if (as) {
      size_t n = strlen(as);
      if (o + n >= cap) return 0;
      memcpy(out + o, as, n);
      o += n;
    } else {
      if (o + 1 >= cap) return 0;
      out[o++] = *text;
    }
  }
  out[o] = 0;
  return o;
}

static size_t with_head(char *out, size_t cap, const char *status, const char *type, const char *extra, const char *body) {
  int n = snprintf(out, cap, "HTTP/1.1 %s\r\n%s%s%sContent-Length: %zu\r\n\r\n%s", status, type ? "Content-Type: " : "", type ? type : "",
                   type ? "\r\n" COMMON_HEADERS : COMMON_HEADERS, strlen(body), body);
  (void)extra;
  if (n <= 0 || (size_t)n >= cap) {
    if (cap) out[0] = 0;
    return 0;
  }
  return (size_t)n;
}

size_t sg_setup_page(char *out, size_t cap, const char *token, int failed, const char *const *networks, int count) {
  static char body[6144];
  char escaped[SG_SETUP_SSID_MAX * 6 + 1];
  size_t n = 0;
  int i;
#define ADD(...) do { int w = snprintf(body + n, sizeof body - n, __VA_ARGS__); if (w < 0 || (size_t)w >= sizeof body - n) { if (cap) out[0] = 0; return 0; } n += (size_t)w; } while (0)
  ADD("<!doctype html><html lang=\"tr\"><head><meta charset=\"utf-8\">"
      "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>SpaceGoat</title>"
      "<style>body{font-family:system-ui,sans-serif;margin:24px;max-width:420px}label{display:block;margin:14px 0 4px}"
      "input,button{font-size:17px;padding:10px;width:100%%;box-sizing:border-box}button{margin-top:20px}"
      ".e{color:#b00020;margin:12px 0}.h{color:#555;font-size:14px}</style></head><body><h1>SpaceGoat</h1>"
      "<p class=\"h\">Cihazın bağlanacağı ağı seçin. / Choose the network this device should join.</p>");
  if (failed) ADD("<p class=\"e\">Ağa bağlanılamadı, parolayı kontrol edin. / Could not join the network; check the password.</p>");
  ADD("<form method=\"post\" action=\"/save\"><input type=\"hidden\" name=\"token\" value=\"%s\">"
      "<label for=\"s\">Ağ adı / Network name</label><input id=\"s\" name=\"ssid\" maxlength=\"32\" required list=\"n\" "
      "autocapitalize=\"none\" autocorrect=\"off\"><datalist id=\"n\">", token);
  for (i = 0; networks && i < count && i < SG_SETUP_NETWORKS; i++) {
    if (!networks[i] || !networks[i][0] || strlen(networks[i]) > SG_SETUP_SSID_MAX || !html_escape(networks[i], escaped, sizeof escaped)) continue;
    ADD("<option value=\"%s\">", escaped);
  }
  ADD("</datalist><label for=\"p\">Parola / Password</label>"
      "<input id=\"p\" name=\"pass\" type=\"password\" maxlength=\"64\" autocomplete=\"off\">"
      "<p class=\"h\">8 ile 63 karakter ya da 64 haneli onaltılık anahtar. / 8 to 63 characters, or a 64-digit hexadecimal key.</p>"
      "<p class=\"h\">Parolasız ağ için boş bırakın. / Leave it empty for a network without a password.</p>"
      "<button type=\"submit\">Kaydet / Save</button></form></body></html>");
#undef ADD
  return with_head(out, cap, "200 OK", "text/html; charset=utf-8\r\nReferrer-Policy: same-origin", NULL, body);
}

size_t sg_setup_saved(char *out, size_t cap) {
  return with_head(out, cap, "200 OK", "text/html; charset=utf-8\r\nReferrer-Policy: no-referrer", NULL,
                   "<!doctype html><html lang=\"tr\"><head><meta charset=\"utf-8\">"
                   "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\"><title>SpaceGoat</title></head>"
                   "<body style=\"font-family:system-ui,sans-serif;margin:24px\"><h1>SpaceGoat</h1>"
                   "<p>Kaydedildi. Cihaz ağa bağlanmayı deniyor; sonucu cihazın ekranında görürsünüz. Bu ağ şimdi kapanacak.</p>"
                   "<p>Saved. The device is trying the network; its screen shows the result. This network will close now.</p>"
                   "</body></html>");
}

size_t sg_setup_redirect(char *out, size_t cap, const char *own) {
  int n = snprintf(out, cap, "HTTP/1.1 302 Found\r\nLocation: http://%s/\r\n" COMMON_HEADERS "Content-Length: 0\r\n\r\n", own);
  if (n <= 0 || (size_t)n >= cap) {
    if (cap) out[0] = 0;
    return 0;
  }
  return (size_t)n;
}

size_t sg_setup_refusal(char *out, size_t cap) {
  return with_head(out, cap, "400 Bad Request", "text/plain; charset=utf-8\r\nReferrer-Policy: no-referrer", NULL, "not accepted\n");
}

/* ---- the lines between the service and the display ---- */

static int name_ok(const char *s, size_t len) {
  size_t i;
  if (len < 11 || len > SG_SETUP_SSID_MAX || memcmp(s, "SpaceGoat-", 10) != 0) return 0;
  for (i = 10; i < len; i++) {
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z'))) return 0;
  }
  return 1;
}

int sg_setup_state_parse(const char *line, sg_setup_state *out) {
  static const struct { const char *word; sg_setup_phase phase; } plain[] = {
    {"closed", SG_SETUP_CLOSED}, {"want", SG_SETUP_WANTED}, {"trying", SG_SETUP_TRYING}, {"unavailable", SG_SETUP_UNAVAILABLE},
  };
  const char *name, *pass, *left, *flag;
  size_t i;
  unsigned seconds = 0;
  memset(out, 0, sizeof *out);
  for (i = 0; i < sizeof plain / sizeof plain[0]; i++) {
    if (strcmp(line, plain[i].word) == 0) {
      out->phase = plain[i].phase;
      return 0;
    }
  }
  if (strncmp(line, "joined ", 7) == 0) {
    /* The joined network's name, two hex digits a byte: 1 to 32 bytes, none that a screen would act on. */
    size_t digits = strlen(line + 7);
    if (digits < 2 || digits % 2 || digits > 2 * SG_SETUP_SSID_MAX) return -1;
    for (i = 0; i < digits / 2; i++) {
      int hi = hex_value(line[7 + 2 * i]), lo = hex_value(line[8 + 2 * i]), ch = hi * 16 + lo;
      if (hi < 0 || lo < 0 || ch < 0x20 || ch == 0x7f) {
        memset(out, 0, sizeof *out);
        return -1;
      }
      out->joined[i] = (char)ch;
    }
    out->phase = SG_SETUP_JOINED;
    return 0;
  }
  if (strncmp(line, "open ", 5) != 0) return -1;
  name = line + 5;
  pass = strchr(name, ' ');
  left = pass ? strchr(pass + 1, ' ') : NULL;
  flag = left ? strchr(left + 1, ' ') : NULL;
  if (!flag || !name_ok(name, (size_t)(pass - name)) || left - (pass + 1) != SG_SETUP_AP_PASS_LEN) return -1;
  for (i = 0; i < SG_SETUP_AP_PASS_LEN; i++) {
    char c = pass[1 + i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return -1;
  }
  if (flag - (left + 1) < 1 || flag - (left + 1) > 3 || (left[1] == '0' && flag - (left + 1) > 1)) return -1;
  for (i = 0; left + 1 + i < flag; i++) {
    if (left[1 + i] < '0' || left[1 + i] > '9') return -1;
    seconds = seconds * 10 + (unsigned)(left[1 + i] - '0');
  }
  if (seconds > SG_SETUP_WINDOW_S || (flag[1] != '0' && flag[1] != '1') || flag[2] != 0) return -1;
  out->phase = SG_SETUP_OPEN;
  memcpy(out->name, name, (size_t)(pass - name));
  memcpy(out->password, pass + 1, SG_SETUP_AP_PASS_LEN);
  out->left_s = seconds;
  out->failed = flag[1] == '1';
  return 0;
}

size_t sg_setup_state_line(char *out, size_t cap, const sg_setup_state *state) {
  int n;
  switch (state->phase) {
    case SG_SETUP_WANTED: n = snprintf(out, cap, "want\n"); break;
    case SG_SETUP_TRYING: n = snprintf(out, cap, "trying\n"); break;
    case SG_SETUP_JOINED: {
      size_t i, len = strlen(state->joined);
      n = snprintf(out, cap, "joined ");
      for (i = 0; n > 0 && (size_t)n + 3 < cap && i < len; i++) n += snprintf(out + n, cap - (size_t)n, "%02x", (unsigned char)state->joined[i]);
      if (len == 0 || i < len || n <= 0 || (size_t)n + 1 >= cap) n = 0;
      else out[n++] = '\n', out[n] = 0;
      break;
    }
    case SG_SETUP_UNAVAILABLE: n = snprintf(out, cap, "unavailable\n"); break;
    case SG_SETUP_OPEN: n = snprintf(out, cap, "open %s %s %u %d\n", state->name, state->password, state->left_s, state->failed ? 1 : 0); break;
    default: n = snprintf(out, cap, "closed\n"); break;
  }
  if (n <= 0 || (size_t)n >= cap) {
    if (cap) out[0] = 0;
    return 0;
  }
  return (size_t)n - 1;
}
