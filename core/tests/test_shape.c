/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <math.h>

#include "sg/core.h"
#include "t.h"

static const char *const NAMES[] = {"web-1", "web-2", "db-1", "queue-1", "backup", "edge-1", "files"};

/* A neutral view of `kind` from `source`, with every number of its kind set. */
static sg_view view_of(sg_shape_kind kind, sg_view_source source) {
  sg_view v;
  unsigned k;
  memset(&v, 0, sizeof v);
  strcpy(v.id, "web-1");
  v.source = source;
  strcpy(v.eyebrow, "Example Ltd");
  strcpy(v.line, "Example line");
  v.tone = source == SG_VIEW_LOCAL ? SG_TONE_LOCAL : SG_TONE_CALM;
  v.shape.kind = kind;
  switch (kind) {
    case SG_SHAPE_BODIES:
      v.shape.count = 4;
      for (k = 0; k < 4; k++) {
        strcpy(v.shape.bodies[k].name, NAMES[k]);
        v.shape.bodies[k].fill = (uint8_t)(10 + 25 * k);
        v.shape.bodies[k].size = (uint8_t)(1 + k % 3);
      }
      break;
    case SG_SHAPE_STREAM: v.shape.fill = 55; v.shape.peak = 80; break;
    case SG_SHAPE_RING: v.shape.fill = 71; break;
    case SG_SHAPE_CONSTELLATION:
      v.shape.count = 5;
      for (k = 0; k < 5; k++) {
        strcpy(v.shape.nodes[k].name, NAMES[k]);
        v.shape.nodes[k].count = (uint16_t)(k * 3);
        v.shape.nodes[k].tone = source == SG_VIEW_LOCAL ? SG_TONE_NONE : SG_TONE_CALM;
      }
      break;
    case SG_SHAPE_ROW:
      v.shape.count = 7;
      for (k = 0; k < 7; k++) v.shape.steps[k] = (uint8_t)(k != 4);
      break;
    case SG_SHAPE_SPHERE: case SG_SHAPE_HORIZON: break;
  }
  return v;
}

static int in_bounds(const sg_point *p) {
  return isfinite(p->x) && isfinite(p->y) && isfinite(p->z) && isfinite(p->size) && fabsf(p->x) <= SG_SHAPE_X_MAX &&
         fabsf(p->y) <= SG_SHAPE_Y_MAX && fabsf(p->z) <= SG_SHAPE_Z_MAX && p->size >= 0.5f && p->size <= 2.5f &&
         (p->lit == 0 || p->lit == 1);
}

/* Every point of `v` for n particles at t is finite and inside the unit space; the number of those that are not. */
static unsigned out_of_bounds(const sg_view *v, unsigned n, float t) {
  unsigned i, bad = 0;
  sg_point p;
  for (i = 0; i < n; i++) {
    sg_shape_point(v, i, n, t, &p);
    if (!in_bounds(&p)) bad++;
  }
  return bad;
}

/* The brief's n and times, then n from 1 to 4096 and t to a million, from either source and every tone. */
static void check_kind_bounds(sg_shape_kind kind) {
  static const unsigned ns[] = {1, 2, 7, 60, 500, 1500, 4096};
  static const float ts[] = {0.0f, 0.016f, 3.3f, 59.99f, 1e4f, 123456.7f, 1e6f};
  static const sg_tone tones[] = {SG_TONE_NONE, SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL};
  sg_view v = view_of(kind, SG_VIEW_SERVICE);
  unsigned a, b, bad = 0;
  CHECK_INT(out_of_bounds(&v, 1500, 0.0f), 0);
  CHECK_INT(out_of_bounds(&v, 1500, 3.3f), 0);
  CHECK_INT(out_of_bounds(&v, 1500, 1e4f), 0);
  for (a = 0; a < sizeof ns / sizeof ns[0]; a++)
    for (b = 0; b < sizeof ts / sizeof ts[0]; b++) bad += out_of_bounds(&v, ns[a], ts[b]);
  CHECK_INT(bad, 0);
  for (a = 0; a < 4; a++) {
    v.tone = tones[a];
    bad = 0;
    for (b = 0; b < sizeof ts / sizeof ts[0]; b++) bad += out_of_bounds(&v, 1500, ts[b]);
    CHECK_INT(bad, 0);
  }
  v = view_of(kind, SG_VIEW_LOCAL);
  bad = 0;
  for (a = 0; a < sizeof ns / sizeof ns[0]; a++)
    for (b = 0; b < sizeof ts / sizeof ts[0]; b++) bad += out_of_bounds(&v, ns[a], ts[b]);
  CHECK_INT(bad, 0);
}

static void test_sphere_points_finite_and_in_bounds(void) { check_kind_bounds(SG_SHAPE_SPHERE); }
static void test_horizon_points_finite_and_in_bounds(void) { check_kind_bounds(SG_SHAPE_HORIZON); }

static void test_bodies_points_finite_and_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  unsigned c, k, bad = 0;
  check_kind_bounds(SG_SHAPE_BODIES);
  /* Every number of bodies, all of the largest size and full. */
  for (c = 1; c <= SG_VIEW_BODIES_MAX; c++) {
    v.shape.count = (uint8_t)c;
    for (k = 0; k < c; k++) {
      v.shape.bodies[k].size = 3;
      v.shape.bodies[k].fill = 100;
    }
    bad += out_of_bounds(&v, 1500, 7.0f) + out_of_bounds(&v, 4096, 1e6f);
  }
  CHECK_INT(bad, 0);
}

static void test_stream_points_finite_and_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_STREAM, SG_VIEW_SERVICE);
  unsigned f, bad = 0;
  check_kind_bounds(SG_SHAPE_STREAM);
  for (f = 0; f <= 100; f += 10) {
    v.shape.fill = (uint8_t)f;
    v.shape.peak = (uint8_t)(100 - f);
    bad += out_of_bounds(&v, 1500, 13.7f);
  }
  CHECK_INT(bad, 0);
}

static void test_ring_points_finite_and_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_RING, SG_VIEW_SERVICE);
  unsigned f, bad = 0;
  check_kind_bounds(SG_SHAPE_RING);
  for (f = 0; f <= 100; f += 5) {
    v.shape.fill = (uint8_t)f;
    bad += out_of_bounds(&v, 1500, 41.2f);
  }
  CHECK_INT(bad, 0);
}

static void test_constellation_points_finite_and_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_CONSTELLATION, SG_VIEW_SERVICE);
  unsigned c, k, bad = 0;
  check_kind_bounds(SG_SHAPE_CONSTELLATION);
  for (c = SG_VIEW_NODES_MIN; c <= SG_VIEW_NODES_MAX; c++) {
    v.shape.count = (uint8_t)c;
    for (k = 0; k < c; k++) v.shape.nodes[k].count = SG_VIEW_NODE_COUNT_MAX;
    bad += out_of_bounds(&v, 1500, 2.5f) + out_of_bounds(&v, 1500, 1e6f);
  }
  CHECK_INT(bad, 0);
}

static void test_row_points_finite_and_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_ROW, SG_VIEW_LOCAL);
  unsigned c, bad = 0;
  check_kind_bounds(SG_SHAPE_ROW);
  for (c = 1; c <= SG_VIEW_STEPS_MAX; c++) {
    v.shape.count = (uint8_t)c;
    bad += out_of_bounds(&v, 1500, 8.8f) + out_of_bounds(&v, 1500, 1e6f);
  }
  CHECK_INT(bad, 0);
}

/* A view with numbers out of their range, and no view, still give points inside the space. */
static void test_out_of_range_view_stays_in_bounds(void) {
  sg_view v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  sg_point p;
  v.shape.count = 200;
  v.shape.bodies[0].size = 9;
  v.shape.bodies[0].fill = 250;
  CHECK_INT(out_of_bounds(&v, 1500, 1.0f), 0);
  v = view_of(SG_SHAPE_ROW, SG_VIEW_LOCAL);
  v.shape.count = 0;
  CHECK_INT(out_of_bounds(&v, 1500, 1.0f), 0);
  v = view_of(SG_SHAPE_CONSTELLATION, SG_VIEW_LOCAL);
  v.shape.count = 99;
  CHECK_INT(out_of_bounds(&v, 1500, 1.0f), 0);
  v = view_of(SG_SHAPE_RING, SG_VIEW_LOCAL);
  v.shape.fill = 255;
  CHECK_INT(out_of_bounds(&v, 1500, -5.0f), 0);
  CHECK_INT(out_of_bounds(&v, 1500, NAN), 0);
  CHECK_INT(out_of_bounds(&v, 1500, INFINITY), 0);
  v.shape.kind = (sg_shape_kind)42;
  CHECK_INT(out_of_bounds(&v, 100, 1.0f), 0);
  sg_shape_point(NULL, 0, 10, 0.0f, &p);
  CHECK(in_bounds(&p));
  CHECK_INT(p.tone, SG_TONE_NONE);
  CHECK_INT(p.lit, 0);
  v = view_of(SG_SHAPE_RING, SG_VIEW_LOCAL);
  sg_shape_point(&v, 0, 0, 0.0f, &p);
  CHECK(in_bounds(&p));
  /* A particle past n is still a particle of the shape. */
  sg_shape_point(&v, 5000, 100, 0.0f, &p);
  CHECK(in_bounds(&p));
}

static void test_ring_lit_fraction_matches_fill(void) {
  static const unsigned fills[] = {0, 1, 50, 71, 99, 100};
  static const unsigned ns[] = {500, 1500, 4096};
  sg_view v = view_of(SG_SHAPE_RING, SG_VIEW_LOCAL);
  unsigned a, b, i, lit;
  sg_point p;
  for (a = 0; a < sizeof fills / sizeof fills[0]; a++)
    for (b = 0; b < sizeof ns / sizeof ns[0]; b++) {
      v.shape.fill = (uint8_t)fills[a];
      lit = 0;
      for (i = 0; i < ns[b]; i++) {
        sg_shape_point(&v, i, ns[b], 2.0f, &p);
        lit += p.lit;
      }
      CHECK(fabs((double)lit / ns[b] - fills[a] / 100.0) <= 0.02);
    }
  /* Lit clockwise from the top: the first lit particle stands at the top, the next ones to its right. */
  v.shape.fill = 30;
  sg_shape_point(&v, 0, 1000, 0.0f, &p);
  CHECK(p.lit == 1);
  CHECK(p.y < -0.7f);
  CHECK(fabsf(p.x) < 0.15f);
  sg_shape_point(&v, 100, 1000, 0.0f, &p);
  CHECK(p.lit == 1);
  CHECK(p.x > 0.3f);
  sg_shape_point(&v, 600, 1000, 0.0f, &p);
  CHECK(p.lit == 0);
  CHECK(p.x < -0.3f);
}

/* The body a point belongs to: the one whose label stands nearest across (x and z; a label is straight above). */
static unsigned nearest_body(const sg_shape_label *labels, unsigned count, const sg_point *p) {
  unsigned k, best = 0;
  float d, bd = 1e9f;
  for (k = 0; k < count; k++) {
    d = (p->x - labels[k].x) * (p->x - labels[k].x) + (p->z - labels[k].z) * (p->z - labels[k].z);
    if (d < bd) {
      bd = d;
      best = k;
    }
  }
  return best;
}

static void test_bodies_one_cluster_per_body(void) {
  sg_view v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  unsigned c, k, i, n, got, members[SG_VIEW_BODIES_MAX], lit[SG_VIEW_BODIES_MAX], starved, far, strays;
  float spread[SG_VIEW_BODIES_MAX], d;
  sg_point p;
  for (c = 1; c <= SG_VIEW_BODIES_MAX; c++) {
    v.shape.count = (uint8_t)c;
    for (k = 0; k < c; k++) {
      v.shape.bodies[k].fill = (uint8_t)((k * 37 + 13) % 101);
      v.shape.bodies[k].size = (uint8_t)(1 + k % 3);
    }
    for (n = 60 * c; n <= 1500; n = n == 1500 ? 1501 : 1500) {
      got = sg_shape_labels(&v, 4.0f, labels);
      CHECK_INT(got, c);
      memset(members, 0, sizeof members);
      memset(lit, 0, sizeof lit);
      memset(spread, 0, sizeof spread);
      far = strays = 0;
      for (i = 0; i < n; i++) {
        sg_shape_point(&v, i, n, 4.0f, &p);
        /* The small dim particles are the faint orbit the bodies stand on. */
        if (p.size < 1.2f) {
          far++;
          strays += p.lit;
          continue;
        }
        k = nearest_body(labels, got, &p);
        d = sqrtf((p.x - labels[k].x) * (p.x - labels[k].x) + (p.z - labels[k].z) * (p.z - labels[k].z));
        if (d > 0.3f) strays++;
        members[k]++;
        lit[k] += p.lit;
        if (d > spread[k]) spread[k] = d;
      }
      CHECK(far <= n / 8);
      CHECK_INT(strays, 0);
      starved = 0;
      for (k = 0; k < c; k++) if (members[k] * 10 < (n / c) * 7) starved++;
      CHECK_INT(starved, 0);
      /* Each body is lit as full as its own fill. */
      if (n == 1500)
        for (k = 0; k < c; k++)
          CHECK(fabs((double)lit[k] / members[k] - v.shape.bodies[k].fill / 100.0) <= 0.05);
      /* A larger body is larger. */
      if (c >= 3 && n == 1500) {
        CHECK(spread[1] > spread[0] * 1.2f);
        CHECK(spread[2] > spread[1] * 1.1f);
      }
    }
  }
}

static void test_local_view_never_yields_attention_or_critical_tone(void) {
  static const sg_shape_kind kinds[] = {SG_SHAPE_SPHERE, SG_SHAPE_BODIES, SG_SHAPE_STREAM, SG_SHAPE_RING,
                                        SG_SHAPE_CONSTELLATION, SG_SHAPE_HORIZON, SG_SHAPE_ROW};
  unsigned a, k, i, wrong = 0;
  sg_view v;
  sg_point p;
  for (a = 0; a < sizeof kinds / sizeof kinds[0]; a++) {
    v = view_of(kinds[a], SG_VIEW_LOCAL);
    /* Every number at its most alarming, and tones a local view never holds. */
    v.tone = SG_TONE_CRITICAL;
    v.shape.fill = 100;
    v.shape.peak = 100;
    for (k = 0; k < SG_VIEW_BODIES_MAX; k++) v.shape.bodies[k].fill = 100;
    for (k = 0; k < SG_VIEW_NODES_MAX; k++) v.shape.nodes[k].tone = SG_TONE_CRITICAL;
    for (k = 0; k < SG_VIEW_STEPS_MAX; k++) v.shape.steps[k] = 0;
    for (i = 0; i < 1500; i++) {
      sg_shape_point(&v, i, 1500, 5.5f, &p);
      if (p.tone != SG_TONE_LOCAL) wrong++;
    }
  }
  CHECK_INT(wrong, 0);
}

/* A service view's filled part takes the colour of its fill, and the rest the view's own tone, dim. */
static void test_service_fill_colours_only_the_lit_part(void) {
  sg_view v = view_of(SG_SHAPE_RING, SG_VIEW_SERVICE);
  unsigned i, critical = 0, own_dim = 0, other = 0;
  sg_point p;
  v.shape.fill = 92;
  v.tone = SG_TONE_ATTENTION;
  for (i = 0; i < 1000; i++) {
    sg_shape_point(&v, i, 1000, 1.0f, &p);
    if (p.lit && p.tone == SG_TONE_CRITICAL) critical++;
    else if (!p.lit && p.tone == SG_TONE_ATTENTION) own_dim++;
    else other++;
  }
  CHECK_INT(critical, 920);
  CHECK_INT(own_dim, 80);
  CHECK_INT(other, 0);
}

static void test_sphere_restless_under_attention_and_critical(void) {
  static const sg_tone tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL};
  sg_view v = view_of(SG_SHAPE_SPHERE, SG_VIEW_SERVICE);
  float motion[3];
  unsigned a, i, s;
  sg_point p, q;
  for (a = 0; a < 3; a++) {
    v.tone = tones[a];
    motion[a] = 0.0f;
    for (s = 0; s < 20; s++)
      for (i = 0; i < 300; i++) {
        float t = 1.0f + 0.25f * (float)s;
        sg_shape_point(&v, i, 300, t, &p);
        sg_shape_point(&v, i, 300, t + 0.05f, &q);
        /* Distance from the centre moves only by breathing and restlessness, not by turning. */
        motion[a] += fabsf(sqrtf(p.x * p.x + p.y * p.y + p.z * p.z) - sqrtf(q.x * q.x + q.y * q.y + q.z * q.z));
      }
  }
  CHECK(motion[1] > motion[0] * 2.0f);
  CHECK(motion[2] > motion[1] * 1.5f);
}

static void test_row_not_ok_steps_are_dim(void) {
  sg_view v = view_of(SG_SHAPE_ROW, SG_VIEW_LOCAL);
  unsigned i, k, c = 7, mismatched = 0, per[SG_VIEW_STEPS_MAX];
  sg_point p;
  memset(per, 0, sizeof per);
  for (i = 0; i < 1400; i++) {
    sg_shape_point(&v, i, 1400, 3.0f, &p);
    /* Steps stand in a row across, 0.4 apart, centred. */
    k = (unsigned)lrintf(p.x / 0.4f + (float)(c - 1) / 2.0f);
    if (k >= c) {
      mismatched++;
      continue;
    }
    per[k]++;
    if (p.lit != v.shape.steps[k]) mismatched++;
  }
  CHECK_INT(mismatched, 0);
  for (k = 0; k < c; k++) CHECK(per[k] >= 150);
}

static void test_labels_name_bodies_and_nodes(void) {
  sg_view v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  sg_shape_label out[SG_SHAPE_LABELS_MAX + 1];
  unsigned k, got;
  memset(out, 0x5a, sizeof out);
  got = sg_shape_labels(&v, 2.0f, out);
  CHECK_INT(got, 4);
  for (k = 0; k < got; k++) {
    CHECK_STR(out[k].name, NAMES[k]);
    CHECK_INT(out[k].value, v.shape.bodies[k].fill);
    CHECK_INT(out[k].fill, 1);
    CHECK(fabsf(out[k].x) <= SG_SHAPE_X_MAX && fabsf(out[k].y) <= SG_SHAPE_Y_MAX && fabsf(out[k].z) <= SG_SHAPE_Z_MAX);
  }
  /* Nothing past what the view holds is written. */
  CHECK_INT(((unsigned char *)&out[4])[0], 0x5a);
  v = view_of(SG_SHAPE_CONSTELLATION, SG_VIEW_LOCAL);
  v.shape.count = SG_VIEW_NODES_MAX;
  for (k = 0; k < SG_VIEW_NODES_MAX; k++) {
    strcpy(v.shape.nodes[k].name, NAMES[k]);
    v.shape.nodes[k].count = (uint16_t)(k * 100 + 7);
  }
  got = sg_shape_labels(&v, 2.0f, out);
  CHECK_INT(got, SG_VIEW_NODES_MAX);
  for (k = 0; k < got; k++) {
    CHECK_STR(out[k].name, NAMES[k]);
    CHECK_INT(out[k].value, k * 100 + 7);
    CHECK_INT(out[k].fill, 0);
    CHECK(fabsf(out[k].x) <= SG_SHAPE_X_MAX && fabsf(out[k].y) <= SG_SHAPE_Y_MAX && fabsf(out[k].z) <= SG_SHAPE_Z_MAX);
  }
  CHECK_INT(((unsigned char *)&out[SG_SHAPE_LABELS_MAX])[0], 0x5a);
  /* Counts past their arrays are held to them; a name filling its buffer to the end is ended. */
  v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  v.shape.count = 200;
  memset(v.shape.bodies[0].name, 'a', sizeof v.shape.bodies[0].name);
  got = sg_shape_labels(&v, 0.0f, out);
  CHECK_INT(got, SG_VIEW_BODIES_MAX);
  CHECK_INT(strlen(out[0].name), sizeof out[0].name - 1);
  v = view_of(SG_SHAPE_CONSTELLATION, SG_VIEW_LOCAL);
  v.shape.count = 99;
  CHECK_INT(sg_shape_labels(&v, 0.0f, out), SG_VIEW_NODES_MAX);
  v = view_of(SG_SHAPE_RING, SG_VIEW_LOCAL);
  CHECK_INT(sg_shape_labels(&v, 0.0f, out), 0);
  CHECK_INT(sg_shape_labels(NULL, 0.0f, out), 0);
}

/* A label says where its body or node stands and how far that one's particles reach: none past it, and some near it. */
static void test_labels_know_their_clusters(void) {
  sg_view v = view_of(SG_SHAPE_BODIES, SG_VIEW_LOCAL);
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  float most[SG_SHAPE_LABELS_MAX];
  unsigned c, k, i, got, outside;
  sg_point p;
  for (c = 1; c <= SG_VIEW_BODIES_MAX; c++) {
    v.shape.count = (uint8_t)c;
    for (k = 0; k < c; k++) v.shape.bodies[k].size = (uint8_t)(1 + k % 3);
    got = sg_shape_labels(&v, 7.0f, labels);
    memset(most, 0, sizeof most);
    outside = 0;
    for (i = 0; i < 1500; i++) {
      float d;
      sg_shape_point(&v, i, 1500, 7.0f, &p);
      if (p.size < 1.2f) continue; /* the orbit */
      k = i % c;
      d = fmaxf(fabsf(p.x - labels[k].cx), fabsf(p.y - labels[k].cy));
      if (d > labels[k].reach + 1e-4f) outside++;
      if (d > most[k]) most[k] = d;
    }
    CHECK_INT(got, c);
    CHECK_INT(outside, 0);
    for (k = 0; k < c; k++) {
      CHECK(isfinite(labels[k].cx) && isfinite(labels[k].cy) && isfinite(labels[k].reach));
      CHECK(fabsf(labels[k].cx) <= SG_SHAPE_X_MAX && fabsf(labels[k].cy) <= SG_SHAPE_Y_MAX);
      CHECK(labels[k].reach > 0.0f && fabsf(labels[k].cx) + labels[k].reach <= SG_SHAPE_X_MAX && fabsf(labels[k].cy) + labels[k].reach <= SG_SHAPE_Y_MAX);
    }
    for (k = 0; k < c; k++) CHECK(most[k] > labels[k].reach * 0.8f && labels[k].y < labels[k].cy - labels[k].reach);
  }
  v = view_of(SG_SHAPE_CONSTELLATION, SG_VIEW_LOCAL);
  for (c = 2; c <= SG_VIEW_NODES_MAX; c++) {
    v.shape.count = (uint8_t)c;
    for (k = 0; k < c; k++) {
      strcpy(v.shape.nodes[k].name, NAMES[k]);
      v.shape.nodes[k].count = (uint16_t)(k * 160);
    }
    got = sg_shape_labels(&v, 7.0f, labels);
    memset(most, 0, sizeof most);
    outside = 0;
    for (i = 0; i < 1500; i++) {
      float d;
      if (i % 10u < 4u || i % 10u == 9u) continue; /* the arcs and the centre */
      sg_shape_point(&v, i, 1500, 7.0f, &p);
      k = (i / 10u) % c;
      d = fmaxf(fabsf(p.x - labels[k].cx), fabsf(p.y - labels[k].cy));
      if (d > labels[k].reach + 1e-4f) outside++;
      if (d > most[k]) most[k] = d;
    }
    CHECK_INT(got, c);
    CHECK_INT(outside, 0);
    for (k = 0; k < c; k++) {
      CHECK(isfinite(labels[k].cx) && isfinite(labels[k].cy) && isfinite(labels[k].reach));
      CHECK(fabsf(labels[k].cx) <= SG_SHAPE_X_MAX && fabsf(labels[k].cy) <= SG_SHAPE_Y_MAX);
      CHECK(labels[k].reach > 0.0f && fabsf(labels[k].cx) + labels[k].reach <= SG_SHAPE_X_MAX && fabsf(labels[k].cy) + labels[k].reach <= SG_SHAPE_Y_MAX);
    }
    for (k = 0; k < c; k++) CHECK(most[k] > labels[k].reach * 0.8f);
  }
}

/* A calm sphere reads as round: it breathes as one, so at any moment it is as tall as it is wide. */
static void test_calm_sphere_is_round(void) {
  sg_view v = view_of(SG_SHAPE_SPHERE, SG_VIEW_SERVICE);
  unsigned k, i;
  for (k = 0; k < 20; k++) {
    float t = (float)k * 2.9f + 0.3f, lo_x = 9.0f, hi_x = -9.0f, lo_y = 9.0f, hi_y = -9.0f, ratio;
    sg_point p;
    for (i = 0; i < 1500; i++) {
      sg_shape_point(&v, i, 1500, t, &p);
      lo_x = fminf(lo_x, p.x);
      hi_x = fmaxf(hi_x, p.x);
      lo_y = fminf(lo_y, p.y);
      hi_y = fmaxf(hi_y, p.y);
    }
    ratio = (hi_y - lo_y) / (hi_x - lo_x);
    CHECK(ratio > 0.98f && ratio < 1.02f);
  }
}

static void test_same_input_same_output(void) {
  static const sg_shape_kind kinds[] = {SG_SHAPE_SPHERE, SG_SHAPE_BODIES, SG_SHAPE_STREAM, SG_SHAPE_RING,
                                        SG_SHAPE_CONSTELLATION, SG_SHAPE_HORIZON, SG_SHAPE_ROW};
  unsigned a, i, differ = 0;
  sg_view v;
  sg_point p, q;
  for (a = 0; a < sizeof kinds / sizeof kinds[0]; a++) {
    v = view_of(kinds[a], SG_VIEW_SERVICE);
    v.tone = SG_TONE_CRITICAL;
    for (i = 0; i < 1500; i += 7) {
      memset(&p, 0x11, sizeof p);
      memset(&q, 0x77, sizeof q);
      sg_shape_point(&v, i, 1500, 12.34f, &p);
      sg_shape_point(&v, i, 1500, 12.34f, &q);
      if (memcmp(&p, &q, sizeof p) != 0) differ++;
    }
  }
  CHECK_INT(differ, 0);
}

/* A board that has run for a long time draws the same shape: every movement repeats within the period. */
static void test_large_t_is_the_same_shape(void) {
  static const sg_shape_kind kinds[] = {SG_SHAPE_SPHERE, SG_SHAPE_BODIES, SG_SHAPE_STREAM, SG_SHAPE_RING,
                                        SG_SHAPE_CONSTELLATION, SG_SHAPE_HORIZON, SG_SHAPE_ROW};
  unsigned a, i, differ = 0;
  sg_view v;
  sg_point p, q;
  for (a = 0; a < sizeof kinds / sizeof kinds[0]; a++) {
    v = view_of(kinds[a], SG_VIEW_SERVICE);
    v.tone = SG_TONE_ATTENTION;
    for (i = 0; i < 1500; i += 3) {
      /* 1e6 is 16666 periods and 40 seconds. */
      sg_shape_point(&v, i, 1500, 1e6f, &p);
      sg_shape_point(&v, i, 1500, 40.0f, &q);
      if (memcmp(&p, &q, sizeof p) != 0) differ++;
    }
  }
  CHECK_INT(differ, 0);
}

void test_shapes(void) {
  test_sphere_points_finite_and_in_bounds();
  test_bodies_points_finite_and_in_bounds();
  test_stream_points_finite_and_in_bounds();
  test_ring_points_finite_and_in_bounds();
  test_constellation_points_finite_and_in_bounds();
  test_horizon_points_finite_and_in_bounds();
  test_row_points_finite_and_in_bounds();
  test_out_of_range_view_stays_in_bounds();
  test_ring_lit_fraction_matches_fill();
  test_bodies_one_cluster_per_body();
  test_local_view_never_yields_attention_or_critical_tone();
  test_service_fill_colours_only_the_lit_part();
  test_sphere_restless_under_attention_and_critical();
  test_row_not_ok_steps_are_dim();
  test_labels_name_bodies_and_nodes();
  test_labels_know_their_clusters();
  test_calm_sphere_is_round();
  test_same_input_same_output();
  test_large_t_is_the_same_shape();
}
