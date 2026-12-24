/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "card_views.h"
#include "t.h"

#define N_VECTORS (sizeof SG_CARD_VIEW_VECTORS / sizeof SG_CARD_VIEW_VECTORS[0])

static int all_zero(const void *p, size_t len) {
  const unsigned char *b = (const unsigned char *)p;
  size_t i;
  for (i = 0; i < len; i++) if (b[i]) return 0;
  return 1;
}

static int view_of(const char *body, sg_view *out) { return sg_view_from_card(body, strlen(body), "x", out); }
static int card_of(const char *body, sg_card *out) { return sg_card_parse(body, strlen(body), out); }

static sg_shape_kind kind_of(const char *name) {
  if (strcmp(name, "bodies") == 0) return SG_SHAPE_BODIES;
  if (strcmp(name, "stream") == 0) return SG_SHAPE_STREAM;
  if (strcmp(name, "ring") == 0) return SG_SHAPE_RING;
  if (strcmp(name, "constellation") == 0) return SG_SHAPE_CONSTELLATION;
  if (strcmp(name, "horizon") == 0) return SG_SHAPE_HORIZON;
  if (strcmp(name, "row") == 0) return SG_SHAPE_ROW;
  return SG_SHAPE_SPHERE;
}

/* Every field of the view a vector says its body becomes. A card read with sg_card_parse has no id yet, and is not
 * a whole view until it is put under one. */
static void check_view(const sg_card_view_vector *w, const sg_view *v, const char *id) {
  unsigned i;
  CHECK_STR(v->id, id);
  CHECK_INT(v->source, SG_VIEW_LOCAL);
  CHECK_INT(v->tone, SG_TONE_LOCAL);
  CHECK_STR(v->eyebrow, w->eyebrow);
  CHECK_STR(v->line, w->line);
  CHECK_INT(v->mark_start, w->mark_start);
  CHECK_INT(v->mark_len, w->mark_len);
  CHECK_STR(v->more, w->more);
  CHECK_INT(v->figure_count, w->figure_count);
  for (i = 0; i < w->figure_count && i < SG_VIEW_FIGURES_MAX; i++) {
    CHECK_STR(v->figures[i].value, w->figure_value[i]);
    CHECK_STR(v->figures[i].label, w->figure_label[i]);
  }
  CHECK_INT(v->shape.kind, kind_of(w->kind));
  CHECK_INT(v->shape.count, w->item_count);
  if (w->fill >= 0) CHECK_INT(v->shape.fill, w->fill);
  if (w->peak >= 0) CHECK_INT(v->shape.peak, w->peak);
  for (i = 0; i < w->item_count; i++) {
    switch (v->shape.kind) {
      case SG_SHAPE_BODIES:
        CHECK_STR(v->shape.bodies[i].name, w->item_name[i]);
        CHECK_INT(v->shape.bodies[i].fill, w->item_a[i]);
        CHECK_INT(v->shape.bodies[i].size, w->item_b[i]);
        break;
      case SG_SHAPE_CONSTELLATION:
        CHECK_STR(v->shape.nodes[i].name, w->item_name[i]);
        CHECK_INT(v->shape.nodes[i].count, w->item_a[i]);
        CHECK_INT(v->shape.nodes[i].tone, SG_TONE_NONE);
        break;
      default:
        CHECK_INT(v->shape.steps[i], w->item_a[i]);
        break;
    }
  }
  CHECK_INT(sg_view_ok(v), id[0] != 0);
}

static void test_vectors(void) {
  size_t i;
  CHECK_INT(N_VECTORS, 35);
  for (i = 0; i < N_VECTORS; i++) {
    const sg_card_view_vector *w = &SG_CARD_VIEW_VECTORS[i];
    sg_view v;
    sg_card c;
    int failed_before = t_failed, got;
    memset(&v, 0x55, sizeof v);
    got = sg_view_from_card(w->body, w->body_len, "x", &v);
    CHECK_INT(got, w->accept ? 0 : -1);
    /* A card program and a display check a card with sg_card_parse: it says what the view says. */
    memset(&c, 0x55, sizeof c);
    CHECK_INT(sg_card_parse(w->body, w->body_len, &c), w->accept ? 0 : -1);
    if (w->accept) {
      check_view(w, &v, "x");
      check_view(w, &c.view, "");
      CHECK_INT(c.ttl_s, w->ttl_s);
    } else {
      CHECK(all_zero(&v, sizeof v));
      CHECK(all_zero(&c, sizeof c));
    }
    if (t_failed != failed_before) printf("  in vector \"%s\"\n", w->name);
  }
}

/* A card of the first format keeps the names its readers know, and is a view as well. */
static void test_old_card_maps(void) {
  sg_card c;
  CHECK_INT(card_of("{\"title\":\"Quota\",\"value\":\"62%\",\"note\":\"resets 14:00\",\"bar\":62,\"ttl_s\":900}", &c), 0);
  CHECK_STR(c.title, "Quota");
  CHECK_STR(c.value, "62%");
  CHECK_STR(c.note, "resets 14:00");
  CHECK_INT(c.bar, 62);
  CHECK_STR(c.view.eyebrow, "Quota");
  CHECK_STR(c.view.line, "62%");
  CHECK_STR(c.view.more, "resets 14:00");
  CHECK_INT(c.view.shape.kind, SG_SHAPE_RING);
  CHECK_INT(c.view.shape.fill, 62);
  CHECK_INT(c.view.figure_count, 0);
  CHECK_INT(c.view.mark_len, 0);
  /* bar 0 is a ring that is empty, not a horizon. */
  CHECK_INT(card_of("{\"title\":\"T\",\"value\":\"V\",\"bar\":0,\"ttl_s\":60}", &c), 0);
  CHECK_INT(c.view.shape.kind, SG_SHAPE_RING);
  CHECK_INT(c.view.shape.fill, 0);
  CHECK_INT(c.bar, 0);
  /* A value is shown as written: its asterisks mark nothing. */
  CHECK_INT(card_of("{\"title\":\"T\",\"value\":\"*a*\",\"ttl_s\":60}", &c), 0);
  CHECK_STR(c.view.line, "*a*");
  CHECK_INT(c.view.mark_len, 0);
  CHECK_INT(c.view.shape.kind, SG_SHAPE_HORIZON);
  CHECK_INT(c.bar, -1);
  /* The second format, read in the first format's names: the line without its marks, a ring's fill as the bar. */
  CHECK_INT(card_of("{\"eyebrow\":\"Quota\",\"line\":\"*62%* used\",\"more\":\"Resets on Monday.\",\"shape\":{\"fill\":62,\"kind\":\"ring\"},\"ttl_s\":3600}", &c), 0);
  CHECK_STR(c.title, "Quota");
  CHECK_STR(c.value, "62% used");
  CHECK_STR(c.note, "Resets on Monday.");
  CHECK_INT(c.bar, 62);
  CHECK_INT(c.ttl_s, 3600);
  /* A shape with no single amount has no bar. */
  CHECK_INT(card_of("{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"stream\",\"fill\":5,\"peak\":9},\"ttl_s\":60}", &c), 0);
  CHECK_INT(c.bar, -1);
  /* A line of 48 letters fits where the first format's value of 24 did. */
  CHECK_INT(card_of("{\"eyebrow\":\"T\",\"line\":\"\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e"
                          "\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e"
                          "\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e"
                          "\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\","
                          "\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}", &c), 0);
  CHECK_INT(strlen(c.value), 96);
  CHECK_STR(c.value, c.view.line);
  /* The table takes a card of the second format, and the view carries the id it is put under. */
  {
    sg_cards t;
    sg_cards_init(&t);
    CHECK_INT(sg_cards_set(&t, "quota", &c, 0), SG_CARDS_OK);
    CHECK_STR(t.cards[0].view.id, "quota");
    CHECK(sg_view_ok(&t.cards[0].view));
    /* Not under the status view's id. */
    CHECK_INT(sg_cards_set(&t, "status", &c, 0), SG_CARDS_BAD);
    /* Nor a card whose view is not one. */
    c.view.shape.kind = SG_SHAPE_SPHERE;
    CHECK_INT(sg_cards_set(&t, "other", &c, 0), SG_CARDS_BAD);
    CHECK_INT(t.count, 1);
  }
}

static void test_status_id_refused(void) {
  sg_view v;
  const char *body = "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}";
  CHECK(!sg_card_id_ok("status"));
  CHECK(sg_card_id_ok("status-1"));
  CHECK(sg_card_id_ok("statu"));
  memset(&v, 0x55, sizeof v);
  CHECK_INT(sg_view_from_card(body, strlen(body), "status", &v), -1);
  CHECK(all_zero(&v, sizeof v));
  CHECK_INT(sg_view_from_card(body, strlen(body), "Bad Id", &v), -1);
  CHECK_INT(sg_view_from_card(body, strlen(body), NULL, &v), -1);
  CHECK_INT(sg_view_from_card(NULL, 10, "x", &v), -1);
  CHECK_INT(sg_view_from_card(body, strlen(body), "ok-1", &v), 0);
  CHECK_STR(v.id, "ok-1");
  /* The hub service's prefix is refused the same way. */
  memset(&v, 0x55, sizeof v);
  CHECK_INT(sg_view_from_card(body, strlen(body), "hub-x", &v), -1);
  CHECK(all_zero(&v, sizeof v));
  memset(&v, 0x55, sizeof v);
  CHECK_INT(sg_view_from_card(body, strlen(body), "hub-", &v), -1);
  CHECK(all_zero(&v, sizeof v));
  CHECK_INT(sg_view_from_card(body, strlen(body), "hubx", &v), 0);
  {
    sg_cards t;
    sg_card c;
    sg_cards_init(&t);
    CHECK_INT(sg_card_parse(body, strlen(body), &c), 0);
    CHECK_INT(sg_cards_set(&t, "status", &c, 0), SG_CARDS_BAD);
    CHECK_INT(sg_cards_set(&t, "hub-x", &c, 0), SG_CARDS_BAD);
    CHECK_INT(sg_cards_set_left(&t, "hub-x", &c, 0, 60), SG_CARDS_BAD);
    CHECK_INT(t.count, 0);
  }
}

static void test_both_formats_refused(void) {
  static const char *const bad[] = {
    "{\"title\":\"T\",\"value\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"note\":\"n\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"bar\":null,\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"figures\":[],\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"more\":\"\",\"ttl_s\":60}",
    "{\"ttl_s\":60}",
    "{}",
    /* Each format still needs its own required fields. */
    "{\"title\":\"T\",\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"}}",
    "{\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
  };
  size_t i;
  sg_view v;
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    memset(&v, 0x55, sizeof v);
    CHECK_INT(view_of(bad[i], &v), -1);
    CHECK(all_zero(&v, sizeof v));
  }
}

static void test_card_cannot_claim_tone(void) {
  static const char *const bad[] = {
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"critical\",\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\",\"tone\":\"calm\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\",\"fill\":1,\"source\":\"service\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"value\":\"1\",\"label\":\"a\",\"tone\":\"calm\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1},{\"name\":\"b\",\"count\":1,\"tone\":\"calm\"}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"fill\":1,\"size\":1,\"tone\":\"critical\"}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"source\":\"local\",\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"source\":\"local\",\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"tone\":\"calm\",\"ttl_s\":60}",
    /* A sphere is the status's own shape. */
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"sphere\"},\"ttl_s\":60}",
  };
  size_t i;
  sg_view v;
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK_INT(view_of(bad[i], &v), -1);
  /* Whatever a card says, its view is local and its tone is the local one. */
  CHECK_INT(view_of("{\"eyebrow\":\"Critical\",\"line\":\"*critical*\",\"shape\":{\"kind\":\"ring\",\"fill\":100},\"ttl_s\":60}", &v), 0);
  CHECK_INT(v.source, SG_VIEW_LOCAL);
  CHECK_INT(v.tone, SG_TONE_LOCAL);
  CHECK_INT(sg_view_fill_tone(&v, v.shape.fill), SG_TONE_LOCAL);
  /* A local view that says it has a level, or a node with one, is not a view. */
  v.tone = SG_TONE_CRITICAL;
  CHECK(!sg_view_ok(&v));
  v.tone = SG_TONE_LOCAL;
  CHECK(sg_view_ok(&v));
  v.shape.kind = SG_SHAPE_SPHERE;
  CHECK(!sg_view_ok(&v));
  CHECK_INT(view_of("{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1},{\"name\":\"b\",\"count\":2}]},\"ttl_s\":60}", &v), 0);
  CHECK(sg_view_ok(&v));
  v.shape.nodes[1].tone = SG_TONE_ATTENTION;
  CHECK(!sg_view_ok(&v));
}

/* The vector's body: every part at its upper bound in Turkish letters, 1027 bytes. Each part alone is allowed; the
 * body is not, and nothing of it is kept or shortened. */
static void test_turkish_card_at_every_limit_is_refused_whole(void) {
  size_t i;
  int found = 0;
  for (i = 0; i < N_VECTORS; i++) {
    const sg_card_view_vector *w = &SG_CARD_VIEW_VECTORS[i];
    sg_view v;
    sg_card c;
    if (strncmp(w->name, "Turkish card at every limit", 27) != 0) continue;
    found = 1;
    CHECK(w->body_len > SG_CARD_BODY_MAX);
    memset(&v, 0x55, sizeof v);
    CHECK_INT(sg_view_from_card(w->body, w->body_len, "x", &v), -1);
    CHECK(all_zero(&v, sizeof v));
    memset(&c, 0x55, sizeof c);
    CHECK_INT(sg_card_parse(w->body, w->body_len, &c), -1);
    CHECK(all_zero(&c, sizeof c));
  }
  CHECK(found);
}

/* A hub view with a ring; the status view is its own case below. */
static void service_view(sg_view *v, sg_tone tone, unsigned fill) {
  memset(v, 0, sizeof *v);
  memcpy(v->id, "hub-a", 6);
  v->source = SG_VIEW_SERVICE;
  v->tone = tone;
  memcpy(v->eyebrow, "Status", 7);
  memcpy(v->line, "All is well", 12);
  v->shape.kind = SG_SHAPE_RING;
  v->shape.fill = (uint8_t)fill;
}

static void test_local_fill_95_is_local_tone(void) {
  sg_view v;
  CHECK_INT(view_of("{\"eyebrow\":\"Disk\",\"line\":\"Nearly full\",\"shape\":{\"kind\":\"ring\",\"fill\":95},\"ttl_s\":60}", &v), 0);
  CHECK_INT(sg_view_fill_tone(&v, 95), SG_TONE_LOCAL);
  CHECK_INT(sg_view_fill_tone(&v, 100), SG_TONE_LOCAL);
  CHECK_INT(sg_view_fill_tone(&v, 0), SG_TONE_LOCAL);
  CHECK_INT(sg_view_fill_tone(NULL, 95), SG_TONE_NONE);
}

static void test_service_fill_thresholds_75_90(void) {
  sg_view v;
  service_view(&v, SG_TONE_ATTENTION, 0);
  CHECK(sg_view_ok(&v));
  /* Below 75 the filled part is in the view's own tone. */
  CHECK_INT(sg_view_fill_tone(&v, 0), SG_TONE_ATTENTION);
  CHECK_INT(sg_view_fill_tone(&v, 74), SG_TONE_ATTENTION);
  CHECK_INT(sg_view_fill_tone(&v, 75), SG_TONE_ATTENTION);
  CHECK_INT(sg_view_fill_tone(&v, 89), SG_TONE_ATTENTION);
  CHECK_INT(sg_view_fill_tone(&v, 90), SG_TONE_CRITICAL);
  CHECK_INT(sg_view_fill_tone(&v, 100), SG_TONE_CRITICAL);
  CHECK_INT(sg_view_fill_tone(&v, 250), SG_TONE_CRITICAL);
  /* The thresholds are the same in every view that is not calm. */
  service_view(&v, SG_TONE_CRITICAL, 0);
  CHECK_INT(sg_view_fill_tone(&v, 10), SG_TONE_CRITICAL);
  CHECK_INT(sg_view_fill_tone(&v, 74), SG_TONE_CRITICAL);
  CHECK_INT(sg_view_fill_tone(&v, 75), SG_TONE_ATTENTION);
  CHECK_INT(sg_view_fill_tone(&v, 80), SG_TONE_ATTENTION);
  /* A view the hub service calls calm shows no alarm, however full: its number is not one to act on. */
  service_view(&v, SG_TONE_CALM, 0);
  CHECK(sg_view_ok(&v));
  CHECK_INT(sg_view_fill_tone(&v, 0), SG_TONE_CALM);
  CHECK_INT(sg_view_fill_tone(&v, 74), SG_TONE_CALM);
  CHECK_INT(sg_view_fill_tone(&v, 75), SG_TONE_CALM);
  CHECK_INT(sg_view_fill_tone(&v, 90), SG_TONE_CALM);
  CHECK_INT(sg_view_fill_tone(&v, 100), SG_TONE_CALM);
  service_view(&v, SG_TONE_NONE, 0);
  CHECK(!sg_view_ok(&v)); /* a hub view always says its level */
  CHECK_INT(sg_view_fill_tone(&v, 50), SG_TONE_NONE);
  CHECK_INT(sg_view_fill_tone(&v, 90), SG_TONE_CRITICAL);
  /* The status view: id `status`, the sphere and only the sphere (10.7), grey while the level is unknown. */
  service_view(&v, SG_TONE_NONE, 0);
  memcpy(v.id, "status", 7);
  CHECK(!sg_view_ok(&v)); /* a ring */
  v.shape.kind = SG_SHAPE_HORIZON;
  CHECK(!sg_view_ok(&v));
  v.shape.kind = SG_SHAPE_SPHERE;
  CHECK(sg_view_ok(&v));
  v.tone = SG_TONE_CALM;
  CHECK(sg_view_ok(&v));
  /* A service view has a level's tone, never the local one; the sphere is the status's, and its nodes' tones are its
   * own. */
  service_view(&v, SG_TONE_LOCAL, 0);
  CHECK(!sg_view_ok(&v));
  service_view(&v, SG_TONE_CALM, 0);
  v.shape.kind = SG_SHAPE_SPHERE;
  CHECK(!sg_view_ok(&v));
  v.shape.kind = SG_SHAPE_CONSTELLATION;
  v.shape.count = 2;
  memcpy(v.shape.nodes[0].name, "a", 2);
  memcpy(v.shape.nodes[1].name, "b", 2);
  v.shape.nodes[0].tone = SG_TONE_CALM;
  v.shape.nodes[1].tone = SG_TONE_CRITICAL;
  CHECK(sg_view_ok(&v));
  v.shape.nodes[1].tone = SG_TONE_NONE;
  CHECK(!sg_view_ok(&v));
  /* A view checked as a whole: a part out of its range is no view. */
  service_view(&v, SG_TONE_CALM, 101);
  CHECK(!sg_view_ok(&v));
  service_view(&v, SG_TONE_CALM, 0);
  v.eyebrow[0] = 0;
  CHECK(!sg_view_ok(&v));
  service_view(&v, SG_TONE_CALM, 0);
  v.mark_start = 4;
  v.mark_len = 8; /* past the line's 11 letters */
  CHECK(!sg_view_ok(&v));
  v.mark_len = 7;
  CHECK(sg_view_ok(&v));
  v.mark_start = 3;
  v.mark_len = 1; /* a space alone */
  CHECK(!sg_view_ok(&v));
  CHECK(!sg_view_ok(NULL));
}

static void test_mark_must_be_one_pair(void) {
  static const char *const bad[] = {
    "*ok", "ok*", "*a* and *b*", "**", "ok **", "* *", "a *   * b", "***", "*a**", "a*b*c*",
  };
  static const struct { const char *line, *shown; unsigned start, len; } good[] = {
    {"*Done*", "Done", 0, 4},
    {"ok", "ok", 0, 0},
    {"a *b* c", "a b c", 2, 1},
    {"* b *", " b ", 0, 3},
    {"x*\xc3\xa7\xc4\x9f*", "x\xc3\xa7\xc4\x9f", 1, 2},
  };
  char body[256];
  size_t i;
  sg_view v;
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    snprintf(body, sizeof body, "{\"eyebrow\":\"T\",\"line\":\"%s\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}", bad[i]);
    CHECK_INT(view_of(body, &v), -1);
  }
  for (i = 0; i < sizeof good / sizeof good[0]; i++) {
    snprintf(body, sizeof body, "{\"eyebrow\":\"T\",\"line\":\"%s\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}", good[i].line);
    CHECK_INT(view_of(body, &v), 0);
    CHECK_STR(v.line, good[i].shown);
    CHECK_INT(v.mark_start, good[i].start);
    CHECK_INT(v.mark_len, good[i].len);
  }
  /* The marks are not counted in the line's 48 letters: 48 letters and a pair fit, 49 do not. */
  snprintf(body, sizeof body, "{\"eyebrow\":\"T\",\"line\":\"*%s*\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
           "123456789012345678901234567890123456789012345678");
  CHECK_INT(view_of(body, &v), 0);
  CHECK_INT(v.mark_len, 48);
  snprintf(body, sizeof body, "{\"eyebrow\":\"T\",\"line\":\"*%s*\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
           "1234567890123456789012345678901234567890123456789");
  CHECK_INT(view_of(body, &v), -1);
}

/* A line with no marks may not pass its 48 letters on the way to being counted: 49 and 50 letters of four bytes
 * each are refused, and are never copied past the end of the line. */
static void test_long_line_of_wide_letters(void) {
  char body[512];
  unsigned count, i;
  sg_view v;
  for (count = 47; count <= 50; count++) {
    size_t n = (size_t)snprintf(body, sizeof body, "{\"eyebrow\":\"T\",\"line\":\"");
    for (i = 0; i < count; i++) n += (size_t)snprintf(body + n, sizeof body - n, "\xf0\x9f\x98\x80");
    snprintf(body + n, sizeof body - n, "\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}");
    memset(&v, 0x55, sizeof v);
    CHECK_INT(view_of(body, &v), count <= 48 ? 0 : -1);
    if (count <= 48) CHECK_INT(strlen(v.line), count * 4);
    else CHECK(all_zero(&v, sizeof v));
  }
}

/* What the vectors leave to other tests: the order of keys, spaces, and the bounds of every part. */
static void test_shapes_and_bounds(void) {
  static const char *const good[] = {
    " { \"ttl_s\" : 60 , \"shape\" : { \"fill\" : 100 , \"kind\" : \"ring\" } , \"line\" : \"V\" , \"eyebrow\" : \"T\" } ",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"size\":3,\"fill\":0,\"name\":\"1234567890123456\"}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[{\"ok\":false}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"label\":\"123456789012\",\"value\":\"12345678\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":86400}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"123456789012\",\"count\":999},{\"count\":0,\"name\":\"b\"}]},\"ttl_s\":60}",
  };
  static const char *const bad[] = {
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"fill\":1,\"size\":0}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"fill\":1,\"size\":4}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"fill\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"12345678901234567\",\"fill\":1,\"size\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"\",\"fill\":1,\"size\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"name\":\"b\",\"fill\":1,\"size\":1}]},\"ttl_s\":60}",
    ("{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"a\",\"fill\":1,\"size\":1},{\"name\":\"a\",\"fill\":1,\"size\":1},"
    "{\"name\":\"a\",\"fill\":1,\"size\":1},{\"name\":\"a\",\"fill\":1,\"size\":1},{\"name\":\"a\",\"fill\":1,\"size\":1},{\"name\":\"a\",\"fill\":1,\"size\":1},"
    "{\"name\":\"a\",\"fill\":1,\"size\":1}]},\"ttl_s\":60}"),
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"stream\",\"fill\":1},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"stream\",\"fill\":1,\"peak\":101},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\",\"fill\":-1},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\",\"fill\":1.0},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\",\"fill\":01},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"ring\",\"fill\":1,\"fill\":1},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\",\"fill\":1},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\",\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"fill\":1},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":null,\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":\"horizon\",\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"Horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"hor\\u0069zon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[{\"ok\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[true]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[{}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"row\",\"steps\":[{\"ok\":true},]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1000},{\"name\":\"b\",\"count\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"1234567890123\",\"count\":1},{\"name\":\"b\",\"count\":1}]},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"value\":\"123456789\",\"label\":\"a\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"value\":\"1\",\"label\":\"1234567890123\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"value\":\"\",\"label\":\"a\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":[{\"value\":\"1\"}],\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":null,\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"figures\":{},\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    ("{\"eyebrow\":\"T\",\"line\":\"V\",\"more\":\"1234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567\","
     "\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}"),
    "{\"eyebrow\":\"\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\\n\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":59}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60} x",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60,\"extra\":1}",
    "{\"eyebrow\":\"T\",\"line\":\"V\",\"sh\\u0061pe\":{\"kind\":\"horizon\"},\"ttl_s\":60}",
  };
  size_t i;
  sg_view v;
  for (i = 0; i < sizeof good / sizeof good[0]; i++) {
    CHECK_INT(view_of(good[i], &v), 0);
  }
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    memset(&v, 0x55, sizeof v);
    CHECK_INT(view_of(bad[i], &v), -1);
    CHECK(all_zero(&v, sizeof v));
  }
  /* A more of exactly 96 letters is allowed. */
  CHECK_INT(view_of("{\"eyebrow\":\"T\",\"line\":\"V\",\"more\":\"123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456\","
                    "\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":60}", &v), 0);
  CHECK_INT(strlen(v.more), 96);
}

void test_view(void) {
  test_vectors();
  test_old_card_maps();
  test_status_id_refused();
  test_both_formats_refused();
  test_card_cannot_claim_tone();
  test_turkish_card_at_every_limit_is_refused_whole();
  test_local_fill_95_is_local_tone();
  test_service_fill_thresholds_75_90();
  test_mark_must_be_one_pair();
  test_shapes_and_bounds();
  test_long_line_of_wide_letters();
}
