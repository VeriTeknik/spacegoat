/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Views (spec/device.md, "Views"): what stands on the status screen, laid out the same whether the device made it
 * from the status, the hub service sent it or it came as a card. Here a card body of either format becomes a local
 * view, a hub view of the views body becomes a service view, a view is checked whole, and the colour of a shape's
 * filled part is decided. The parts of a view are read by the same code for both: a card is strict about every
 * name, a hub view skips the names it does not know. Pure.
 */
#include <string.h>

#include "sg/core.h"
#include "sg_json.h"
#include "sg_view_card.h"

/* ---- texts ---- */

static unsigned points_of(const char *s, size_t len) {
  unsigned n = 0;
  size_t i;
  for (i = 0; i < len; i++) if (((unsigned char)s[i] & 0xc0) != 0x80) n++;
  return n;
}

/* Where code point `point` of `s` starts, in bytes. */
static size_t byte_of(const char *s, unsigned point) {
  size_t i = 0;
  unsigned n = 0;
  while (s[i]) {
    if (((unsigned char)s[i] & 0xc0) != 0x80) {
      if (n == point) return i;
      n++;
    }
    i++;
  }
  return i;
}

/* A text held in a buffer of `cap` bytes: ended within it, valid UTF-8, nothing below U+0020, and `min` to `max`
 * code points long. */
static int text_ok(const char *s, size_t cap, unsigned min, unsigned max) {
  size_t len = 0, i;
  unsigned points;
  while (len < cap && s[len]) len++;
  if (len == cap || !is_utf8(s, len)) return 0;
  for (i = 0; i < len; i++) if ((unsigned char)s[i] < 0x20) return 0;
  points = points_of(s, len);
  return points >= min && points <= max;
}

/* A text that may be empty: "" is taken as it stands, anything else as read_text reads it. */
static int read_text_or_empty(cursor *c, char *out, size_t cap, unsigned max_points) {
  if (take(c, "\"\"")) {
    out[0] = 0;
    return 1;
  }
  return read_text(c, out, cap, max_points);
}

/* The line of the second format: at most one pair of marks around a part that is not only spaces, which is kept
 * as a range and not as text. */
static int read_line(cursor *c, sg_view *v) {
  char raw[(SG_VIEW_LINE_POINTS + 2) * 4 + 1];
  size_t len, i, first = 0, second = 0, n = 0;
  unsigned stars = 0, points;
  int inner = 0;
  if (!read_text(c, raw, sizeof raw, SG_VIEW_LINE_POINTS + 2)) return 0;
  len = strlen(raw);
  for (i = 0; i < len; i++) {
    if (raw[i] != '*') continue;
    if (stars == 0) first = i;
    else second = i;
    stars++;
  }
  if (stars != 0 && stars != 2) return 0;
  if (stars == 2) {
    for (i = first + 1; i < second; i++) if (raw[i] != ' ') inner = 1;
    if (!inner) return 0;
  }
  /* What is kept is counted before it is copied: `raw` holds two letters more than `line` can. The marks are one
   * byte and one code point each. */
  points = points_of(raw, len) - stars;
  if (points < 1 || points > SG_VIEW_LINE_POINTS || len - stars >= sizeof v->line) return 0;
  for (i = 0; i < len; i++) if (stars == 0 || (i != first && i != second)) v->line[n++] = raw[i];
  v->line[n] = 0;
  if (stars == 2) {
    v->mark_start = (uint8_t)points_of(raw, first);
    v->mark_len = (uint8_t)points_of(raw + first + 1, second - first - 1);
  }
  return 1;
}

/* ---- the parts of a view ---- */

/* A name the reader does not know: a card refuses it, a hub view skips it, whatever it holds (its depth was
 * checked with the whole body). */
static int unknown(cursor *c, int hub) { return hub && skip_value(c, 1); }

static int read_tone(cursor *c, sg_tone *out) {
  const char *word;
  size_t len;
  if (!raw_string(c, &word, &len)) return 0;
  if (is_word(word, len, "calm")) *out = SG_TONE_CALM;
  else if (is_word(word, len, "attention")) *out = SG_TONE_ATTENTION;
  else if (is_word(word, len, "critical")) *out = SG_TONE_CRITICAL;
  else return 0;
  return 1;
}

static int read_upto(cursor *c, uint32_t max, uint32_t *out) { return read_uint(c, out) && *out <= max; }

enum { E_A = 1, E_B = 2, E_C = 4 };

/* {"value":..,"label":..}, each once. */
static int read_figure(cursor *c, sg_figure *f, int hub) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "value")) {
      ONCE(E_A);
      if (!read_text(c, f->value, sizeof f->value, SG_VIEW_FIGURE_VALUE_POINTS)) return 0;
    } else if (is_word(key, key_len, "label")) {
      ONCE(E_B);
      if (!read_text(c, f->label, sizeof f->label, SG_VIEW_FIGURE_LABEL_POINTS)) return 0;
    } else if (!unknown(c, hub)) return 0;
    more = object_next(c);
  }
  return more == 0 && seen == (E_A | E_B);
}

static int read_figures(cursor *c, sg_view *v, int hub) {
  int more = array_open(c);
  while (more == 1) {
    if (v->figure_count >= SG_VIEW_FIGURES_MAX || !read_figure(c, &v->figures[v->figure_count], hub)) return 0;
    v->figure_count++;
    more = array_next(c);
  }
  return more == 0;
}

/* {"name":..,"fill":..,"size":..} */
static int read_body_item(cursor *c, sg_shape_body *b, int hub) {
  unsigned seen = 0;
  uint32_t n;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "name")) {
      ONCE(E_A);
      if (!read_text(c, b->name, sizeof b->name, SG_VIEW_BODY_NAME_POINTS)) return 0;
    } else if (is_word(key, key_len, "fill")) {
      ONCE(E_B);
      if (!read_upto(c, 100, &n)) return 0;
      b->fill = (uint8_t)n;
    } else if (is_word(key, key_len, "size")) {
      ONCE(E_C);
      if (!read_upto(c, SG_VIEW_BODY_SIZE_MAX, &n) || n < 1) return 0;
      b->size = (uint8_t)n;
    } else if (!unknown(c, hub)) return 0;
    more = object_next(c);
  }
  return more == 0 && seen == (E_A | E_B | E_C);
}

/* {"name":..,"count":..}, and in a hub view "tone" too: a card's node has none. */
static int read_node(cursor *c, sg_shape_node *node, int hub) {
  unsigned seen = 0;
  uint32_t n;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "name")) {
      ONCE(E_A);
      if (!read_text(c, node->name, sizeof node->name, SG_VIEW_NODE_NAME_POINTS)) return 0;
    } else if (is_word(key, key_len, "count")) {
      ONCE(E_B);
      if (!read_upto(c, SG_VIEW_NODE_COUNT_MAX, &n)) return 0;
      node->count = (uint16_t)n;
    } else if (hub && is_word(key, key_len, "tone")) {
      ONCE(E_C);
      if (!read_tone(c, &node->tone)) return 0;
    } else if (!unknown(c, hub)) return 0;
    more = object_next(c);
  }
  return more == 0 && seen == (hub ? (E_A | E_B | E_C) : (E_A | E_B));
}

/* {"ok":true|false} */
static int read_step(cursor *c, uint8_t *ok, int hub) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "ok")) {
      ONCE(E_A);
      if (!read_bool(c, ok)) return 0;
    } else if (!unknown(c, hub)) return 0;
    more = object_next(c);
  }
  return more == 0 && seen == E_A;
}

/* Reads an array of up to `max` items with `item`, into a shape's count. */
#define READ_ITEMS(c, s, max, item, array, hub) \
  do { \
    int more_ = array_open(c); \
    while (more_ == 1) { \
      if ((s)->count >= (max) || !item(c, &(s)->array[(s)->count], hub)) return 0; \
      (s)->count++; \
      more_ = array_next(c); \
    } \
    if (more_ != 0) return 0; \
  } while (0)

/* ---- shapes ---- */

enum { S_KIND = 1, S_FILL = 2, S_PEAK = 4, S_BODIES = 8, S_NODES = 16, S_STEPS = 32 };

static int kind_named(const char *s, size_t len, sg_shape_kind *out) {
  static const char *const names[] = {"sphere", "bodies", "stream", "ring", "constellation", "horizon", "row"};
  size_t i;
  for (i = 0; i < sizeof names / sizeof names[0]; i++) {
    if (is_word(s, len, names[i])) {
      *out = (sg_shape_kind)i;
      return 1;
    }
  }
  return 0;
}

/* The fields each kind carries, besides its kind: exactly these. */
static unsigned fields_of(sg_shape_kind kind) {
  switch (kind) {
    case SG_SHAPE_BODIES: return S_BODIES;
    case SG_SHAPE_STREAM: return S_FILL | S_PEAK;
    case SG_SHAPE_RING: return S_FILL;
    case SG_SHAPE_CONSTELLATION: return S_NODES;
    case SG_SHAPE_ROW: return S_STEPS;
    default: return 0;
  }
}

/* A shape of a card or a hub view. Its fields come in any order, so the kind is checked against them once all are
 * read; a field of 10.2 that is not of its kind makes it no shape, in a hub view too. */
static int read_shape(cursor *c, sg_shape *s, int hub) {
  unsigned seen = 0;
  uint32_t n;
  int more = object_open(c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "kind")) {
      ONCE(S_KIND);
      if (!raw_string(c, &word, &word_len) || !kind_named(word, word_len, &s->kind)) return 0;
    } else if (is_word(key, key_len, "fill")) {
      ONCE(S_FILL);
      if (!read_upto(c, 100, &n)) return 0;
      s->fill = (uint8_t)n;
    } else if (is_word(key, key_len, "peak")) {
      ONCE(S_PEAK);
      if (!read_upto(c, 100, &n)) return 0;
      s->peak = (uint8_t)n;
    } else if (is_word(key, key_len, "bodies")) {
      ONCE(S_BODIES);
      READ_ITEMS(c, s, SG_VIEW_BODIES_MAX, read_body_item, bodies, hub);
    } else if (is_word(key, key_len, "nodes")) {
      ONCE(S_NODES);
      READ_ITEMS(c, s, SG_VIEW_NODES_MAX, read_node, nodes, hub);
    } else if (is_word(key, key_len, "steps")) {
      ONCE(S_STEPS);
      READ_ITEMS(c, s, SG_VIEW_STEPS_MAX, read_step, steps, hub);
    } else if (!unknown(c, hub)) return 0;
    more = object_next(c);
  }
  /* Only one of the arrays can be there, so the count is that array's. A sphere is the status's. */
  if (more != 0 || !(seen & S_KIND) || s->kind == SG_SHAPE_SPHERE) return 0;
  if (seen != (S_KIND | fields_of(s->kind))) return 0;
  if (s->kind == SG_SHAPE_CONSTELLATION && s->count < SG_VIEW_NODES_MIN) return 0;
  if ((s->kind == SG_SHAPE_BODIES || s->kind == SG_SHAPE_ROW) && s->count < 1) return 0;
  return 1;
}

/* ---- a card ---- */

enum {
  F_TITLE = 1, F_VALUE = 2, F_NOTE = 4, F_BAR = 8,                        /* the first format */
  F_EYEBROW = 16, F_LINE = 32, F_MORE = 64, F_FIGURES = 128, F_SHAPE = 256, /* the second */
  F_TTL = 512                                                              /* both */
};
#define F_FIRST (F_TITLE | F_VALUE | F_NOTE | F_BAR)
#define F_SECOND (F_EYEBROW | F_LINE | F_MORE | F_FIGURES | F_SHAPE)

int sg_view_read_card(const char *body, size_t len, sg_view *out, uint32_t *ttl_s) {
  cursor c;
  unsigned seen = 0;
  int more, has_bar = 0;
  uint32_t n;
  if (!body || len > SG_CARD_BODY_MAX || !is_utf8(body, len)) return 0;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    /* A card says nothing this software does not show: "tone", "source" and every other name are refused. */
    if (is_word(key, key_len, "title")) {
      ONCE(F_TITLE);
      if (!read_text(&c, out->eyebrow, sizeof out->eyebrow, SG_CARD_TITLE_POINTS)) return 0;
    } else if (is_word(key, key_len, "value")) {
      /* Shown as written: an asterisk here is a character. */
      ONCE(F_VALUE);
      if (!read_text(&c, out->line, sizeof out->line, SG_CARD_VALUE_POINTS)) return 0;
    } else if (is_word(key, key_len, "note")) {
      ONCE(F_NOTE);
      if (!read_text_or_empty(&c, out->more, sizeof out->more, SG_CARD_NOTE_POINTS)) return 0;
    } else if (is_word(key, key_len, "bar")) {
      ONCE(F_BAR);
      if (!take(&c, "null")) {
        if (!read_upto(&c, 100, &n)) return 0;
        out->shape.fill = (uint8_t)n;
        has_bar = 1;
      }
    } else if (is_word(key, key_len, "eyebrow")) {
      ONCE(F_EYEBROW);
      if (!read_text(&c, out->eyebrow, sizeof out->eyebrow, SG_VIEW_EYEBROW_POINTS)) return 0;
    } else if (is_word(key, key_len, "line")) {
      ONCE(F_LINE);
      if (!read_line(&c, out)) return 0;
    } else if (is_word(key, key_len, "more")) {
      ONCE(F_MORE);
      if (!read_text_or_empty(&c, out->more, sizeof out->more, SG_VIEW_MORE_POINTS)) return 0;
    } else if (is_word(key, key_len, "figures")) {
      ONCE(F_FIGURES);
      if (!read_figures(&c, out, 0)) return 0;
    } else if (is_word(key, key_len, "shape")) {
      ONCE(F_SHAPE);
      if (!read_shape(&c, &out->shape, 0)) return 0;
    } else if (is_word(key, key_len, "ttl_s")) {
      ONCE(F_TTL);
      if (!read_uint(&c, ttl_s) || *ttl_s < SG_CARD_TTL_MIN_S || *ttl_s > SG_CARD_TTL_MAX_S) return 0;
    } else return 0;
    more = object_next(&c);
  }
  if (more != 0 || !at_end(&c)) return 0;
  /* The format is told by the fields: one of the two, never both and never neither. */
  if ((seen & F_FIRST) && (seen & F_SECOND)) return 0;
  if (seen & F_FIRST) {
    if ((seen & (F_TITLE | F_VALUE | F_TTL)) != (F_TITLE | F_VALUE | F_TTL)) return 0;
    out->shape.kind = has_bar ? SG_SHAPE_RING : SG_SHAPE_HORIZON;
  } else if ((seen & (F_EYEBROW | F_LINE | F_SHAPE | F_TTL)) != (F_EYEBROW | F_LINE | F_SHAPE | F_TTL)) {
    return 0;
  }
  out->source = SG_VIEW_LOCAL;
  out->tone = SG_TONE_LOCAL;
  return 1;
}

int sg_view_from_card(const char *body, size_t len, const char *id, sg_view *out) {
  uint32_t ttl_s = 0;
  memset(out, 0, sizeof *out);
  if (sg_card_id_ok(id) && sg_view_read_card(body, len, out, &ttl_s)) {
    memcpy(out->id, id, strlen(id));
    if (sg_view_ok(out)) return 0;
  }
  sg_wipe(out, sizeof *out);
  return -1;
}

/* ---- a hub view ---- */

enum { H_ID = 1, H_EYEBROW = 2, H_LINE = 4, H_MORE = 8, H_FIGURES = 16, H_SHAPE = 32, H_TONE = 64 };

int sg_view_read_hub(const char *element, size_t len, sg_view *out) {
  cursor c;
  unsigned seen = 0;
  int more;
  c.p = element;
  c.end = element + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key, *id;
    size_t key_len, id_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "id")) {
      ONCE(H_ID);
      /* Written plainly: an escape is no character of an id. */
      if (!raw_string(&c, &id, &id_len) || id_len > SG_VIEW_ID_MAX) return 0;
      memcpy(out->id, id, id_len);
      if (!sg_hubview_id_ok(out->id)) return 0;
    } else if (is_word(key, key_len, "eyebrow")) {
      ONCE(H_EYEBROW);
      if (!read_text(&c, out->eyebrow, sizeof out->eyebrow, SG_VIEW_EYEBROW_POINTS)) return 0;
    } else if (is_word(key, key_len, "line")) {
      ONCE(H_LINE);
      if (!read_line(&c, out)) return 0;
    } else if (is_word(key, key_len, "more")) {
      ONCE(H_MORE);
      if (!read_text_or_empty(&c, out->more, sizeof out->more, SG_VIEW_MORE_POINTS)) return 0;
    } else if (is_word(key, key_len, "figures")) {
      ONCE(H_FIGURES);
      if (!read_figures(&c, out, 1)) return 0;
    } else if (is_word(key, key_len, "shape")) {
      ONCE(H_SHAPE);
      if (!read_shape(&c, &out->shape, 1)) return 0;
    } else if (is_word(key, key_len, "tone")) {
      ONCE(H_TONE);
      if (!read_tone(&c, &out->tone)) return 0;
    } else if (!skip_value(&c, 1)) {
      /* "source" among them: a hub view is the service's, whatever it says. */
      return 0;
    }
    more = object_next(&c);
  }
  if (more != 0 || !at_end(&c)) return 0;
  if ((seen & (H_ID | H_EYEBROW | H_LINE | H_SHAPE | H_TONE)) != (H_ID | H_EYEBROW | H_LINE | H_SHAPE | H_TONE)) return 0;
  out->source = SG_VIEW_SERVICE;
  return sg_view_ok(out);
}

/* ---- a view checked whole ---- */

static int tone_is_level(int tone) { return tone == SG_TONE_CALM || tone == SG_TONE_ATTENTION || tone == SG_TONE_CRITICAL; }

/* `sphere`: the view is the status view, whose shape it is, and its only one (10.7). */
static int shape_ok(const sg_shape *s, int local, int sphere) {
  unsigned i;
  if (sphere) return (int)s->kind == SG_SHAPE_SPHERE;
  switch ((int)s->kind) {
    case SG_SHAPE_SPHERE: return 0;
    case SG_SHAPE_HORIZON: return 1;
    case SG_SHAPE_RING: return s->fill <= 100;
    case SG_SHAPE_STREAM: return s->fill <= 100 && s->peak <= 100;
    case SG_SHAPE_BODIES:
      if (s->count < 1 || s->count > SG_VIEW_BODIES_MAX) return 0;
      for (i = 0; i < s->count; i++) {
        const sg_shape_body *b = &s->bodies[i];
        if (!text_ok(b->name, sizeof b->name, 1, SG_VIEW_BODY_NAME_POINTS) || b->fill > 100 || b->size < 1 ||
            b->size > SG_VIEW_BODY_SIZE_MAX) return 0;
      }
      return 1;
    case SG_SHAPE_CONSTELLATION:
      if (s->count < SG_VIEW_NODES_MIN || s->count > SG_VIEW_NODES_MAX) return 0;
      for (i = 0; i < s->count; i++) {
        const sg_shape_node *node = &s->nodes[i];
        /* A node's level is the service's to say; a local node has none. */
        if (!text_ok(node->name, sizeof node->name, 1, SG_VIEW_NODE_NAME_POINTS) || node->count > SG_VIEW_NODE_COUNT_MAX ||
            (local ? node->tone != SG_TONE_NONE : !tone_is_level((int)node->tone))) return 0;
      }
      return 1;
    case SG_SHAPE_ROW:
      if (s->count < 1 || s->count > SG_VIEW_STEPS_MAX) return 0;
      for (i = 0; i < s->count; i++) if (s->steps[i] > 1) return 0;
      return 1;
    default:
      return 0;
  }
}

int sg_view_ok(const sg_view *v) {
  int local, status = 0;
  unsigned points, i;
  if (!v || !text_ok(v->id, sizeof v->id, 1, SG_VIEW_ID_MAX)) return 0;
  if ((int)v->source == SG_VIEW_LOCAL) {
    local = 1;
    if (!sg_card_id_ok(v->id) || (int)v->tone != SG_TONE_LOCAL) return 0;
  } else if ((int)v->source == SG_VIEW_SERVICE) {
    local = 0;
    /* The status view may be grey (the level unknown); a hub view always says its level. */
    if (strcmp(v->id, SG_VIEW_STATUS_ID) == 0) {
      status = 1;
      if ((int)v->tone != SG_TONE_NONE && !tone_is_level((int)v->tone)) return 0;
    } else if (!sg_hubview_id_ok(v->id) || !tone_is_level((int)v->tone)) {
      return 0;
    }
  } else {
    return 0;
  }
  if (!text_ok(v->eyebrow, sizeof v->eyebrow, 1, SG_VIEW_EYEBROW_POINTS) ||
      !text_ok(v->line, sizeof v->line, 1, SG_VIEW_LINE_POINTS) ||
      !text_ok(v->more, sizeof v->more, 0, SG_VIEW_MORE_POINTS) || v->figure_count > SG_VIEW_FIGURES_MAX) return 0;
  points = points_of(v->line, strlen(v->line));
  if (v->mark_len == 0) {
    if (v->mark_start != 0) return 0;
  } else {
    size_t from, to;
    int inner = 0;
    if ((unsigned)v->mark_start + v->mark_len > points) return 0;
    from = byte_of(v->line, v->mark_start);
    to = byte_of(v->line, (unsigned)v->mark_start + v->mark_len);
    while (from < to) if (v->line[from++] != ' ') inner = 1;
    if (!inner) return 0;
  }
  for (i = 0; i < v->figure_count; i++) {
    if (!text_ok(v->figures[i].value, sizeof v->figures[i].value, 1, SG_VIEW_FIGURE_VALUE_POINTS) ||
        !text_ok(v->figures[i].label, sizeof v->figures[i].label, 1, SG_VIEW_FIGURE_LABEL_POINTS)) return 0;
  }
  return shape_ok(&v->shape, local, status);
}

sg_tone sg_view_fill_tone(const sg_view *v, unsigned fill) {
  if (!v) return SG_TONE_NONE;
  /* A card cannot take the colours of a level, whatever its numbers say. */
  if (v->source != SG_VIEW_SERVICE) return SG_TONE_LOCAL;
  /* The sender knows what its number means: one it calls calm is no alarm, however full. */
  if (v->tone == SG_TONE_CALM) return SG_TONE_CALM;
  if (fill >= SG_VIEW_FILL_CRITICAL) return SG_TONE_CRITICAL;
  if (fill >= SG_VIEW_FILL_ATTENTION) return SG_TONE_ATTENTION;
  return v->tone;
}
