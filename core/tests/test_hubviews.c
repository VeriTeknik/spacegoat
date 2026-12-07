/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdlib.h>

#include "sg/core.h"
#include "hub_views.h"
#include "t.h"

#define N_VALID (sizeof SG_HUB_VIEWS_VALID / sizeof SG_HUB_VIEWS_VALID[0])
#define N_REFUSED (sizeof SG_HUB_VIEWS_REFUSED / sizeof SG_HUB_VIEWS_REFUSED[0])
#define N_VIEW_REFUSED (sizeof SG_HUB_VIEW_REFUSED / sizeof SG_HUB_VIEW_REFUSED[0])

/* The top of a version 1 body; views follow it, then "]}". */
#define HEAD "{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":["
#define HEAD2 "{\"v\":2,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":["
/* Two views that are held, to stand around one that is not. */
#define BEFORE "{\"id\":\"hub-before\",\"eyebrow\":\"Before\",\"line\":\"First\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}"
#define AFTER "{\"id\":\"hub-after\",\"eyebrow\":\"After\",\"line\":\"Last\",\"shape\":{\"kind\":\"ring\",\"fill\":5},\"tone\":\"critical\"}"
/* A letter of four bytes: U+1F600. */
#define FOUR "\xf0\x9f\x98\x80"

static sg_hubviews out;
static char body[8192];

static sg_hubviews_result parse(const char *text) { return sg_hubviews_parse(text, strlen(text), &out); }

static int all_zero(const void *p, size_t len) {
  const unsigned char *b = (const unsigned char *)p;
  size_t i;
  for (i = 0; i < len; i++) if (b[i]) return 0;
  return 1;
}

static sg_tone tone_of(const char *name) {
  if (strcmp(name, "calm") == 0) return SG_TONE_CALM;
  if (strcmp(name, "attention") == 0) return SG_TONE_ATTENTION;
  if (strcmp(name, "critical") == 0) return SG_TONE_CRITICAL;
  return SG_TONE_NONE;
}

static sg_shape_kind kind_of(const char *name) {
  if (strcmp(name, "bodies") == 0) return SG_SHAPE_BODIES;
  if (strcmp(name, "stream") == 0) return SG_SHAPE_STREAM;
  if (strcmp(name, "ring") == 0) return SG_SHAPE_RING;
  if (strcmp(name, "constellation") == 0) return SG_SHAPE_CONSTELLATION;
  if (strcmp(name, "horizon") == 0) return SG_SHAPE_HORIZON;
  if (strcmp(name, "row") == 0) return SG_SHAPE_ROW;
  return SG_SHAPE_SPHERE;
}

/* `n` times `unit`, written into `dst`. */
static char *rep(char *dst, const char *unit, unsigned n) {
  dst[0] = 0;
  while (n--) strcat(dst, unit);
  return dst;
}

/* A body of HEAD, the views given, and the end. */
static const char *views_body(const char *head, const char *views) {
  body[0] = 0;
  strcat(body, head);
  strcat(body, views);
  strcat(body, "]}");
  return body;
}

static void check_view(const sg_hub_view_want *w, const sg_view *v) {
  unsigned i;
  CHECK_STR(v->id, w->id);
  CHECK_INT(v->source, SG_VIEW_SERVICE);
  CHECK_INT(v->tone, tone_of(w->tone));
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
        CHECK_INT(v->shape.nodes[i].tone, tone_of(w->item_tone[i]));
        break;
      default:
        CHECK_INT(v->shape.steps[i], w->item_a[i]);
        break;
    }
  }
  CHECK(sg_view_ok(v));
}

static void test_valid(void) {
  size_t i, k;
  CHECK_INT(N_VALID, 18);
  for (i = 0; i < N_VALID; i++) {
    const sg_hub_views_valid *w = &SG_HUB_VIEWS_VALID[i];
    const char *rev = strstr(w->body, "\"revision\":\"");
    int failed_before = t_failed;
    memset(&out, 0x5a, sizeof out);
    CHECK_INT(sg_hubviews_parse(w->body, w->body_len, &out), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, w->view_count);
    CHECK_INT(out.next_poll_s, w->next_poll_s);
    CHECK(rev != NULL && strlen(out.revision) == 16 && memcmp(out.revision, rev + 12, 16) == 0);
    for (k = 0; k < w->view_count && k < SG_HUBVIEWS_MAX; k++) check_view(&w->views[k], &out.view[k]);
    /* Nothing is left behind the views that are held. */
    for (k = w->view_count; k < SG_HUBVIEWS_MAX; k++) CHECK(all_zero(&out.view[k], sizeof out.view[k]));
    if (t_failed != failed_before) printf("  in vector \"%s\"\n", w->name);
  }
}

/* A body refused whole leaves what the caller holds exactly as it was. */
static void test_refused(void) {
  size_t i;
  static sg_hubviews before;
  CHECK_INT(N_REFUSED, 17);
  for (i = 0; i < N_REFUSED; i++) {
    const sg_hub_views_refused *w = &SG_HUB_VIEWS_REFUSED[i];
    int failed_before = t_failed;
    memset(&out, 0x5a, sizeof out);
    out.n = 2;
    memcpy(&before, &out, sizeof out);
    CHECK_INT(sg_hubviews_parse(w->body, w->body_len, &out), w->newer ? SG_HUBVIEWS_NEWER : SG_HUBVIEWS_BAD);
    CHECK(memcmp(&before, &out, sizeof out) == 0);
    if (t_failed != failed_before) printf("  in vector \"%s\"\n", w->name);
  }
}

/* Each view of the list is left out between two that are held, which keep their order; alone it leaves none. */
static void test_view_refused(void) {
  size_t i;
  char views[4096];
  CHECK_INT(N_VIEW_REFUSED, 27);
  for (i = 0; i < N_VIEW_REFUSED; i++) {
    const sg_hub_view_refused *w = &SG_HUB_VIEW_REFUSED[i];
    int failed_before = t_failed;
    CHECK(w->view_len + sizeof BEFORE + sizeof AFTER + 4 < sizeof views);
    views[0] = 0;
    strcat(views, BEFORE ",");
    strncat(views, w->view, w->view_len);
    strcat(views, "," AFTER);
    memset(&out, 0x5a, sizeof out);
    CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, 2);
    CHECK_STR(out.view[0].id, "hub-before");
    CHECK_STR(out.view[1].id, "hub-after");
    CHECK_INT(out.view[1].tone, SG_TONE_CRITICAL);
    CHECK(all_zero(&out.view[2], sizeof out.view[2]));
    views[0] = 0;
    strncat(views, w->view, w->view_len);
    CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, 0);
    CHECK(all_zero(out.view, sizeof out.view));
    if (t_failed != failed_before) printf("  in vector \"%s\"\n", w->name);
  }
}

/* Every text at its bound in letters of four bytes, the line's marks at both ends: each is held whole, and the
 * parts after it in the view are what was sent (a copy that ran past its buffer would have written over them). */
static void test_bounds_four_byte_letters(void) {
  static char views[4096], eyebrow[200], line[260], more[400], value[40], label[60], name[80], node[60];
  char figures[600], bodies[1200], nodes[800];
  unsigned i;
  int n;
  rep(eyebrow, FOUR, SG_VIEW_EYEBROW_POINTS);
  line[0] = 0;
  strcat(line, "*");
  strcat(rep(line + 1, FOUR, SG_VIEW_LINE_POINTS), "*");
  rep(more, FOUR, SG_VIEW_MORE_POINTS);
  rep(value, FOUR, SG_VIEW_FIGURE_VALUE_POINTS);
  rep(label, FOUR, SG_VIEW_FIGURE_LABEL_POINTS);
  rep(name, FOUR, SG_VIEW_BODY_NAME_POINTS);
  rep(node, FOUR, SG_VIEW_NODE_NAME_POINTS);
  figures[0] = 0;
  for (i = 0; i < SG_VIEW_FIGURES_MAX; i++) {
    if (i) strcat(figures, ",");
    strcat(figures, "{\"value\":\"");
    strcat(figures, value);
    strcat(figures, "\",\"label\":\"");
    strcat(figures, label);
    strcat(figures, "\"}");
  }
  bodies[0] = 0;
  for (i = 0; i < SG_VIEW_BODIES_MAX; i++) {
    if (i) strcat(bodies, ",");
    strcat(bodies, "{\"name\":\"");
    strcat(bodies, name);
    strcat(bodies, "\",\"fill\":100,\"size\":3}");
  }
  nodes[0] = 0;
  for (i = 0; i < SG_VIEW_NODES_MAX; i++) {
    if (i) strcat(nodes, ",");
    strcat(nodes, "{\"name\":\"");
    strcat(nodes, node);
    strcat(nodes, "\",\"count\":999,\"tone\":\"attention\"}");
  }
  /* The return value is checked (not only for GCC's -Wformat-truncation): a body cut short here would test nothing. */
  n = snprintf(views, sizeof views,
           "{\"id\":\"hub-a\",\"eyebrow\":\"%s\",\"line\":\"%s\",\"more\":\"%s\",\"figures\":[%s],"
           "\"shape\":{\"kind\":\"bodies\",\"bodies\":[%s]},\"tone\":\"critical\"},"
           "{\"id\":\"hub-b\",\"eyebrow\":\"%s\",\"line\":\"%s\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[%s]},\"tone\":\"calm\"}",
           eyebrow, line, more, figures, bodies, eyebrow, line, nodes);
  CHECK(n > 0 && (size_t)n < sizeof views);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK(strlen(body) <= SG_HUBVIEWS_BODY_MAX);
  CHECK_INT(out.n, 2);
  for (i = 0; i < 2; i++) {
    const sg_view *v = &out.view[i];
    CHECK_STR(v->eyebrow, eyebrow);
    CHECK_INT(strlen(v->eyebrow), SG_VIEW_EYEBROW_POINTS * 4);
    CHECK_INT(strlen(v->line), SG_VIEW_LINE_POINTS * 4);
    CHECK_INT(strncmp(v->line, line + 1, SG_VIEW_LINE_POINTS * 4), 0);
    CHECK_INT(v->mark_start, 0);
    CHECK_INT(v->mark_len, SG_VIEW_LINE_POINTS);
    CHECK(sg_view_ok(v));
  }
  CHECK_STR(out.view[0].more, more);
  CHECK_INT(strlen(out.view[0].more), SG_VIEW_MORE_POINTS * 4);
  CHECK_INT(out.view[0].figure_count, 3);
  for (i = 0; i < 3; i++) {
    CHECK_STR(out.view[0].figures[i].value, value);
    CHECK_STR(out.view[0].figures[i].label, label);
  }
  CHECK_INT(out.view[0].shape.count, SG_VIEW_BODIES_MAX);
  for (i = 0; i < SG_VIEW_BODIES_MAX; i++) {
    CHECK_STR(out.view[0].shape.bodies[i].name, name);
    CHECK_INT(out.view[0].shape.bodies[i].fill, 100);
    CHECK_INT(out.view[0].shape.bodies[i].size, 3);
  }
  CHECK_INT(out.view[0].tone, SG_TONE_CRITICAL);
  CHECK_STR(out.view[1].more, "");
  CHECK_INT(out.view[1].figure_count, 0);
  CHECK_INT(out.view[1].shape.count, SG_VIEW_NODES_MAX);
  for (i = 0; i < SG_VIEW_NODES_MAX; i++) {
    CHECK_STR(out.view[1].shape.nodes[i].name, node);
    CHECK_INT(out.view[1].shape.nodes[i].count, 999);
    CHECK_INT(out.view[1].shape.nodes[i].tone, SG_TONE_ATTENTION);
  }
  CHECK_INT(out.view[1].tone, SG_TONE_CALM);
}

/* The line: the marks are counted in no bound, wherever they stand, and nothing more than the bound is held. */
static void test_line_bounds(void) {
  static char views[2048], line[400], half[400];
  static const struct { unsigned before, inside, after; int marks, held; } cases[] = {
    {0, 48, 0, 1, 1},  /* marks at both ends */
    {47, 1, 0, 1, 1},  /* the last letter */
    {0, 1, 47, 1, 1},  /* the first letter */
    {20, 8, 20, 1, 1}, /* within */
    {0, 49, 0, 1, 0},  /* one more, with marks */
    {24, 1, 24, 1, 0},
    {0, 48, 0, 0, 1},  /* no marks */
    {0, 49, 0, 0, 0},
    {0, 50, 0, 0, 0},  /* as long as a line and its two marks */
    {0, 51, 0, 0, 0},
    {0, 50, 0, 1, 0},
  };
  size_t i;
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    int failed_before = t_failed;
    line[0] = 0;
    strcat(line, rep(half, FOUR, cases[i].before));
    if (cases[i].marks) strcat(line, "*");
    strcat(line, rep(half, FOUR, cases[i].inside));
    if (cases[i].marks) strcat(line, "*");
    strcat(line, rep(half, FOUR, cases[i].after));
    snprintf(views, sizeof views, BEFORE ",{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"%s\",\"more\":\"M\",\"shape\":{\"kind\":\"ring\",\"fill\":1},\"tone\":\"calm\"}," AFTER, line);
    memset(&out, 0x5a, sizeof out);
    CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, cases[i].held ? 3 : 2);
    if (cases[i].held) {
      unsigned points = cases[i].before + cases[i].inside + cases[i].after;
      CHECK_INT(strlen(out.view[1].line), points * 4);
      CHECK_INT(out.view[1].mark_start, cases[i].marks ? cases[i].before : 0);
      CHECK_INT(out.view[1].mark_len, cases[i].marks ? cases[i].inside : 0);
      CHECK_STR(out.view[1].more, "M");
      CHECK_INT(out.view[1].tone, SG_TONE_CALM);
      CHECK(sg_view_ok(&out.view[1]));
    }
    CHECK_STR(out.view[0].id, "hub-before");
    CHECK_STR(out.view[out.n - 1].id, "hub-after");
    if (t_failed != failed_before) printf("  in line case %u\n", (unsigned)i);
  }
}

/* One letter past each bound, in four-byte letters: the view is left out. */
static void test_over_bounds(void) {
  static char views[2048], a[600], b[600];
  rep(a, FOUR, SG_VIEW_EYEBROW_POINTS + 1);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"%s\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}", a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  rep(a, FOUR, SG_VIEW_MORE_POINTS + 1);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"more\":\"%s\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}", a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  rep(a, FOUR, SG_VIEW_FIGURE_VALUE_POINTS + 1);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"figures\":[{\"value\":\"%s\",\"label\":\"l\"}],\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}", a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  rep(a, FOUR, SG_VIEW_FIGURE_LABEL_POINTS + 1);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"figures\":[{\"value\":\"v\",\"label\":\"%s\"}],\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}", a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  rep(a, FOUR, SG_VIEW_BODY_NAME_POINTS + 1);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"%s\",\"fill\":1,\"size\":1}]},\"tone\":\"calm\"}", a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  rep(a, FOUR, SG_VIEW_NODE_NAME_POINTS + 1);
  rep(b, FOUR, SG_VIEW_NODE_NAME_POINTS);
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"%s\",\"count\":1,\"tone\":\"calm\"},{\"name\":\"%s\",\"count\":1,\"tone\":\"calm\"}]},\"tone\":\"calm\"}", b, a);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* The same node names at their bound are held. */
  snprintf(views, sizeof views, "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"%s\",\"count\":1,\"tone\":\"calm\"},{\"name\":\"%s\",\"count\":1,\"tone\":\"calm\"}]},\"tone\":\"calm\"}", b, b);
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
}

/* Seven levels inside a field the device does not know are taken wherever the field sits; nine refuse the body
 * whole, even inside a view that would be held or one that would be left out. */
#define D7 "[[[[[[[1]]]]]]]"
#define D9 "[[[[[[[[[1]]]]]]]]]"
static void test_nesting(void) {
  static const char *const where[] = {
    "{\"id\":\"hub-x\",\"later\":%s,\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}",
    "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\",\"later\":%s},\"tone\":\"calm\"}",
    "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"figures\":[{\"value\":\"v\",\"later\":%s,\"label\":\"l\"}],\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}",
    "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"name\":\"n\",\"later\":%s,\"fill\":1,\"size\":1}]},\"tone\":\"calm\"}",
    "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1,\"tone\":\"calm\",\"later\":%s},{\"name\":\"b\",\"count\":1,\"tone\":\"calm\"}]},\"tone\":\"calm\"}",
    "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"row\",\"steps\":[{\"ok\":true,\"later\":%s}]},\"tone\":\"calm\"}",
  };
  static char views[1024], text[1200];
  size_t i;
  for (i = 0; i < sizeof where / sizeof where[0]; i++) {
    int failed_before = t_failed;
    snprintf(views, sizeof views, where[i], D7);
    CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, 1);
    snprintf(views, sizeof views, where[i], D9);
    memset(&out, 0x5a, sizeof out);
    CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_BAD);
    /* A view left out for another reason (an id without the prefix) does not make its depth allowed. */
    snprintf(text, sizeof text, where[i], D9);
    text[strstr(text, "hub-x") - text] = 'H';
    CHECK_INT(parse(views_body(HEAD, text)), SG_HUBVIEWS_BAD);
    text[strstr(text, "Hub-x") - text] = 'h';
    CHECK_INT(parse(views_body(HEAD, text)), SG_HUBVIEWS_BAD);
    snprintf(text, sizeof text, where[i], D7);
    text[strstr(text, "hub-x") - text] = 'H';
    CHECK_INT(parse(views_body(HEAD, text)), SG_HUBVIEWS_OK);
    CHECK_INT(out.n, 0);
    /* A newer body may be nested as deep as a version 1 body may. */
    snprintf(views, sizeof views, where[i], D7);
    CHECK_INT(parse(views_body(HEAD2, views)), SG_HUBVIEWS_NEWER);
    if (t_failed != failed_before) printf("  in nesting case %u\n", (unsigned)i);
  }
  /* At the top level, and in an element that is not an object. */
  CHECK_INT(parse(HEAD "],\"later\":" D7 "}"), SG_HUBVIEWS_OK);
  CHECK_INT(parse(HEAD "],\"later\":" D9 "}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD D7 "]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD D9 "]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD2 "],\"later\":" D7 "}"), SG_HUBVIEWS_NEWER);
  /* A newer body is not read by its fields, so its depth is counted from the top: as deep as a node's field may
   * be (five levels of the contract above it, seven of its own) and not two levels more. */
  CHECK_INT(parse(HEAD2 "{\"x\":{\"x\":[{\"later\":" D7 "}]}}]}"), SG_HUBVIEWS_NEWER);
  CHECK_INT(parse(HEAD2 "{\"x\":{\"x\":[{\"x\":[{\"later\":" D7 "}]}]}}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD2 "],\"later\":[[[[[" D7 "]]]]]}"), SG_HUBVIEWS_NEWER);
  CHECK_INT(parse(HEAD2 "],\"later\":[[[[[[[" D7 "]]]]]]]}"), SG_HUBVIEWS_BAD);
}

/* How `v` is read. */
static void test_version(void) {
  static const char *const tail = ",\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[]}";
  static const struct { const char *v; sg_hubviews_result want; } cases[] = {
    {"1", SG_HUBVIEWS_OK},     {"2", SG_HUBVIEWS_NEWER},    {"\"1\"", SG_HUBVIEWS_NEWER}, {"1.0", SG_HUBVIEWS_NEWER},
    {"1e0", SG_HUBVIEWS_NEWER}, {"-1", SG_HUBVIEWS_NEWER},  {"0", SG_HUBVIEWS_NEWER},     {"null", SG_HUBVIEWS_NEWER},
    {"true", SG_HUBVIEWS_NEWER}, {"{}", SG_HUBVIEWS_NEWER},  {"[1]", SG_HUBVIEWS_NEWER},  {"4294967297", SG_HUBVIEWS_NEWER},
    {"01", SG_HUBVIEWS_BAD},    {"1.", SG_HUBVIEWS_BAD},     {"+1", SG_HUBVIEWS_BAD},     {"1x", SG_HUBVIEWS_BAD},
    {"\"\\x\"", SG_HUBVIEWS_BAD}, {"", SG_HUBVIEWS_BAD},
  };
  size_t i;
  for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
    int failed_before = t_failed;
    snprintf(body, sizeof body, "{\"v\":%s%s", cases[i].v, tail);
    CHECK_INT(parse(body), cases[i].want);
    if (t_failed != failed_before) printf("  in v %s\n", cases[i].v);
  }
  /* `v` last, and a newer body that holds nothing of version 1. */
  CHECK_INT(parse("{\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[],\"v\":1}"), SG_HUBVIEWS_OK);
  CHECK_INT(parse("{\"v\":3,\"something\":\"else\"}"), SG_HUBVIEWS_NEWER);
  CHECK_INT(parse("{\"v\":3,\"v\":3}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":3}x"), SG_HUBVIEWS_BAD);
  /* A key written with an escape is not `v`. */
  CHECK_INT(parse("{\"\\u0076\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[]}"), SG_HUBVIEWS_BAD);
}

/* What refuses the body whole, and the pace kept. */
static void test_body(void) {
  CHECK_INT(sg_hubviews_parse(NULL, 4, &out), SG_HUBVIEWS_BAD);
  CHECK_INT(sg_hubviews_parse("{}", 2, NULL), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(""), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("[]"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("1"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "]}{}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "]"), SG_HUBVIEWS_BAD);
  /* Not UTF-8, a byte below 0x20 in a string, an escape JSON does not have, a number JSON does not write: all in
   * a field the device does not know. */
  CHECK_INT(parse(HEAD "],\"x\":\"\xc3\"}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":\"a\tb\"}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":\"\\x41\"}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":\"\\u00g1\"}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":1.2.3}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":-}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":.5}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":05}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":[1,]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "],\"x\":nul}"), SG_HUBVIEWS_BAD);
  /* ... and what such a field may hold: any well-formed JSON. */
  CHECK_INT(parse(HEAD "],\"x\":{\"a\":[-1.5e+3,0.25,0,true,null,\"\\u00e9\\n\\/\\b\\f\\r\\t\"]}}"), SG_HUBVIEWS_OK);
  CHECK_INT(parse(" {\"v\" : 1 ,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[ ]} "), SG_HUBVIEWS_OK);
  /* The fields of the first table. */
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-02-30T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":60,\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":60,\"views\":{}}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b8g\",\"nextPollSeconds\":60,\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":-1,\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":\"60\",\"views\":[]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse("{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":4294967296,\"views\":[]}"), SG_HUBVIEWS_BAD);
  {
    static const struct { const char *sent; unsigned kept; } paces[] = {
      {"0", 30}, {"29", 30}, {"30", 30}, {"31", 31}, {"299", 299}, {"300", 300}, {"301", 300}, {"4294967295", 300},
    };
    size_t i;
    for (i = 0; i < sizeof paces / sizeof paces[0]; i++) {
      snprintf(body, sizeof body, "{\"v\":1,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"revision\":\"3f9a0c51d2e47b86\",\"nextPollSeconds\":%s,\"views\":[]}", paces[i].sent);
      CHECK_INT(parse(body), SG_HUBVIEWS_OK);
      CHECK_INT(out.next_poll_s, paces[i].kept);
    }
    CHECK_INT(SG_HUBVIEWS_POLL_MIN_S, 30);
    CHECK_INT(SG_HUBVIEWS_POLL_MAX_S, 300);
  }
  CHECK_STR(SG_HUBVIEWS_PATH, "/api/ops/devices/views/");
  CHECK_INT(SG_HUBVIEWS_BODY_MAX, 4096);
  CHECK_INT(SG_HUBVIEWS_MAX, 3);
  CHECK_STR(SG_HUBVIEW_ID_PREFIX, "hub-");
}

/* The count of views and duplicate ids are judged on the elements as sent. */
static void test_elements_as_sent(void) {
  /* Four elements, three of them not views. */
  CHECK_INT(parse(HEAD BEFORE ",1,null,\"x\"]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD BEFORE ",1,null]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  /* The same id, where one view or both would be left out, or neither has the prefix. */
  CHECK_INT(parse(HEAD BEFORE ",{\"id\":\"hub-before\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"servers\"},{\"id\":\"servers\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"servers\"},{\"id\":\"servers2\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* The same text once decoded. */
  CHECK_INT(parse(HEAD "{\"id\":\"hub-a\"},{\"id\":\"hub-\\u0061\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"\\ud83d\\ude00\"},{\"id\":\"" FOUR "\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"a\\\"b\"},{\"id\":\"a\\u0022b\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-a\"},{\"id\":\"hub-\\u0062\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-a\"},{\"id\":\"hub-a \"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-ab\"},{\"id\":\"hub-a\"}]}"), SG_HUBVIEWS_OK);
  /* An id that is not a text is no text to compare. */
  CHECK_INT(parse(HEAD "{\"id\":7},{\"id\":7}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* An id written twice leaves its view out; the first is the one compared. */
  CHECK_INT(parse(HEAD "{\"id\":\"hub-a\",\"id\":\"hub-b\"},{\"id\":\"hub-a\"}]}"), SG_HUBVIEWS_BAD);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-a\",\"id\":\"hub-b\"},{\"id\":\"hub-b\"}]}"), SG_HUBVIEWS_OK);
  /* A key written with an escape is not `id`. */
  CHECK_INT(parse(HEAD "{\"\\u0069d\":\"hub-a\"},{\"id\":\"hub-a\"}]}"), SG_HUBVIEWS_OK);
  /* Three views, all held, in their order. */
  CHECK_INT(parse(HEAD BEFORE ",{\"id\":\"hub-mid\",\"eyebrow\":\"M\",\"line\":\"m\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"attention\"}," AFTER "]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 3);
  CHECK_STR(out.view[0].id, "hub-before");
  CHECK_STR(out.view[1].id, "hub-mid");
  CHECK_STR(out.view[2].id, "hub-after");
}

/* What a hub view is, beyond the vectors. */
static void test_view_rules(void) {
#define V(fields) HEAD "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"line\":\"L\"," fields "}]}"
  /* Fields the device does not know are skipped: in a view, a shape, a node, a body, a step, a figure. */
  CHECK_INT(parse(V("\"source\":\"local\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(out.view[0].source, SG_VIEW_SERVICE);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"bodies\",\"bodies\":[{\"tone\":\"critical\",\"name\":\"n\",\"fill\":1,\"size\":1}]},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"row\",\"steps\":[{\"ok\":false,\"why\":\"disk\"}]},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(out.view[0].shape.steps[0], 0);
  CHECK_INT(parse(V("\"figures\":[{\"value\":\"1\",\"label\":\"l\",\"unit\":\"%\"}],\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1,\"tone\":\"critical\",\"x\":{}},{\"name\":\"b\",\"count\":1,\"tone\":\"calm\"}],\"spin\":2},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(out.view[0].shape.nodes[0].tone, SG_TONE_CRITICAL);
  /* ... but a known field may come only once, also in a shape and its items. */
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"ring\",\"fill\":1,\"fill\":1},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"constellation\",\"nodes\":[{\"name\":\"a\",\"count\":1,\"tone\":\"calm\",\"tone\":\"calm\"},{\"name\":\"b\",\"count\":1,\"tone\":\"calm\"}]},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* A name written with an escape is one the device does not know: here the view has no tone. */
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"horizon\"},\"ton\\u0065\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* A field of another kind is not of this kind's shape. */
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"ring\",\"fill\":1,\"peak\":2},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* `more` and `figures` cannot be null; empty is as left out. */
  CHECK_INT(parse(V("\"more\":null,\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"figures\":null,\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"more\":\"\",\"figures\":[],\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  /* Required: id, eyebrow, line, shape, tone. */
  CHECK_INT(parse(HEAD "{\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-x\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-x\",\"eyebrow\":\"E\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* Ids: the prefix and 1 to 20 of a-z, 0-9 and '-', written plainly. */
  CHECK_INT(parse(HEAD "{\"id\":\"hub-A\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD "{\"id\":\"HUB-a\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-\\u0061\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(HEAD "{\"id\":\"hub--\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_INT(parse(HEAD "{\"id\":\"hub-status\",\"eyebrow\":\"E\",\"line\":\"L\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"}]}"), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  /* Texts: the two escapes and nothing else. */
  CHECK_INT(parse(V("\"more\":\"a \\\"b\\\" \\\\ c\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 1);
  CHECK_STR(out.view[0].more, "a \"b\" \\ c");
  CHECK_INT(parse(V("\"more\":\"a\\nb\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"more\":\"a\\/b\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* Numbers: plain integers. */
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"ring\",\"fill\":5.0},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"ring\",\"fill\":5e0},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"ring\",\"fill\":-0},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* A sphere is the status view's. */
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"sphere\"},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  /* Wrong types. */
  CHECK_INT(parse(V("\"shape\":[],\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"horizon\"},\"tone\":1")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
  CHECK_INT(parse(V("\"shape\":{\"kind\":\"row\",\"steps\":[1]},\"tone\":\"calm\"")), SG_HUBVIEWS_OK);
  CHECK_INT(out.n, 0);
#undef V
}

/* sg_view_ok knows a hub view: a hub id, a level's tone, and no sphere. */
static void test_view_ok(void) {
  sg_view v;
  CHECK_INT(parse(HEAD BEFORE "]}"), SG_HUBVIEWS_OK);
  v = out.view[0];
  CHECK(sg_view_ok(&v));
  v.tone = SG_TONE_NONE;
  CHECK(!sg_view_ok(&v));
  v.tone = SG_TONE_LOCAL;
  CHECK(!sg_view_ok(&v));
  v = out.view[0];
  v.shape.kind = SG_SHAPE_SPHERE;
  CHECK(!sg_view_ok(&v));
  v = out.view[0];
  memcpy(v.id, "hub-", 5);
  CHECK(!sg_view_ok(&v));
  memcpy(v.id, "other", 6);
  CHECK(!sg_view_ok(&v));
  v = out.view[0];
  v.source = SG_VIEW_LOCAL;
  v.tone = SG_TONE_LOCAL;
  CHECK(!sg_view_ok(&v)); /* a local view never has a hub id */
  CHECK(sg_hubview_id_ok("hub-a"));
  CHECK(sg_hubview_id_ok("hub-abcdefghij0123456789"));
  CHECK(!sg_hubview_id_ok("hub-abcdefghij0123456789x"));
  CHECK(!sg_hubview_id_ok("hub-"));
  CHECK(!sg_hubview_id_ok("hub"));
  CHECK(!sg_hubview_id_ok("hubx-a"));
  CHECK(!sg_hubview_id_ok("hub-a b"));
  CHECK(!sg_hubview_id_ok("hub-\xc3\xa9"));
  CHECK(!sg_hubview_id_ok("status"));
  CHECK(!sg_hubview_id_ok(NULL));
}

/* A long body at the bound: the body vectors give 4096 and 4097; here, a body of real views at 4096. */
static void test_full_body(void) {
  static char views[4200], more[400];
  size_t used;
  rep(more, "m", SG_VIEW_MORE_POINTS);
  snprintf(views, sizeof views, "{\"id\":\"hub-a\",\"eyebrow\":\"E\",\"line\":\"L\",\"more\":\"%s\",\"shape\":{\"kind\":\"horizon\"},\"tone\":\"calm\",\"x\":\"", more);
  /* Padded within the view, in a field it skips, to exactly the bound. */
  used = strlen(HEAD) + strlen(views) + strlen("\"}]}");
  rep(views + strlen(views), "p", (unsigned)(SG_HUBVIEWS_BODY_MAX - used));
  strcat(views, "\"}");
  CHECK_INT(parse(views_body(HEAD, views)), SG_HUBVIEWS_OK);
  CHECK_INT(strlen(body), SG_HUBVIEWS_BODY_MAX);
  CHECK_INT(out.n, 1);
  CHECK_INT(sg_hubviews_parse(body, SG_HUBVIEWS_BODY_MAX + 1, &out), SG_HUBVIEWS_BAD);
}

/* `len` bytes of `text` in a heap block of exactly that size, with no terminator after them, parsed at every length
 * from 0 to `len`: a read past `len` lands outside the block, where the sanitizer sees it. A literal has its NUL
 * right there, and a read that stopped at it would go unseen. Returns what the whole length gave. */
static sg_hubviews_result parse_exact(const char *text, size_t len) {
  static sg_hubviews held;
  sg_hubviews_result whole = SG_HUBVIEWS_BAD;
  size_t k;
  for (k = 0; k <= len; k++) {
    /* An empty body points one past a block of one byte: even its first byte is not there to read. */
    char *block = malloc(k ? k : 1);
    const char *start;
    sg_hubviews_result result;
    if (!block) {
      CHECK(block != NULL);
      return SG_HUBVIEWS_BAD;
    }
    start = k ? block : block + 1;
    memcpy(block, text, k);
    memset(&held, 0, sizeof held);
    result = sg_hubviews_parse(start, k, &held);
    if (k == len) whole = result;
    free(block);
  }
  return whole;
}

static void test_exact_length(void) {
  size_t i;
  char views[4096];
  for (i = 0; i < N_VALID; i++) CHECK_INT(parse_exact(SG_HUB_VIEWS_VALID[i].body, SG_HUB_VIEWS_VALID[i].body_len), SG_HUBVIEWS_OK);
  for (i = 0; i < N_REFUSED; i++) {
    const sg_hub_views_refused *w = &SG_HUB_VIEWS_REFUSED[i];
    CHECK_INT(parse_exact(w->body, w->body_len), w->newer ? SG_HUBVIEWS_NEWER : SG_HUBVIEWS_BAD);
  }
  for (i = 0; i < N_VIEW_REFUSED; i++) {
    const sg_hub_view_refused *w = &SG_HUB_VIEW_REFUSED[i];
    const char *text;
    views[0] = 0;
    strncat(views, w->view, w->view_len);
    text = views_body(HEAD, views);
    CHECK_INT(parse_exact(text, strlen(text)), SG_HUBVIEWS_OK);
  }
}

void test_hubviews(void) {
  test_valid();
  test_refused();
  test_view_refused();
  test_bounds_four_byte_letters();
  test_line_bounds();
  test_over_bounds();
  test_nesting();
  test_version();
  test_body();
  test_elements_as_sent();
  test_view_rules();
  test_view_ok();
  test_full_body();
  test_exact_length();
}
