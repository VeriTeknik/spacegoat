/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Shapes (spec/device.md, "Shapes"): where each particle of a board's cloud wants to stand for a view, and where the
 * names of its bodies and nodes go. A board eases its particles towards these points, so a new view morphs out of the
 * last. Pure: no state, no allocation, no randomness but a hash of the particle's number. Every movement repeats
 * within SG_SHAPE_PERIOD_S, so time is taken modulo the period and a board that has run for months draws the shape
 * of its first minute, with the same precision.
 */
#include <math.h>
#include <string.h>

#include "sg/core.h"

#define TAU 6.28318531f
/* One turn in a period: every rate below is a whole number of these. */
#define W (TAU / (float)SG_SHAPE_PERIOD_S)
#define GOLDEN 2.39996323f

/* A number from 0 to 1 that particle `x` always gets. */
static float hash01(uint32_t x) {
  x ^= x >> 16;
  x *= 0x7feb352du;
  x ^= x >> 15;
  x *= 0x846ca68bu;
  x ^= x >> 16;
  return (float)(x >> 8) * (1.0f / 16777216.0f);
}

/* Seconds into the period. Negative, infinite or not a number: its start. */
static float period_time(float t) {
  if (!(t > 0.0f) || !isfinite(t)) return 0.0f;
  return fmodf(t, (float)SG_SHAPE_PERIOD_S);
}

/* Point m of m_count spread evenly over a unit sphere, y running from 1 (m = 0) to -1. */
static void fib(unsigned m, unsigned m_count, float *x, float *y, float *z) {
  float fy = 1.0f - 2.0f * ((float)m + 0.5f) / (float)m_count, r = sqrtf(fmaxf(0.0f, 1.0f - fy * fy));
  float a = fmodf((float)m * GOLDEN, TAU);
  *x = cosf(a) * r;
  *y = fy;
  *z = sinf(a) * r;
}

static void turn_y(float *x, float *z, float a) {
  float c = cosf(a), s = sinf(a), nx = *x * c + *z * s;
  *z = -*x * s + *z * c;
  *x = nx;
}

static unsigned clamp_u(unsigned v, unsigned lo, unsigned hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The tone of a part at `fill`; a tone a view cannot hold is no level. */
static sg_tone tone_at(const sg_view *v, unsigned fill) {
  sg_tone tone = sg_view_fill_tone(v, fill);
  return tone <= SG_TONE_LOCAL ? tone : SG_TONE_NONE;
}

static void set(sg_point *out, float x, float y, float z, float size, sg_tone tone, int lit) {
  out->x = x;
  out->y = y;
  out->z = z;
  out->size = size;
  out->tone = tone;
  out->lit = (uint8_t)(lit != 0);
}

/* ---- the shapes ---- */

/* One whole that breathes slowly, every particle with it, so that it stays round; restless when its level is not
 * calm. */
static void sphere(const sg_view *v, unsigned i, unsigned n, float tt, sg_point *out) {
  float x, y, z, b, restless = 0.0f, h = hash01(i);
  fib(i, n, &x, &y, &z);
  turn_y(&x, &z, tt * 2.0f * W);
  if (v->source == SG_VIEW_SERVICE && v->tone == SG_TONE_ATTENTION) restless = 0.07f;
  if (v->source == SG_VIEW_SERVICE && v->tone == SG_TONE_CRITICAL) restless = 0.16f;
  b = 0.85f * (1.0f + 0.05f * sinf(tt * 12.0f * W) + restless * h * sinf(tt * 86.0f * W + (float)(i & 1023u)));
  set(out, x * b, y * b, z * b, 1.6f, tone_at(v, 0), h < 0.8f);
}

/* Where body k of c stands: on a slowly turning ellipse. */
static void body_centre(unsigned k, unsigned c, float tt, float *x, float *y, float *z) {
  float a = (float)k * TAU / (float)c + tt * W + 0.6f;
  *x = cosf(a) * 1.15f;
  *y = sinf(a) * 0.5f;
  *z = *y;
}

static float body_radius(const sg_shape_body *b) { return 0.10f + 0.06f * (float)clamp_u(b->size, 1, SG_VIEW_BODY_SIZE_MAX); }

/* Small turning spheres, each lit from the bottom as full as it is; a faint orbit joins them. */
static void bodies(const sg_view *v, unsigned i, unsigned n, float tt, sg_point *out) {
  unsigned c = clamp_u(v->shape.count, 1, SG_VIEW_BODIES_MAX), k = i % c, m = i / c, m_count = (n - k + c - 1) / c;
  const sg_shape_body *b = &v->shape.bodies[k];
  unsigned fill = clamp_u(b->fill, 0, 100);
  float cx, cy, cz, x, y, z, r;
  if (m % 10u == 9u) {
    float a = hash01(i) * TAU + tt * W;
    set(out, cosf(a) * 1.15f, sinf(a) * 0.5f, sinf(a) * 0.5f, 1.0f, tone_at(v, 0), 0);
    return;
  }
  body_centre(k, c, tt, &cx, &cy, &cz);
  r = body_radius(b);
  fib(m, m_count, &x, &y, &z);
  turn_y(&x, &z, tt * (float)(3u + k) * W);
  /* Particle m stands at height 1 - 2(m + 0.5) / m_count, from the bottom up: the lit share is the fill. */
  int lit = ((float)m + 0.5f) * 100.0f < (float)fill * (float)m_count;
  set(out, cx + x * r, cy + y * r, cz + z * r, 1.5f, lit ? tone_at(v, fill) : tone_at(v, 0), lit);
}

static float bank_wave(float x, float tt) { return sinf(x * 1.9f + tt * 5.0f * W) * 0.22f; }
static float stream_width(unsigned fill) { return 0.06f + 0.5f * (float)fill / 100.0f; }

/* A flow as wide as its fill, between two faint banks at the limit, with its peak marked faintly. */
static void stream(const sg_view *v, unsigned i, float tt, sg_point *out) {
  unsigned fill = clamp_u(v->shape.fill, 0, 100), peak = clamp_u(v->shape.peak, 0, 100), cls = i % 11u;
  float x, s, side, across = hash01(i) * 2.0f - 1.0f;
  if (cls == 0u) {
    x = -1.7f + 3.4f * hash01(i + 3u);
    side = (i / 11u) % 2u ? 1.0f : -1.0f;
    set(out, x, bank_wave(x, tt) + side * (stream_width(100) + 0.06f), 0.0f, 1.0f, tone_at(v, 0), 0);
    return;
  }
  /* Three speeds, each a whole number of laps in a period. */
  s = fmodf(hash01(i + 7u) + tt * (float)(1u + i % 3u) / 20.0f, 1.0f);
  x = -1.7f + 3.4f * s;
  if (cls == 5u) {
    side = across < 0.0f ? -1.0f : 1.0f;
    set(out, x, bank_wave(x, tt) + side * stream_width(peak), 0.0f, 1.0f, tone_at(v, peak), 0);
    return;
  }
  set(out, x, bank_wave(x, tt) + across * stream_width(fill), across * 0.4f, 1.4f + hash01(i + 5u), tone_at(v, fill), 1);
}

/* A ring lit clockwise from the top for its fill: particle i stands at i / n of a turn. */
static void ring(const sg_view *v, unsigned i, unsigned n, float tt, sg_point *out) {
  unsigned fill = clamp_u(v->shape.fill, 0, 100);
  /* Lit while the middle of the particle's share is inside the fill: as many lit as the fill rounds to. */
  int lit = (2.0 * (double)i + 1.0) * 50.0 < (double)fill * (double)n;
  float a = -TAU / 4.0f + TAU * (float)((double)i / (double)n);
  float r = 0.92f * (1.0f + (hash01(i) - 0.5f) * (lit ? 0.12f : 0.06f));
  float x = cosf(a) * r, y = sinf(a) * r, z = (hash01(i + 2u) - 0.5f) * 0.2f, c = cosf(0.25f), s = sinf(0.25f), ny;
  turn_y(&x, &z, sinf(tt * 4.0f * W) * 0.25f);
  /* Tipped back a little, so the ring is seen as a ring. */
  ny = y * c - z * s;
  z = y * s + z * c;
  set(out, x, ny, z, lit ? 1.7f : 1.0f, lit ? tone_at(v, fill) : tone_at(v, 0), lit);
}

/* Where node k of c stands around the centre. */
static void node_place(unsigned k, unsigned c, float *x, float *y) {
  float a = -TAU / 4.0f + (float)k * TAU / (float)c;
  *x = cosf(a) * 1.3f;
  *y = sinf(a) * 0.82f;
}

/* How far a node's cluster reaches: as large as its count. */
static float node_radius(const sg_shape_node *nd) {
  return 0.07f + 0.11f * sqrtf((float)clamp_u(nd->count, 0, SG_VIEW_NODE_COUNT_MAX) / (float)SG_VIEW_NODE_COUNT_MAX);
}

static sg_tone node_tone(const sg_view *v, const sg_shape_node *nd) {
  if (v->source == SG_VIEW_SERVICE && nd->tone >= SG_TONE_CALM && nd->tone <= SG_TONE_CRITICAL) return nd->tone;
  return tone_at(v, 0);
}

/* A centre, the nodes around it as small clusters as large as their counts, and particles travelling the arcs. */
static void constellation(const sg_view *v, unsigned i, float tt, sg_point *out) {
  unsigned c = clamp_u(v->shape.count, 1, SG_VIEW_NODES_MAX), cls = i % 10u, k = (i / 10u) % c;
  const sg_shape_node *nd = &v->shape.nodes[k];
  unsigned count = clamp_u(nd->count, 0, SG_VIEW_NODE_COUNT_MAX);
  sg_tone tone = node_tone(v, nd);
  float nx, ny, x, y, z, r;
  node_place(k, c, &nx, &ny);
  if (cls < 4u) {
    float s = fmodf(hash01(i) + tt / 12.0f, 1.0f), len = sqrtf(nx * nx + ny * ny), bulge = sinf(s * TAU / 2.0f) * 0.22f;
    set(out, nx * s - ny / len * bulge, ny * s + nx / len * bulge, (hash01(i + 1u) - 0.5f) * 0.1f, 1.0f + s, tone, 1);
    return;
  }
  if (cls == 9u) {
    fib((i / 10u) % 97u, 97u, &x, &y, &z);
    set(out, x * 0.2f, y * 0.2f, z * 0.2f, 1.6f, tone_at(v, 0), 1);
    return;
  }
  fib(i % 120u, 120u, &x, &y, &z);
  turn_y(&x, &z, tt * 5.0f * W);
  r = node_radius(nd);
  set(out, nx + x * r, ny + y * r, z * r, 1.5f, tone, count > 0);
}

/* The shape steps back: a low, calm wave under the words. */
static void horizon(const sg_view *v, unsigned i, float tt, sg_point *out) {
  float x = -1.7f + 3.4f * hash01(i), z = hash01(i + 4u) * 2.0f - 1.0f;
  float y = 0.62f + sinf(x * 2.4f + tt * 7.0f * W + z * 3.0f) * 0.06f + z * 0.1f;
  set(out, x, y, z, 1.3f, tone_at(v, 0), hash01(i + 9u) < 0.12f);
}

/* Steps in a row, each a small cluster; a step that is ok is lit and bobs, one that is not is dim and still. */
static void row(const sg_view *v, unsigned i, float tt, sg_point *out) {
  unsigned c = clamp_u(v->shape.count, 1, SG_VIEW_STEPS_MAX), k = i % c;
  int ok = v->shape.steps[k] != 0;
  float x, y, z, up = ok ? sinf(tt * 14.0f * W - (float)k * 0.5f) * 0.08f : 0.0f;
  fib((i / c) % 90u, 90u, &x, &y, &z);
  turn_y(&x, &z, tt * 6.0f * W + (float)k);
  set(out, ((float)k - (float)(c - 1u) / 2.0f) * 0.4f + x * 0.15f, up + y * 0.15f, z * 0.15f, ok ? 1.5f : 1.1f, tone_at(v, 0), ok);
}

void sg_shape_point(const sg_view *v, unsigned i, unsigned n, float t, sg_point *out) {
  float tt = period_time(t);
  if (!out) return;
  memset(out, 0, sizeof *out);
  out->size = 1.0f;
  out->tone = SG_TONE_NONE;
  if (!v || n == 0) return;
  if (i >= n) i %= n;
  switch (v->shape.kind) {
    case SG_SHAPE_SPHERE: sphere(v, i, n, tt, out); break;
    case SG_SHAPE_BODIES: bodies(v, i, n, tt, out); break;
    case SG_SHAPE_STREAM: stream(v, i, tt, out); break;
    case SG_SHAPE_RING: ring(v, i, n, tt, out); break;
    case SG_SHAPE_CONSTELLATION: constellation(v, i, tt, out); break;
    case SG_SHAPE_HORIZON: horizon(v, i, tt, out); break;
    case SG_SHAPE_ROW: row(v, i, tt, out); break;
    default: break;
  }
}

/* ---- labels ---- */

/* A name copied into `dst`, ended within it, however `src` ends. */
static void copy_name(char *dst, size_t cap, const char *src, size_t src_cap) {
  size_t len = 0, max = cap - 1 < src_cap ? cap - 1 : src_cap;
  while (len < max && src[len]) len++;
  memcpy(dst, src, len);
  dst[len] = '\0';
}

unsigned sg_shape_labels(const sg_view *v, float t, sg_shape_label out[SG_SHAPE_LABELS_MAX]) {
  float tt = period_time(t), x, y, z;
  unsigned c, k;
  if (!v || !out) return 0;
  if (v->shape.kind == SG_SHAPE_BODIES) {
    c = clamp_u(v->shape.count, 1, SG_VIEW_BODIES_MAX);
    for (k = 0; k < c; k++) {
      const sg_shape_body *b = &v->shape.bodies[k];
      memset(&out[k], 0, sizeof out[k]);
      body_centre(k, c, tt, &x, &y, &z);
      /* Straight above its body. */
      out[k].x = x;
      out[k].y = y - body_radius(b) - 0.14f;
      out[k].z = z;
      out[k].cx = x;
      out[k].cy = y;
      out[k].reach = body_radius(b);
      copy_name(out[k].name, sizeof out[k].name, b->name, sizeof b->name);
      out[k].value = (uint16_t)clamp_u(b->fill, 0, 100);
      out[k].fill = 1;
    }
    return c;
  }
  if (v->shape.kind == SG_SHAPE_CONSTELLATION) {
    c = clamp_u(v->shape.count, 1, SG_VIEW_NODES_MAX);
    for (k = 0; k < c; k++) {
      const sg_shape_node *nd = &v->shape.nodes[k];
      memset(&out[k], 0, sizeof out[k]);
      node_place(k, c, &x, &y);
      /* Above a node in the upper part, below one in the lower: away from the centre. */
      out[k].x = x;
      out[k].y = y + (y < -0.3f ? -0.26f : 0.26f);
      out[k].cx = x;
      out[k].cy = y;
      out[k].reach = node_radius(nd);
      copy_name(out[k].name, sizeof out[k].name, nd->name, sizeof nd->name);
      out[k].value = (uint16_t)clamp_u(nd->count, 0, SG_VIEW_NODE_COUNT_MAX);
    }
    return c;
  }
  return 0;
}
