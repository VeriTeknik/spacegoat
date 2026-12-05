/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <math.h>
#include <stdlib.h>

#include "sg/core.h"
#include "t.h"

#define SV SG_VIEW_SERVICE
#define LO SG_VIEW_LOCAL

static unsigned bits_of(unsigned row) {
  unsigned n = 0;
  for (; row; row >>= 1) n += row & 1u;
  return n;
}

static int dot(const sg_face *f, unsigned eye, unsigned x, unsigned y) { return (f->rows[eye][y] >> x) & 1u; }

static unsigned dots_of(const sg_face *f, unsigned eye) {
  unsigned x, y, n = 0;
  for (y = 0; y < SG_FACE_H; y++)
    for (x = 0; x < SG_FACE_W; x++) n += (unsigned)dot(f, eye, x, y);
  return n;
}

static unsigned lit_rows(const sg_face *f, unsigned eye) {
  unsigned y, n = 0;
  for (y = 0; y < SG_FACE_H; y++) n += f->rows[eye][y] != 0;
  return n;
}

/* The highest lit dot of column x, or SG_FACE_H when the column is dark. */
static unsigned top_of(const sg_face *f, unsigned eye, unsigned x) {
  unsigned y;
  for (y = 0; y < SG_FACE_H; y++)
    if (dot(f, eye, x, y)) return y;
  return SG_FACE_H;
}

/* The two eyes are each other's mirror. */
static int mirrored(const sg_face *f) {
  unsigned x, y;
  for (y = 0; y < SG_FACE_H; y++)
    for (x = 0; x < SG_FACE_W; x++)
      if (dot(f, 0, x, y) != dot(f, 1, SG_FACE_W - 1 - x, y)) return 0;
  return 1;
}

static sg_face face_of(sg_view_source source, sg_tone tone, int reachable, float t) {
  sg_face f;
  memset(&f, 0x5a, sizeof f);
  sg_face_dots(source, tone, reachable, t, &f);
  return f;
}

/* 1.0 s is between two blinks. */
#define OPEN_T 1.0f

static void test_calm_service_half_lidded(void) {
  sg_face f = face_of(SV, SG_TONE_CALM, 1, OPEN_T);
  sg_face round = face_of(LO, SG_TONE_LOCAL, 1, OPEN_T);
  unsigned y, top = 0, bottom = 0;
  CHECK_INT(f.tone, SG_TONE_CALM);
  CHECK(mirrored(&f));
  /* The upper lid hides the top of the eye; the lower half is whole. */
  for (y = 0; y < 4; y++) CHECK_INT(f.rows[0][y], 0);
  for (y = 0; y < SG_FACE_H / 2; y++) top += bits_of(f.rows[0][y]);
  for (y = SG_FACE_H / 2; y < SG_FACE_H; y++) bottom += bits_of(f.rows[0][y]);
  CHECK(bottom > 2 * top);
  CHECK(dots_of(&f, 0) >= 25);
  CHECK(lit_rows(&f, 0) >= 5);
  /* Not the local face. */
  CHECK(memcmp(f.rows, round.rows, sizeof f.rows) != 0);
}

static void test_local_round_and_local_tone(void) {
  sg_face f = face_of(LO, SG_TONE_LOCAL, 1, OPEN_T);
  unsigned eye, x, y, rows, widest = 0, w;
  CHECK_INT(f.tone, SG_TONE_LOCAL);
  CHECK(mirrored(&f));
  CHECK_INT(f.dy, 0);
  for (eye = 0; eye < 2; eye++) {
    rows = lit_rows(&f, eye);
    CHECK(rows >= 10);
    /* Round: as wide as it is tall, and the same upside down and side to side. */
    for (y = 0; y < SG_FACE_H; y++) {
      w = bits_of(f.rows[eye][y]);
      if (w > widest) widest = w;
      CHECK_INT(f.rows[eye][y], f.rows[eye][SG_FACE_H - 1 - y]);
      for (x = 0; x < SG_FACE_W; x++) CHECK_INT(dot(&f, eye, x, y), dot(&f, eye, SG_FACE_W - 1 - x, y));
    }
    CHECK(abs((int)widest - (int)rows) <= 1);
    /* No lid: the top row of the eye is lit at its middle. */
    CHECK(f.rows[eye][0] != 0 || f.rows[eye][1] != 0);
  }
}

static void test_attention_lids_slant_in(void) {
  static const sg_tone tones[] = {SG_TONE_ATTENTION, SG_TONE_CRITICAL};
  unsigned a;
  for (a = 0; a < 2; a++) {
    sg_face f = face_of(SV, tones[a], 1, OPEN_T);
    CHECK_INT(f.tone, tones[a]);
    CHECK(mirrored(&f));
    /* The lid is lower at the nose (the left eye's right side) than at the outer corner. */
    CHECK(top_of(&f, 0, 12) >= top_of(&f, 0, 3) + 3);
    CHECK(top_of(&f, 1, 3) >= top_of(&f, 1, 12) + 3);
    CHECK(dots_of(&f, 0) >= 20);
  }
}

/* Critical trembles; attention does not. */
static void test_critical_trembles(void) {
  unsigned s, moved = 0, attention_moved = 0;
  sg_face a, b;
  for (s = 0; s < 200; s++) {
    float t = 2.0f + 0.01f * (float)s;
    a = face_of(SV, SG_TONE_CRITICAL, 1, t);
    b = face_of(SV, SG_TONE_CRITICAL, 1, t + 0.01f);
    if (a.dy != b.dy) moved++;
    CHECK(abs(a.dx) <= 200 && abs(a.dy) <= 60);
    a = face_of(SV, SG_TONE_ATTENTION, 1, t);
    if (a.dy != 0) attention_moved++;
  }
  CHECK(moved > 100);
  CHECK_INT(attention_moved, 0);
}

static void test_unreachable_nearly_closed(void) {
  static const sg_tone tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL, SG_TONE_NONE};
  unsigned a, eye;
  sg_face f;
  for (a = 0; a < 4; a++) {
    f = face_of(SV, tones[a], 0, OPEN_T);
    CHECK_INT(f.tone, SG_TONE_NONE);
    CHECK_INT(f.dx, 0);
    CHECK_INT(f.dy, 0);
    for (eye = 0; eye < 2; eye++) {
      CHECK(lit_rows(&f, eye) >= 1 && lit_rows(&f, eye) <= 2);
      CHECK(dots_of(&f, eye) >= 6);
    }
  }
  /* A level that is not known looks the same as a hub that cannot be read. */
  f = face_of(SV, SG_TONE_NONE, 1, OPEN_T);
  CHECK_INT(f.tone, SG_TONE_NONE);
  CHECK(lit_rows(&f, 0) <= 2);
}

/* A blink closes the eye for at most 0.15 s, once in every 4 to 5 seconds. */
static void test_blink_is_brief(void) {
  unsigned s, blinks = 0, run = 0, longest = 0;
  float start = -1.0f, last_start = -1.0f, t;
  int gaps_ok = 1;
  for (s = 0; s <= 30000; s++) {
    t = 0.001f * (float)s;
    sg_face f = face_of(SV, SG_TONE_CALM, 1, t);
    if (lit_rows(&f, 0) <= 2) {
      if (run == 0) {
        start = t;
        if (last_start >= 0.0f && (start - last_start < 4.0f || start - last_start > 5.0f)) gaps_ok = 0;
        last_start = start;
        blinks++;
      }
      run++;
      if (run > longest) longest = run;
    } else {
      run = 0;
    }
  }
  CHECK(longest >= 1);
  CHECK(longest <= 150);
  CHECK(blinks >= 6 && blinks <= 8);
  CHECK(gaps_ok);
  /* The same after a long time. */
  {
    sg_face f = face_of(SV, SG_TONE_CALM, 1, 92000.0625f);
    sg_face g = face_of(SV, SG_TONE_CALM, 1, 0.0625f);
    CHECK(memcmp(&f, &g, sizeof f) == 0);
  }
}

static void test_look_moves_slowly(void) {
  unsigned s, jumps = 0;
  int lo = 0, hi = 0;
  sg_face a, b;
  for (s = 0; s < 2300; s++) {
    a = face_of(SV, SG_TONE_CALM, 1, 0.01f * (float)s);
    b = face_of(SV, SG_TONE_CALM, 1, 0.01f * (float)s + 0.01f);
    if (abs(a.dx - b.dx) > 3) jumps++;
    if (a.dx < lo) lo = a.dx;
    if (a.dx > hi) hi = a.dx;
    CHECK_INT(a.dy, 0);
  }
  CHECK_INT(jumps, 0);
  CHECK(lo <= -100 && hi >= 100);
  CHECK(lo >= -150 && hi <= 150);
}

static void test_local_never_takes_status_expression(void) {
  static const sg_tone tones[] = {SG_TONE_NONE, SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL, SG_TONE_LOCAL};
  unsigned a, s, differ = 0, blinked = 0;
  int reachable;
  for (s = 0; s < 400; s++) {
    float t = 0.023f * (float)s;
    sg_face base = face_of(LO, SG_TONE_LOCAL, 1, t);
    if (lit_rows(&base, 0) < 10) blinked++;
    if (base.tone != SG_TONE_LOCAL || base.dy != 0) differ++;
    for (a = 0; a < 5; a++)
      for (reachable = 0; reachable <= 1; reachable++) {
        sg_face f = face_of(LO, tones[a], reachable, t);
        if (memcmp(&f, &base, sizeof f) != 0) differ++;
      }
  }
  CHECK_INT(differ, 0);
  /* No lids: a local face does not blink. */
  CHECK_INT(blinked, 0);
}

/* Odd inputs give a face, never a fault. */
static void test_odd_inputs(void) {
  sg_face f = face_of(SV, (sg_tone)42, 1, NAN);
  CHECK_INT(f.tone, SG_TONE_NONE);
  f = face_of(SV, SG_TONE_CALM, 1, -3.0f);
  CHECK_INT(f.tone, SG_TONE_CALM);
  f = face_of(SV, SG_TONE_CRITICAL, 1, INFINITY);
  CHECK_INT(f.tone, SG_TONE_CRITICAL);
  f = face_of(SV, SG_TONE_LOCAL, 1, 1.0f);
  CHECK_INT(f.tone, SG_TONE_NONE);
  sg_face_dots(SV, SG_TONE_CALM, 1, 1.0f, NULL);
}

void test_face(void) {
  test_calm_service_half_lidded();
  test_local_round_and_local_tone();
  test_attention_lids_slant_in();
  test_critical_trembles();
  test_unreachable_nearly_closed();
  test_blink_is_brief();
  test_look_moves_slowly();
  test_local_never_takes_status_expression();
  test_odd_inputs();
}
