/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The strict JSON reading the core's parsers share. For bodies of a fixed contract: every string is checked, nothing
 * is allocated, recursion is bounded. Internal to the core.
 */
#ifndef SG_JSON_H
#define SG_JSON_H
#include <string.h>

#include "sg/core.h"

/* How deep a value a parser does not know may nest before the body is refused. */
#define SKIP_DEPTH_MAX 8

typedef struct { const char *p, *end; } cursor;

static inline int at(const cursor *c, char ch) { return c->p < c->end && *c->p == ch; }

static inline void skip_space(cursor *c) {
  while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) c->p++;
}

/* Well-formed UTF-8: no overlong form, no surrogate, nothing past U+10FFFF, nothing cut short. */
static inline int is_utf8(const char *s, size_t len) {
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

static inline int is_hex(char ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'); }

/* A string token as it stands in the body, escapes and all. Used for keys, words of a vocabulary and anything
 * skipped: such text is compared or dropped, never shown. Its escapes are those of JSON and no others. */
static inline int raw_string(cursor *c, const char **start, size_t *len) {
  if (!at(c, '"')) return 0;
  c->p++;
  *start = c->p;
  while (c->p < c->end && *c->p != '"') {
    if ((unsigned char)*c->p < 0x20) return 0;
    if (*c->p == '\\') {
      c->p++;
      if (c->p >= c->end) return 0;
      if (*c->p == 'u') {
        int i;
        if (c->end - c->p < 5) return 0;
        for (i = 1; i <= 4; i++) if (!is_hex(c->p[i])) return 0;
        c->p += 4;
      } else if (*c->p == 0 || !strchr("\"\\/bfnrt", *c->p)) {
        return 0;
      }
    }
    c->p++;
  }
  if (c->p >= c->end) return 0;
  *len = (size_t)(c->p - *start);
  c->p++;
  return 1;
}

static inline unsigned hex4(const char *p) {
  unsigned v = 0;
  int i;
  for (i = 0; i < 4; i++) {
    char ch = p[i];
    v = v * 16u + (unsigned)(ch <= '9' ? ch - '0' : (ch | 0x20) - 'a' + 10);
  }
  return v;
}

/* The next code point of a string token that raw_string accepted, its escapes decoded (a pair of surrogates is
 * one code point); the body is UTF-8, so a byte above 0x7f starts a whole sequence. */
static inline unsigned long next_point(const char **at_p, const char *end) {
  const unsigned char *p = (const unsigned char *)*at_p;
  unsigned long cp;
  if (*p == '\\') {
    char e = (char)p[1];
    if (e != 'u') {
      *at_p += 2;
      switch (e) {
        case 'b': return 8;
        case 'f': return 12;
        case 'n': return 10;
        case 'r': return 13;
        case 't': return 9;
        default: return (unsigned char)e;
      }
    }
    cp = hex4((const char *)p + 2);
    *at_p += 6;
    if (cp >= 0xd800 && cp <= 0xdbff && end - *at_p >= 6 && (*at_p)[0] == '\\' && (*at_p)[1] == 'u') {
      unsigned long low = hex4(*at_p + 2);
      if (low >= 0xdc00 && low <= 0xdfff) {
        *at_p += 6;
        return 0x10000ul + ((cp - 0xd800ul) << 10) + (low - 0xdc00ul);
      }
    }
    return cp;
  }
  if (*p < 0x80) { *at_p += 1; return *p; }
  if (*p < 0xe0) { *at_p += 2; return ((unsigned long)(p[0] & 0x1f) << 6) | (p[1] & 0x3f); }
  if (*p < 0xf0) { *at_p += 3; return ((unsigned long)(p[0] & 0x0f) << 12) | ((unsigned long)(p[1] & 0x3f) << 6) | (p[2] & 0x3f); }
  *at_p += 4;
  return ((unsigned long)(p[0] & 0x07) << 18) | ((unsigned long)(p[1] & 0x3f) << 12) | ((unsigned long)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
}

/* A string token whose text, its escapes decoded, is printable ASCII (0x20 to 0x7e) of at most `cap` - 1 bytes,
 * copied NUL-terminated into `out` with its length. Anything else, a lone surrogate among it, is refused: for a
 * contract whose every name and text value is ASCII. */
static inline int read_ascii(cursor *c, char *out, size_t cap, size_t *out_len) {
  const char *s, *end;
  size_t len, n = 0;
  if (!raw_string(c, &s, &len)) return 0;
  end = s + len;
  while (s < end) {
    unsigned long cp = next_point(&s, end);
    if (cp < 0x20 || cp > 0x7e || n + 1 >= cap) return 0;
    out[n++] = (char)cp;
  }
  out[n] = 0;
  *out_len = n;
  return 1;
}

/* The largest integer a signed payload may hold, 2^53 - 1 (protocol.md section 2). */
#define JSON_INT_MAX 9007199254740991LL

/* An integer as the value rules allow it: an optional '-', digits with no leading zero, no fraction, no exponent,
 * within +-(2^53 - 1); "-0" is a second spelling of 0 and is refused. */
static inline int read_int53(cursor *c, int64_t *out) {
  int negative = 0;
  int64_t v = 0;
  const char *start;
  if (at(c, '-')) { negative = 1; c->p++; }
  start = c->p;
  /* Each digit is refused before it is added if it would take v past 2^53 - 1, so v * 10 + digit never comes near
   * the int64_t limit however many digits follow. */
  while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
    int64_t digit = (int64_t)(*c->p - '0');
    if (v > (JSON_INT_MAX - digit) / 10) return 0;
    v = v * 10 + digit;
    c->p++;
  }
  if (c->p == start) return 0;
  if (c->p - start > 1 && *start == '0') return 0;
  if (negative && v == 0) return 0;
  if (c->p < c->end && (*c->p == '.' || *c->p == 'e' || *c->p == 'E')) return 0;
  *out = negative ? -v : v;
  return 1;
}

static inline int is_word(const char *s, size_t len, const char *word) {
  return strlen(word) == len && memcmp(s, word, len) == 0;
}

static inline int take(cursor *c, const char *word) {
  size_t len = strlen(word);
  if ((size_t)(c->end - c->p) < len || memcmp(c->p, word, len) != 0) return 0;
  c->p += len;
  return 1;
}

/* Text that will be shown: 1 to `max_points` code points, only the two escapes the hub writes. */
static inline int read_text(cursor *c, char *out, size_t cap, unsigned max_points) {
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
static inline int read_uint(cursor *c, uint32_t *out) {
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

static inline int read_bool(cursor *c, uint8_t *out) {
  if (take(c, "true")) { *out = 1; return 1; }
  if (take(c, "false")) { *out = 0; return 1; }
  return 0;
}

/* The one time format the hub writes: "YYYY-MM-DDTHH:MM:SS.fffZ", a real date. */
static inline int read_time(cursor *c, uint64_t *out) {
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
static inline int object_open(cursor *c) {
  skip_space(c);
  if (!at(c, '{')) return -1;
  c->p++;
  skip_space(c);
  if (at(c, '}')) { c->p++; return 0; }
  return 1;
}

/* Reads `"key" :` and stops at the value. */
static inline int object_key(cursor *c, const char **key, size_t *len) {
  skip_space(c);
  if (!raw_string(c, key, len)) return 0;
  skip_space(c);
  if (!at(c, ':')) return 0;
  c->p++;
  skip_space(c);
  return 1;
}

/* After a value: 1 another key follows, 0 the object is closed, -1 malformed. */
static inline int object_next(cursor *c) {
  skip_space(c);
  if (at(c, '}')) { c->p++; return 0; }
  if (!at(c, ',')) return -1;
  c->p++;
  return 1;
}

static inline int skip_digits(cursor *c) {
  const char *start = c->p;
  while (c->p < c->end && *c->p >= '0' && *c->p <= '9') c->p++;
  return c->p > start;
}

/* A number as JSON writes it: a sign only in front, no leading zero, digits around a point, an exponent with
 * digits. */
static inline int skip_number(cursor *c) {
  if (at(c, '-')) c->p++;
  if (at(c, '0')) c->p++;
  else if (!skip_digits(c)) return 0;
  if (at(c, '.')) {
    c->p++;
    if (!skip_digits(c)) return 0;
  }
  if (at(c, 'e') || at(c, 'E')) {
    c->p++;
    if (at(c, '+') || at(c, '-')) c->p++;
    if (!skip_digits(c)) return 0;
  }
  /* "01" is not 0 followed by 1. */
  return !(c->p < c->end && *c->p >= '0' && *c->p <= '9');
}

/* ---- arrays ---- */

/* After '[': 1 an element is ahead, 0 the array was empty and is closed, -1 malformed. */
static inline int array_open(cursor *c) {
  skip_space(c);
  if (!at(c, '[')) return -1;
  c->p++;
  skip_space(c);
  if (at(c, ']')) { c->p++; return 0; }
  return 1;
}

/* After an element: 1 another follows, 0 the array is closed, -1 malformed. */
static inline int array_next(cursor *c) {
  skip_space(c);
  if (at(c, ']')) { c->p++; return 0; }
  if (!at(c, ',')) return -1;
  c->p++;
  return 1;
}

/* Skips any JSON value. */
static inline int skip_value(cursor *c, int depth) {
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
  return skip_number(c);
}

static inline int at_end(cursor *c) {
  skip_space(c);
  return c->p == c->end;
}

#define ONCE(bit) do { if (seen & (bit)) return 0; seen |= (bit); } while (0)

#endif
