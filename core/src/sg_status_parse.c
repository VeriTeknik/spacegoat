/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The status body a paired device reads (spec/device.md, "Status"). One pass checks that the body is UTF-8, one
 * finds the version, one reads the fields. No memory is allocated and recursion is bounded.
 */
#include <string.h>

#include "sg/core.h"

/* How deep a value this version does not know may nest before the body is refused. */
#define SKIP_DEPTH_MAX 8
/* How deep the fields this version knows sit at most (headline, items, an item). The pass that only looks for the
 * version skips them too, and gives them that much more room, so that an unknown field is allowed the same depth
 * wherever it is. */
#define KNOWN_DEPTH 3

typedef struct { const char *p, *end; } cursor;

static int at(const cursor *c, char ch) { return c->p < c->end && *c->p == ch; }

static void skip_space(cursor *c) {
  while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) c->p++;
}

/* Well-formed UTF-8: no overlong form, no surrogate, nothing past U+10FFFF, nothing cut short. */
static int is_utf8(const char *s, size_t len) {
  const unsigned char *p = (const unsigned char *)s, *end = p + len;
  while (p < end) {
    unsigned char b = *p;
    size_t need, i;
    if (b < 0x80) { p++; continue; }
    if (b >= 0xc2 && b <= 0xdf) need = 1;
    else if (b >= 0xe0 && b <= 0xef) need = 2;
    else if (b >= 0xf0 && b <= 0xf4) need = 3;
    else return 0;
    if ((size_t)(end - p) <= need) return 0;
    for (i = 1; i <= need; i++) if ((p[i] & 0xc0) != 0x80) return 0;
    if (b == 0xe0 && p[1] < 0xa0) return 0;
    if (b == 0xed && p[1] > 0x9f) return 0;
    if (b == 0xf0 && p[1] < 0x90) return 0;
    if (b == 0xf4 && p[1] > 0x8f) return 0;
    p += need + 1;
  }
  return 1;
}

/* A string token as it stands in the body, escapes and all. Used for keys, words of a vocabulary and anything
 * skipped: such text is compared or dropped, never shown. */
static int raw_string(cursor *c, const char **start, size_t *len) {
  if (!at(c, '"')) return 0;
  c->p++;
  *start = c->p;
  while (c->p < c->end && *c->p != '"') {
    if ((unsigned char)*c->p < 0x20) return 0;
    if (*c->p == '\\') {
      c->p++;
      if (c->p >= c->end || (unsigned char)*c->p < 0x20) return 0;
    }
    c->p++;
  }
  if (c->p >= c->end) return 0;
  *len = (size_t)(c->p - *start);
  c->p++;
  return 1;
}

static int is_word(const char *s, size_t len, const char *word) {
  return strlen(word) == len && memcmp(s, word, len) == 0;
}

static int take(cursor *c, const char *word) {
  size_t len = strlen(word);
  if ((size_t)(c->end - c->p) < len || memcmp(c->p, word, len) != 0) return 0;
  c->p += len;
  return 1;
}

/* Text that will be shown: 1 to `max_points` code points, only the two escapes the hub writes. */
static int read_text(cursor *c, char *out, size_t cap, unsigned max_points) {
  size_t n = 0;
  unsigned points = 0;
  if (!at(c, '"')) return 0;
  c->p++;
  for (;;) {
    unsigned char ch;
    if (c->p >= c->end) return 0;
    ch = (unsigned char)*c->p;
    if (ch == '"') break;
    if (ch < 0x20) return 0;
    if (ch == '\\') {
      c->p++;
      if (c->p >= c->end) return 0;
      ch = (unsigned char)*c->p;
      if (ch != '"' && ch != '\\') return 0;
    }
    if ((ch & 0xc0) != 0x80 && ++points > max_points) return 0;
    if (n + 1 >= cap) return 0;
    out[n++] = (char)ch;
    c->p++;
  }
  c->p++;
  out[n] = 0;
  return points > 0;
}

/* A non-negative integer that fits in 32 bits: no sign, no leading zero, no fraction, no exponent. */
static int read_uint(cursor *c, uint32_t *out) {
  uint64_t v = 0;
  const char *start = c->p;
  while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
    v = v * 10u + (uint64_t)(*c->p - '0');
    if (v > 0xffffffffu) return 0;
    c->p++;
  }
  if (c->p == start) return 0;
  if (c->p - start > 1 && *start == '0') return 0;
  if (c->p < c->end && (*c->p == '.' || *c->p == 'e' || *c->p == 'E')) return 0;
  *out = (uint32_t)v;
  return 1;
}

static int read_bool(cursor *c, uint8_t *out) {
  if (take(c, "true")) { *out = 1; return 1; }
  if (take(c, "false")) { *out = 0; return 1; }
  return 0;
}

/* The one time format the hub writes: "YYYY-MM-DDTHH:MM:SS.fffZ", a real date. */
static int read_time(cursor *c, uint64_t *out) {
  const char *s;
  size_t len;
  char text[25];
  if (!raw_string(c, &s, &len) || len != 24) return 0;
  memcpy(text, s, 24);
  text[24] = 0;
  if (text[19] != '.' || text[23] != 'Z') return 0;
  *out = sg_parse_utc(text);
  return *out != 0;
}

/* ---- objects ---- */

/* After '{': 1 a key is ahead, 0 the object was empty and is closed, -1 malformed. */
static int object_open(cursor *c) {
  skip_space(c);
  if (!at(c, '{')) return -1;
  c->p++;
  skip_space(c);
  if (at(c, '}')) { c->p++; return 0; }
  return 1;
}

/* Reads `"key" :` and stops at the value. */
static int object_key(cursor *c, const char **key, size_t *len) {
  skip_space(c);
  if (!raw_string(c, key, len)) return 0;
  skip_space(c);
  if (!at(c, ':')) return 0;
  c->p++;
  skip_space(c);
  return 1;
}

/* After a value: 1 another key follows, 0 the object is closed, -1 malformed. */
static int object_next(cursor *c) {
  skip_space(c);
  if (at(c, '}')) { c->p++; return 0; }
  if (!at(c, ',')) return -1;
  c->p++;
  return 1;
}

/* Skips any JSON value. */
static int skip_value(cursor *c, int depth) {
  const char *s;
  size_t len;
  skip_space(c);
  if (depth > SKIP_DEPTH_MAX || c->p >= c->end) return 0;
  if (*c->p == '"') return raw_string(c, &s, &len);
  if (*c->p == '{') {
    int more = object_open(c);
    while (more == 1) {
      if (!object_key(c, &s, &len) || !skip_value(c, depth + 1)) return 0;
      more = object_next(c);
    }
    return more == 0;
  }
  if (*c->p == '[') {
    c->p++;
    skip_space(c);
    if (at(c, ']')) { c->p++; return 1; }
    for (;;) {
      if (!skip_value(c, depth + 1)) return 0;
      skip_space(c);
      if (at(c, ']')) { c->p++; return 1; }
      if (!at(c, ',')) return 0;
      c->p++;
    }
  }
  if (take(c, "true") || take(c, "false") || take(c, "null")) return 1;
  {
    const char *start = c->p;
    while (c->p < c->end && ((*c->p >= '0' && *c->p <= '9') || *c->p == '-' || *c->p == '+' || *c->p == '.' || *c->p == 'e' || *c->p == 'E')) c->p++;
    return c->p > start;
  }
}

static int at_end(cursor *c) {
  skip_space(c);
  return c->p == c->end;
}

#define ONCE(bit) do { if (seen & (bit)) return 0; seen |= (bit); } while (0)

/* ---- the version ---- */

/* 1 and the version when the body is one well-formed object holding "v" exactly once, as a plain integer. */
static int find_version(const char *body, size_t len, uint32_t *version) {
  cursor c;
  unsigned seen = 0;
  int more;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "v")) {
      ONCE(1u);
      if (!read_uint(&c, version)) return 0;
    } else if (!skip_value(&c, 1 - KNOWN_DEPTH)) {
      return 0;
    }
    more = object_next(&c);
  }
  return more == 0 && seen == 1u && at_end(&c);
}

/* ---- version 1 ---- */

static int read_company(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "name")) {
      ONCE(1u);
      if (!read_text(c, out->company, sizeof out->company, SG_COMPANY_NAME_POINTS)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 1u;
}

static int read_item(cursor *c, sg_status_item *item) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "kind")) {
      ONCE(1u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "vps")) item->kind = SG_KIND_VPS;
      else if (is_word(word, word_len, "server")) item->kind = SG_KIND_SERVER;
      else if (is_word(word, word_len, "domain")) item->kind = SG_KIND_DOMAIN;
      else if (is_word(word, word_len, "contract_item")) item->kind = SG_KIND_CONTRACT_ITEM;
      else item->kind = SG_KIND_SERVICE;
    } else if (is_word(key, key_len, "name")) {
      ONCE(2u);
      if (take(c, "null")) item->name[0] = 0;
      else if (!read_text(c, item->name, sizeof item->name, SG_ITEM_NAME_POINTS)) return 0;
    } else if (is_word(key, key_len, "since")) {
      ONCE(4u);
      if (!read_time(c, &item->since_unix)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 7u;
}

static int read_items(cursor *c, sg_status_body *out) {
  if (!at(c, '[')) return 0;
  c->p++;
  skip_space(c);
  if (at(c, ']')) { c->p++; return 1; }
  for (;;) {
    if (out->item_count >= SG_STATUS_ITEMS_MAX) return 0;
    if (!read_item(c, &out->items[out->item_count])) return 0;
    out->item_count++;
    skip_space(c);
    if (at(c, ']')) { c->p++; return 1; }
    if (!at(c, ',')) return 0;
    c->p++;
  }
}

static int read_headline(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len, i;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "level")) {
      ONCE(1u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "calm")) out->level = SG_LEVEL_CALM;
      else if (is_word(word, word_len, "decision_pending")) out->level = SG_LEVEL_DECISION_PENDING;
      else if (is_word(word, word_len, "critical")) out->level = SG_LEVEL_CRITICAL;
      else if (is_word(word, word_len, "unknown")) out->level = SG_LEVEL_UNKNOWN;
      else return 0;
    } else if (is_word(key, key_len, "label")) {
      ONCE(2u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "all_calm")) out->label = SG_LABEL_ALL_CALM;
      else if (is_word(word, word_len, "decisions_pending")) out->label = SG_LABEL_DECISIONS_PENDING;
      else if (is_word(word, word_len, "unreachable")) out->label = SG_LABEL_UNREACHABLE;
      else if (is_word(word, word_len, "no_monitoring")) out->label = SG_LABEL_NO_MONITORING;
      else if (is_word(word, word_len, "monitoring_paused")) out->label = SG_LABEL_MONITORING_PAUSED;
      else if (is_word(word, word_len, "monitoring_stale")) out->label = SG_LABEL_MONITORING_STALE;
      else return 0;
    } else if (is_word(key, key_len, "count")) {
      ONCE(4u);
      if (!read_uint(c, &out->count)) return 0;
    } else if (is_word(key, key_len, "revision")) {
      ONCE(8u);
      if (!raw_string(c, &word, &word_len) || word_len != 16) return 0;
      for (i = 0; i < 16; i++) {
        if (!((word[i] >= '0' && word[i] <= '9') || (word[i] >= 'a' && word[i] <= 'f'))) return 0;
      }
      memcpy(out->revision, word, 16);
      out->revision[16] = 0;
    } else if (is_word(key, key_len, "items")) {
      ONCE(16u);
      if (!read_items(c, out)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 31u;
}

static int read_monitored(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "total")) {
      ONCE(1u);
      if (!read_uint(c, &out->total)) return 0;
    } else if (is_word(key, key_len, "reachable")) {
      ONCE(2u);
      if (!read_uint(c, &out->reachable)) return 0;
    } else if (is_word(key, key_len, "notLive")) {
      ONCE(4u);
      if (!read_uint(c, &out->not_live)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 7u;
}

/* The pairs of the contract; any other is not a headline this software may draw. */
static int is_pair(sg_level level, sg_label label) {
  switch (label) {
    case SG_LABEL_ALL_CALM: return level == SG_LEVEL_CALM;
    case SG_LABEL_DECISIONS_PENDING: return level == SG_LEVEL_DECISION_PENDING;
    case SG_LABEL_UNREACHABLE: return level == SG_LEVEL_CRITICAL;
    case SG_LABEL_NO_MONITORING:
    case SG_LABEL_MONITORING_PAUSED:
    case SG_LABEL_MONITORING_STALE: return level == SG_LEVEL_UNKNOWN;
  }
  return 0;
}

static int read_v1(const char *body, size_t len, sg_status_body *out) {
  cursor c;
  unsigned seen = 0;
  uint32_t version;
  uint64_t generated;
  int more;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "v")) {
      if (!read_uint(&c, &version)) return 0;
    } else if (is_word(key, key_len, "company")) {
      ONCE(1u);
      if (!read_company(&c, out)) return 0;
    } else if (is_word(key, key_len, "headline")) {
      ONCE(2u);
      if (!read_headline(&c, out)) return 0;
    } else if (is_word(key, key_len, "monitored")) {
      ONCE(4u);
      if (!read_monitored(&c, out)) return 0;
    } else if (is_word(key, key_len, "fresh")) {
      ONCE(8u);
      if (!read_bool(&c, &out->fresh)) return 0;
    } else if (is_word(key, key_len, "showNames")) {
      ONCE(16u);
      if (!read_bool(&c, &out->show_names)) return 0;
    } else if (is_word(key, key_len, "generatedAt")) {
      ONCE(32u);
      if (!read_time(&c, &generated)) return 0;
    } else if (is_word(key, key_len, "nextPollSeconds")) {
      ONCE(64u);
      if (!read_uint(&c, &out->next_poll_s)) return 0;
    } else if (!skip_value(&c, 1)) {
      return 0;
    }
    more = object_next(&c);
  }
  if (more != 0 || seen != 127u || !at_end(&c)) return 0;
  if (!is_pair(out->level, out->label)) return 0;
  /* A critical headline counts at least the services it lists, and at least one. */
  if (out->level == SG_LEVEL_CRITICAL && (out->count == 0 || out->count < out->item_count)) return 0;
  /* Stale monitoring data is never calm: a body that says both is not believed. */
  if (out->level == SG_LEVEL_CALM && !out->fresh) return 0;
  if (!out->show_names) {
    /* The person chose not to have service names on this device: none is kept, whatever was sent. */
    size_t i;
    for (i = 0; i < SG_STATUS_ITEMS_MAX; i++) memset(out->items[i].name, 0, sizeof out->items[i].name);
  }
  if (out->level != SG_LEVEL_CRITICAL) {
    out->item_count = 0;
    memset(out->items, 0, sizeof out->items);
  }
  return 1;
}

sg_parse_result sg_status_parse(const char *body, size_t len, sg_status_body *out) {
  uint32_t version = 0;
  memset(out, 0, sizeof *out);
  if (!body || len == 0 || len > SG_STATUS_BODY_MAX) return SG_PARSE_MALFORMED;
  if (!is_utf8(body, len)) return SG_PARSE_MALFORMED;
  if (!find_version(body, len, &version)) return SG_PARSE_MALFORMED;
  if (version != 1u) return SG_PARSE_VERSION;
  if (!read_v1(body, len, out)) {
    memset(out, 0, sizeof *out);
    return SG_PARSE_MALFORMED;
  }
  return SG_PARSE_OK;
}
