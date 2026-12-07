/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The face (spec/device.md, "The face"): a small board's two eyes, drawn as dot matrices. The expression follows from
 * the view's source and tone only. The dots come out as bit rows and the offsets as whole numbers, so a board draws
 * them with no floating point; the floats stay in here. Pure; the movements repeat within SG_FACE_PERIOD_S.
 */
#include <math.h>
#include <string.h>

#include "sg/core.h"

#define TAU 6.28318531f
#define CX 7.5f /* the middle of an eye's 16 columns */
#define CY 5.5f /* and of its 12 rows */
#define BLINK_EVERY_S 4.6f
#define BLINK_S 0.14f

typedef enum { FACE_LOCAL, FACE_CALM, FACE_ATTENTION, FACE_CRITICAL, FACE_CLOSED } face_kind;

/*
 * Whether dot (x, y) of an eye is lit. `inward` runs from the outer corner (-7.5) to the nose (7.5), so both eyes
 * are drawn from one rule and mirror each other.
 */
static int lit(face_kind kind, float open, float x, float y, float inward) {
  float ex, ey;
  switch (kind) {
    case FACE_LOCAL:
      /* Round, open, no lid. */
      ex = (x - CX) / 5.6f;
      ey = (y - CY) / 5.6f;
      return ex * ex + ey * ey < 1.0f;
    case FACE_CLOSED:
      /* Nearly closed: a slit low in the eye. */
      ex = (x - CX) / 6.5f;
      ey = (y - 6.5f) / 0.9f;
      return ex * ex + ey * ey < 1.0f;
    case FACE_CALM:
      ex = (x - CX) / 7.6f;
      ey = (y - CY) / (5.6f * open);
      /* The upper lid half lowered, a little lower at the nose. */
      return ex * ex + ey * ey < 1.0f && y >= 4.5f + 0.1f * inward;
    case FACE_ATTENTION:
    case FACE_CRITICAL:
      ex = (x - CX) / 7.6f;
      ey = (y - CY) / 5.6f;
      /* The lid slants down towards the nose. */
      return ex * ex + ey * ey < 1.0f && y >= 1.0f + 0.45f * (inward + 7.5f);
  }
  return 0;
}

/* Seconds into the period. Negative, infinite or not a number: its start. */
static float period_time(float t) {
  if (!(t > 0.0f) || !isfinite(t)) return 0.0f;
  return fmodf(t, (float)SG_FACE_PERIOD_S);
}

/* A fraction of an eye, in thousandths, rounded. */
static int16_t thousandths(float v) { return (int16_t)lrintf(v); }

void sg_face_dots(sg_view_source source, sg_tone tone, int reachable, float t, sg_face *out) {
  float tt = period_time(t), open = 1.0f, look;
  face_kind kind;
  unsigned eye, x, y;
  if (!out) return;
  memset(out, 0, sizeof *out);
  /* A local view never takes a level's face, whatever it is given. */
  if (source == SG_VIEW_LOCAL) kind = FACE_LOCAL;
  else if (!reachable) kind = FACE_CLOSED;
  else if (tone == SG_TONE_CALM) kind = FACE_CALM;
  else if (tone == SG_TONE_ATTENTION) kind = FACE_ATTENTION;
  else if (tone == SG_TONE_CRITICAL) kind = FACE_CRITICAL;
  else kind = FACE_CLOSED;
  out->tone = kind == FACE_LOCAL ? SG_TONE_LOCAL : kind == FACE_CLOSED ? SG_TONE_NONE : tone;
  if (kind == FACE_CALM) {
    /* A blink: shut and open again within BLINK_S, once every BLINK_EVERY_S (twenty times in the period). */
    float ph = fmodf(tt, BLINK_EVERY_S);
    if (ph < BLINK_S) open = fmaxf(0.12f, fabsf(ph - BLINK_S / 2.0f) / (BLINK_S / 2.0f));
  }
  if (kind != FACE_CLOSED) {
    /* A slow look from side to side, once in 23 seconds. */
    look = sinf(tt * TAU / 23.0f) * 120.0f;
    if (kind == FACE_CRITICAL) {
      out->dx = thousandths(look + sinf(tt * TAU * 337.0f / (float)SG_FACE_PERIOD_S) * 25.0f);
      out->dy = thousandths(sinf(tt * TAU * 251.0f / (float)SG_FACE_PERIOD_S) * 40.0f);
    } else {
      out->dx = thousandths(look);
    }
  }
  for (eye = 0; eye < 2; eye++)
    for (y = 0; y < SG_FACE_H; y++)
      for (x = 0; x < SG_FACE_W; x++) {
        float fx = (float)x, inward = eye == 0 ? fx - CX : CX - fx;
        if (lit(kind, open, fx, (float)y, inward)) out->rows[eye][y] = (uint16_t)(out->rows[eye][y] | (1u << x));
      }
}
