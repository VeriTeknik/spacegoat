/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Asking the hub service to be paired (spec/device.md, "Enrollment"). A pure state machine: the board sends the
 * request and reports the answer; every decision about what to do with it is here, so it is tested on a host.
 */
#include <string.h>

#include "sg/core.h"

/* ---- the answer body: a flat JSON object of plain strings ---- */

typedef struct { const char *p, *end; } cursor;

static void skip_space(cursor *c) {
  while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) c->p++;
}

/* Reads a string token. The value is returned only when it has no escape; an escaped string is skipped whole,
 * so text inside it is never mistaken for a field. Returns 0 on malformed input. */
static int read_string(cursor *c, const char **start, size_t *len, int *plain) {
  if (c->p >= c->end || *c->p != '"') return 0;
  c->p++;
  *start = c->p;
  *plain = 1;
  while (c->p < c->end && *c->p != '"') {
    /* JSON allows no raw control character in a string; a NUL would also cut the copied value short. */
    if ((unsigned char)*c->p < 0x20) return 0;
    if (*c->p == '\\') {
      *plain = 0;
      c->p++;
      if (c->p >= c->end) return 0;
    }
    c->p++;
  }
  if (c->p >= c->end) return 0;
  *len = (size_t)(c->p - *start);
  c->p++;
  return 1;
}

/* Skips a number, true, false or null. Returns 0 for anything else. */
static int skip_literal(cursor *c) {
  static const char *const words[] = {"true", "false", "null"};
  const char *start = c->p;
  size_t w;
  for (w = 0; w < sizeof words / sizeof words[0]; w++) {
    size_t len = strlen(words[w]);
    if ((size_t)(c->end - c->p) >= len && memcmp(c->p, words[w], len) == 0) {
      c->p += len;
      return 1;
    }
  }
  while (c->p < c->end && ((*c->p >= '0' && *c->p <= '9') || *c->p == '-' || *c->p == '+' || *c->p == '.' || *c->p == 'e' || *c->p == 'E')) c->p++;
  return c->p > start;
}

/* Scans the whole body; copies the first plain string value of `key` into `out`. Returns 1 when the body is
 * well-formed, the field was found and it fits. `out` may be written even when it returns 0. */
static int json_scan(const char *body, size_t body_len, const char *key, char *out, size_t cap) {
  cursor c;
  size_t key_len = strlen(key);
  int found = 0;
  c.p = body;
  c.end = body + body_len;
  skip_space(&c);
  if (c.p >= c.end || *c.p != '{') return 0;
  c.p++;
  skip_space(&c);
  if (c.p < c.end && *c.p == '}') return 0;
  for (;;) {
    const char *name, *value;
    size_t name_len, value_len;
    int name_plain, value_plain;
    skip_space(&c);
    if (!read_string(&c, &name, &name_len, &name_plain)) return 0;
    skip_space(&c);
    if (c.p >= c.end || *c.p != ':') return 0;
    c.p++;
    skip_space(&c);
    if (c.p >= c.end) return 0;
    if (*c.p == '"') {
      if (!read_string(&c, &value, &value_len, &value_plain)) return 0;
      if (name_plain && value_plain && name_len == key_len && memcmp(name, key, key_len) == 0 && !found) {
        if (value_len + 1 > cap) return 0;
        memcpy(out, value, value_len);
        out[value_len] = 0;
        found = 1;
      }
    } else if (*c.p == '{' || *c.p == '[') {
      return 0; /* the answers this device reads are flat */
    } else {
      if (!skip_literal(&c)) return 0;
    }
    skip_space(&c);
    if (c.p >= c.end) return 0;
    if (*c.p == '}') {
      /* The object is the whole body: nothing but white space may follow it. */
      c.p++;
      skip_space(&c);
      return c.p == c.end ? found : 0;
    }
    if (*c.p != ',') return 0;
    c.p++;
  }
}

/* The plain string value of `key` at the top level of a well-formed flat object. On any failure `out` is empty:
 * a field read before the body turned out to be malformed is not kept. */
static int json_field(const char *body, size_t body_len, const char *key, char *out, size_t cap) {
  if (json_scan(body, body_len, key, out, cap)) return 1;
  out[0] = 0;
  return 0;
}

/* ---- time ---- */

static int two(const char *s, unsigned *out) {
  if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9') return 0;
  *out = (unsigned)(s[0] - '0') * 10u + (unsigned)(s[1] - '0');
  return 1;
}

uint64_t sg_parse_utc(const char *iso) {
  static const unsigned month_days[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  unsigned century, yy, year, month, day, hour, minute, second, leap, m;
  uint64_t days;
  size_t n = strlen(iso), i;
  if (n < 20) return 0;
  if (!two(iso, &century) || !two(iso + 2, &yy) || iso[4] != '-' || !two(iso + 5, &month) || iso[7] != '-' ||
      !two(iso + 8, &day) || iso[10] != 'T' || !two(iso + 11, &hour) || iso[13] != ':' || !two(iso + 14, &minute) ||
      iso[16] != ':' || !two(iso + 17, &second)) return 0;
  i = 19;
  if (iso[i] == '.') {
    i++;
    if (iso[i] < '0' || iso[i] > '9') return 0;
    while (iso[i] >= '0' && iso[i] <= '9') i++;
  }
  if (iso[i] != 'Z' || iso[i + 1] != 0) return 0;
  year = century * 100u + yy;
  leap = (year % 4u == 0 && year % 100u != 0) || year % 400u == 0;
  if (year < 1970 || month < 1 || month > 12 || day < 1 || hour > 23 || minute > 59 || second > 59) return 0;
  if (day > month_days[month - 1] + (month == 2 && leap ? 1u : 0u)) return 0;
  days = (uint64_t)(year - 1970u) * 365u + (year - 1969u) / 4u - (year - 1901u) / 100u + (year - 1601u) / 400u;
  for (m = 1; m < month; m++) days += month_days[m - 1] + (m == 2 && leap ? 1u : 0u);
  days += day - 1u;
  return days * 86400u + hour * 3600u + minute * 60u + second;
}

/* ---- the state machine ---- */

void sg_enroll_init(sg_enroll *e, const char *stored_code, const char *stored_device_id) {
  memset(e, 0, sizeof *e);
  e->view = SG_VIEW_STARTING;
  if (stored_device_id && sg_is_device_id(stored_device_id)) {
    memcpy(e->device_id, stored_device_id, 37);
    e->view = SG_VIEW_PAIRED;
    return;
  }
  if (stored_code && sg_is_pairing_code(stored_code)) memcpy(e->code, stored_code, SG_CODE_LEN + 1);
}

int sg_enroll_set_code(sg_enroll *e, const char *code) {
  if (!sg_is_pairing_code(code)) return -1;
  memcpy(e->code, code, SG_CODE_LEN + 1);
  e->expires_unix = 0;
  return 0;
}

void sg_enroll_clock_synced(sg_enroll *e) { e->resync = 0; }

sg_enroll_action sg_enroll_next(sg_enroll *e, uint64_t now_s, int clock_known) {
  if (e->device_id[0]) return SG_ENROLL_DONE;
  if (!e->code[0]) return SG_ENROLL_NEED_CODE;
  if (!clock_known) {
    e->view = SG_VIEW_NO_CLOCK;
    return SG_ENROLL_NEED_CLOCK;
  }
  if (e->resync) return SG_ENROLL_NEED_CLOCK;
  /* The clock is known again (set by the board, or synced): the screen does not go on saying it is not until the next
   * answer. A request the hub holds still shows its code. */
  if (e->view == SG_VIEW_NO_CLOCK) e->view = e->expires_unix ? SG_VIEW_PAIRING : SG_VIEW_STARTING;
  return now_s < e->next_at ? SG_ENROLL_WAIT : SG_ENROLL_POLL;
}

static void back_off(sg_enroll *e, uint64_t now_s, uint32_t jitter, sg_enroll_view view) {
  uint32_t step = e->backoff_s ? e->backoff_s * 2u : SG_ENROLL_POLL_S;
  if (step > SG_ENROLL_BACKOFF_MAX_S) step = SG_ENROLL_BACKOFF_MAX_S;
  e->backoff_s = step;
  e->next_at = now_s + step + jitter % (step / 4u + 1u);
  e->view = view;
}

static int text_is(const char *got, const char *want) { return strcmp(got, want) == 0; }

sg_enroll_change sg_enroll_on_reply(sg_enroll *e, const sg_enroll_reply *reply, uint64_t now_s, uint32_t jitter) {
  char status[16] = "", error[32] = "", text[40] = "";
  int readable;

  if (e->device_id[0]) return SG_ENROLL_KEEP; /* paired: no answer changes that */

  if (reply->transport == SG_TRANSPORT_NETWORK) { back_off(e, now_s, jitter, SG_VIEW_UNREACHABLE); return SG_ENROLL_KEEP; }
  if (reply->transport == SG_TRANSPORT_TLS) { back_off(e, now_s, jitter, SG_VIEW_TLS); return SG_ENROLL_KEEP; }
  if (reply->transport != SG_TRANSPORT_OK) { back_off(e, now_s, jitter, SG_VIEW_UNEXPECTED); return SG_ENROLL_KEEP; }

  if (reply->http_status == 401) {
    /* A wrong clock and a refused key look the same from here. Sync once and try; a second 401 in a row is a
     * refusal, and from then on the device only slows down: it never loops on the clock. */
    /* (The count is cleared by an accepted request only.) */
    if (e->unauthorized < 255) e->unauthorized++;
    if (e->unauthorized == 1) {
      e->resync = 1;
      e->next_at = now_s;
    } else {
      e->backoff_s = SG_ENROLL_BACKOFF_MAX_S; /* back_off keeps it at the cap */
      back_off(e, now_s, jitter, SG_VIEW_REFUSED);
    }
    return SG_ENROLL_KEEP;
  }
  /* The 401 count and the back-off step are forgiven only by an accepted request (202, 200) below: a hub that
   * mixes refusals with busy answers must not hold the device at the first step. */

  if (reply->body_len > SG_ENROLL_BODY_MAX) { back_off(e, now_s, jitter, SG_VIEW_UNEXPECTED); return SG_ENROLL_KEEP; }
  readable = reply->body != NULL;

  if (readable) {
    json_field(reply->body, reply->body_len, "status", status, sizeof status);
    json_field(reply->body, reply->body_len, "error", error, sizeof error);
  }

  if (reply->http_status == 202 && text_is(status, "pending")) {
    e->expires_unix = json_field(reply->body, reply->body_len, "expiresAt", text, sizeof text) ? sg_parse_utc(text) : 0;
    e->view = SG_VIEW_PAIRING;
    e->backoff_s = 0;
    e->conflicts = 0;
    e->unauthorized = 0;
    e->next_at = now_s + SG_ENROLL_POLL_S;
    return SG_ENROLL_KEEP;
  }
  if (reply->http_status == 200 && text_is(status, "enrolled") &&
      json_field(reply->body, reply->body_len, "deviceId", text, sizeof text) && sg_is_device_id(text)) {
    memcpy(e->device_id, text, 37);
    sg_wipe(e->code, sizeof e->code);
    e->view = SG_VIEW_PAIRED;
    e->backoff_s = 0;
    return SG_ENROLL_PAIRED;
  }
  if (reply->http_status == 409 && text_is(error, "new_code_required")) {
    /* Another request holds this code. The first new code is tried at once; after that each one waits, because
     * every new code spends the start budget of this network at the hub. */
    sg_wipe(e->code, sizeof e->code);
    e->expires_unix = 0;
    e->view = SG_VIEW_STARTING;
    if (e->conflicts < 255) e->conflicts++;
    if (e->conflicts == 1) {
      e->next_at = now_s;
    } else {
      back_off(e, now_s, jitter, SG_VIEW_BUSY);
    }
    return SG_ENROLL_NEW_CODE;
  }
  if (reply->http_status == 404) { back_off(e, now_s, jitter, SG_VIEW_NOT_OPEN); return SG_ENROLL_KEEP; }
  if (reply->http_status == 429 || reply->http_status == 503) { back_off(e, now_s, jitter, SG_VIEW_BUSY); return SG_ENROLL_KEEP; }
  back_off(e, now_s, jitter, SG_VIEW_UNEXPECTED);
  return SG_ENROLL_KEEP;
}

size_t sg_enroll_body(const char *public_key, const char *code, char *out, size_t cap) {
  static const char head[] = "{\"code\":\"", middle[] = "\",\"publicKey\":\"", tail[] = "\"}";
  size_t key_len = strlen(public_key), n = 0, i;
  if (!sg_is_pairing_code(code)) return 0;
  /* "ed25519:" and 43 base64url characters: nothing in it needs escaping, and nothing else is sent. */
  if (key_len != 51 || memcmp(public_key, "ed25519:", 8) != 0) return 0;
  for (i = 8; i < key_len; i++) {
    char ch = public_key[i];
    if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) return 0;
  }
  if (sizeof head - 1 + SG_CODE_LEN + sizeof middle - 1 + key_len + sizeof tail > cap) return 0;
  memcpy(out + n, head, sizeof head - 1); n += sizeof head - 1;
  memcpy(out + n, code, SG_CODE_LEN); n += SG_CODE_LEN;
  memcpy(out + n, middle, sizeof middle - 1); n += sizeof middle - 1;
  memcpy(out + n, public_key, key_len); n += key_len;
  memcpy(out + n, tail, sizeof tail); n += sizeof tail - 1;
  return n;
}
