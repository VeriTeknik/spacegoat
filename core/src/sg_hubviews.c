/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Views from the hub service (spec/device.md, "Views from the hub service"): the body of up to three service views
 * a paired device may read beside its status. One pass checks that the body is UTF-8, one finds the version, one
 * checks the depth of a version 1 body, one reads its top level, and only then are the views read, each into its
 * place: nothing the caller holds is touched unless the body is taken. No memory is allocated and recursion is
 * bounded.
 */
#include <string.h>

#include "sg/core.h"
#include "sg_json.h"
#include "sg_view_card.h"

/* How deep the fields of a version 1 body sit below its top level at most (views, a view, its shape, nodes, a
 * node). A field the device does not know may hold seven levels wherever it is; a body of a newer version, whose
 * fields are not known, may be as deep as a version 1 body may. */
#define KNOWN_DEPTH 5

int sg_hubview_id_ok(const char *id) {
  size_t prefix = strlen(SG_HUBVIEW_ID_PREFIX), i;
  if (!id || strncmp(id, SG_HUBVIEW_ID_PREFIX, prefix) != 0 || !id[prefix]) return 0;
  for (i = prefix; id[i]; i++) {
    if (i >= SG_VIEW_ID_MAX) return 0;
    if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9') || id[i] == '-')) return 0;
  }
  return 1;
}

/* 1 and whether `v` is the integer 1 when the body is one well-formed object holding "v" exactly once. Any other
 * well-formed value of `v` is a newer version. */
static int find_version(const char *body, size_t len, int *one) {
  cursor c;
  unsigned seen = 0;
  int more;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key, *start;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    start = c.p;
    if (!skip_value(&c, 1 - KNOWN_DEPTH)) return 0;
    if (is_word(key, key_len, "v")) {
      ONCE(1u);
      *one = c.p - start == 1 && *start == '1';
    }
    more = object_next(&c);
  }
  return more == 0 && seen == 1u && at_end(&c);
}

/* ---- the depth of a version 1 body ---- */

/* What an object of a version 1 body holds: which of its fields are containers of the contract. Every other value
 * is a field's, and may nest seven levels from where it stands. */
enum { W_TOP, W_VIEW, W_SHAPE, W_ITEM };

static int walk_object(cursor *c, int what);

static int walk_array(cursor *c, int what) {
  int more = array_open(c);
  while (more == 1) {
    skip_space(c);
    if (at(c, '{') ? !walk_object(c, what) : !skip_value(c, 1)) return 0;
    more = array_next(c);
  }
  return more == 0;
}

static int walk_object(cursor *c, int what) {
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    int ok;
    if (!object_key(c, &key, &key_len)) return 0;
    if (what == W_TOP && is_word(key, key_len, "views") && at(c, '[')) ok = walk_array(c, W_VIEW);
    else if (what == W_VIEW && is_word(key, key_len, "shape") && at(c, '{')) ok = walk_object(c, W_SHAPE);
    else if (what == W_VIEW && is_word(key, key_len, "figures") && at(c, '[')) ok = walk_array(c, W_ITEM);
    else if (what == W_SHAPE && at(c, '[') &&
             (is_word(key, key_len, "bodies") || is_word(key, key_len, "nodes") || is_word(key, key_len, "steps"))) ok = walk_array(c, W_ITEM);
    else ok = skip_value(c, 1);
    if (!ok) return 0;
    more = object_next(c);
  }
  return more == 0;
}

/* ---- ids, compared as the text they decode to ---- */

static unsigned hex4(const char *p) {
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
static unsigned long next_point(const char **at_p, const char *end) {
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

typedef struct { const char *p; size_t len; } raw_text;

static int same_text(raw_text a, raw_text b) {
  const char *pa = a.p, *ea = a.p + a.len, *pb = b.p, *eb = b.p + b.len;
  while (pa < ea && pb < eb) {
    if (next_point(&pa, ea) != next_point(&pb, eb)) return 0;
  }
  return pa == ea && pb == eb;
}

/* ---- the top level ---- */

/* What the top level says, before anything is taken. Elements are kept where they stand in the body. */
typedef struct {
  char revision[17];
  uint32_t next_poll_s;
  unsigned count;
  const char *start[SG_HUBVIEWS_MAX], *end[SG_HUBVIEWS_MAX];
  raw_text id[SG_HUBVIEWS_MAX]; /* p NULL: the element names no id as a text */
} top_level;

/* The elements of `views` as sent: at most three, and no two objects with the same id. An element's id is its
 * first "id" whose value is a text; a second one leaves the view out later and is not compared. */
static int read_elements(cursor *c, top_level *t) {
  unsigned i, k;
  int more = array_open(c);
  while (more == 1) {
    if (t->count >= SG_HUBVIEWS_MAX) return 0;
    skip_space(c);
    t->start[t->count] = c->p;
    t->id[t->count].p = NULL;
    if (at(c, '{')) {
      int in = object_open(c);
      while (in == 1) {
        const char *key;
        size_t key_len;
        if (!object_key(c, &key, &key_len)) return 0;
        if (is_word(key, key_len, "id") && at(c, '"') && !t->id[t->count].p) {
          if (!raw_string(c, &t->id[t->count].p, &t->id[t->count].len)) return 0;
        } else if (!skip_value(c, 1 - KNOWN_DEPTH)) {
          return 0;
        }
        in = object_next(c);
      }
      if (in != 0) return 0;
    } else if (!skip_value(c, 1 - KNOWN_DEPTH)) {
      return 0;
    }
    t->end[t->count] = c->p;
    t->count++;
    more = array_next(c);
  }
  if (more != 0) return 0;
  for (i = 0; i < t->count; i++) {
    for (k = i + 1; k < t->count; k++) {
      if (t->id[i].p && t->id[k].p && same_text(t->id[i], t->id[k])) return 0;
    }
  }
  return 1;
}

static int read_top(const char *body, size_t len, top_level *t) {
  cursor c;
  unsigned seen = 0;
  uint64_t generated;
  int more;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len, i;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "generatedAt")) {
      ONCE(1u);
      if (!read_time(&c, &generated)) return 0;
    } else if (is_word(key, key_len, "revision")) {
      ONCE(2u);
      if (!raw_string(&c, &word, &word_len) || word_len != 16) return 0;
      for (i = 0; i < 16; i++) {
        if (!((word[i] >= '0' && word[i] <= '9') || (word[i] >= 'a' && word[i] <= 'f'))) return 0;
      }
      memcpy(t->revision, word, 16);
      t->revision[16] = 0;
    } else if (is_word(key, key_len, "nextPollSeconds")) {
      ONCE(4u);
      if (!read_uint(&c, &t->next_poll_s)) return 0;
    } else if (is_word(key, key_len, "views")) {
      ONCE(8u);
      if (!read_elements(&c, t)) return 0;
    } else if (!skip_value(&c, 1 - KNOWN_DEPTH)) {
      /* `v` among them: it was read. */
      return 0;
    }
    more = object_next(&c);
  }
  return more == 0 && seen == 15u && at_end(&c);
}

sg_hubviews_result sg_hubviews_parse(const char *body, size_t len, sg_hubviews *out) {
  top_level t;
  cursor c;
  unsigned i;
  int one = 0;
  if (!body || !out || len == 0 || len > SG_HUBVIEWS_BODY_MAX || !is_utf8(body, len)) return SG_HUBVIEWS_BAD;
  if (!find_version(body, len, &one)) return SG_HUBVIEWS_BAD;
  if (!one) return SG_HUBVIEWS_NEWER;
  c.p = body;
  c.end = body + len;
  if (!walk_object(&c, W_TOP)) return SG_HUBVIEWS_BAD;
  memset(&t, 0, sizeof t);
  if (!read_top(body, len, &t)) return SG_HUBVIEWS_BAD;
  /* The body is taken: from here on nothing refuses it. */
  sg_wipe(out, sizeof *out);
  memcpy(out->revision, t.revision, sizeof out->revision);
  out->next_poll_s = t.next_poll_s < SG_HUBVIEWS_POLL_MIN_S ? SG_HUBVIEWS_POLL_MIN_S
                     : t.next_poll_s > SG_HUBVIEWS_POLL_MAX_S ? SG_HUBVIEWS_POLL_MAX_S : t.next_poll_s;
  for (i = 0; i < t.count; i++) {
    sg_view *v = &out->view[out->n];
    if (*t.start[i] == '{' && sg_view_read_hub(t.start[i], (size_t)(t.end[i] - t.start[i]), v)) out->n++;
    else sg_wipe(v, sizeof *v); /* left out, and nothing of it stays */
  }
  return SG_HUBVIEWS_OK;
}
