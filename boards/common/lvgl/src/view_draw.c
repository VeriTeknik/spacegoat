/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A view on the screen (spec/device.md, "Views"): one cloud of particles that takes the view's shape, and the view's
 * texts beside it. The texts are built again only when they change, as the other screens are; the cloud is drawn on
 * every call. Each particle keeps where it stands and eases towards the point its shape gives it, so a new view
 * morphs out of the last, and leaves a short trail that fades within a few frames. Its colour eases too, but never
 * across a change of source: a local view is blue from its first frame, and a service view never starts blue.
 *
 * Layout: the company and the status dot on a line at the top; the texts in a column on the left; the cloud in the
 * room on the right (a stream and a horizon span the whole width behind the texts, dimmed); the figures in a row at
 * the bottom left; the progress of the turn as a thin bar at the very bottom. Bodies and a constellation fill the
 * room above a list of their names: each row a numbered mark in the colour of its body or node, the name whole and
 * its number, and the same mark beside the body or node itself.
 *
 * A round display draws a dial instead (the section "a round display: the dial" below). Its look is derived from
 * Maylo Quota Dial (github.com/ugurozer84/maylo-quota-dial, MayloQuotaDial/Dial.h and MayloQuotaDial.ino, at commit
 * 3a343806e9a5f0f25efc2dac14e2f3312fd32a8b): the ticks around the bezel, the gauge's start, span, radius and two rings,
 * the seven-segment digits (Dial::number: their cell, segments and bits), the overview's bars, and the row of pills
 * for the turn. It is written again here with LVGL's drawing, in the colours of spec/device.md section 10.3 instead of
 * Maylo's palettes, and its texts in the screens' faces. Its notice:
 *
 *   MIT License
 *
 *   Copyright (c) 2026 Maylo Quota Dial contributors
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a copy
 *   of this software and associated documentation files (the "Software"), to deal
 *   in the Software without restriction, including without limitation the rights
 *   to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 *   copies of the Software, and to permit persons to whom the Software is
 *   furnished to do so, subject to the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included in all
 *   copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 *   IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 *   FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 *   AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 *   LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 *   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 *   SOFTWARE.
 */
#include "view_draw.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui.h"

/* The owner's blue (spec/device.md, "Colour"): the lit part light, the rest dark. */
#define COLOR_LOCAL_LIGHT 0x64AAFF
#define COLOR_LOCAL_DARK 0x2C5AA0
/* The lighter colours a tone's emphasised word is drawn in: the tone's own hue, light enough to be read beside white
 * letters. The grey of no tone has no lighter one; a light grey beside white would say nothing. */
#define TEXT_CALM 0x55DD95
#define TEXT_ATTENTION 0xF5B83C
#define TEXT_CRITICAL 0xFF7266
#define TEXT_LOCAL 0x8CC4FF
/* How much less light (CIE L*, 0 to 100) the emphasised word may be than the words around it and still be drawn in
 * its colour. Every tone's text colour passes, the lightest red that still reads as red among them (contrast 7.9:1 on
 * black); the grey of no tone does not. */
#define EMPHASIS_MARGIN 35.0f
/* The share of the way a particle goes in one frame of the loop's 30 a second. */
#define EASE 0.07f
#define FPS 30.0f
/* How bright the dim part of a service shape is, and a shape drawn behind the texts. */
#define DIM 0.38f
#define BEHIND 0.45f
/* How far a particle drawn at a point reaches past it, in pixels: half its largest side and its glow. */
#define PARTICLE_REACH 3
/* The share of the screen's width the texts take, in percent. */
#define COLUMN_SHARE 54
/* How much of a pixel's light is left one frame (a thirtieth of a second) later: a particle leaves a trail that is at
 * half its light after two or three frames and gone, below one step of light, within twenty (two thirds of a second). */
#define TRAIL_KEEP 0.75f
/* The least height bodies and a constellation take, in percent of the screen's: the list of their names gives way
 * (a smaller size, one column) before the shape does. */
#define SHAPE_HEIGHT_SHARE 40
/* How much taller than the shape's own proportions the bodies' orbit and a constellation's spokes may be drawn, to
 * fill the room: the orbit is seen from higher up, at most as round as 1.15 by 1. The bodies and nodes themselves stay
 * round. */
#define STRETCH_MAX 2.0f

/* Everything of the texts that is on the screen. Two equal models are two equal screens. */
typedef struct {
  int32_t w, h;
  sg_lang lang;
  sg_level level;
  sg_view_source source;
  sg_tone tone;
  sg_shape_kind kind;
  char company[SG_COMPANY_NAME_POINTS * 4 + 1];
  char notices[2][SG_VIEW_NOTICE_MAX + 1];
  char eyebrow[SG_VIEW_EYEBROW_POINTS * 4 + 1];
  char line[SG_VIEW_LINE_POINTS * 4 + 1];
  uint8_t mark_start, mark_len;
  char more[SG_VIEW_MORE_POINTS * 4 + 1];
  sg_figure figures[SG_VIEW_FIGURES_MAX];
  unsigned figure_count;
  unsigned labels;
  char names[SG_SHAPE_LABELS_MAX][SG_VIEW_BODY_NAME_POINTS * 4 + 1];
  char values[SG_SHAPE_LABELS_MAX][8];
  uint32_t marks[SG_SHAPE_LABELS_MAX]; /* the colour of each body or node's mark */
  unsigned segments;
} text_model;

typedef struct {
  float x, y, side, r, g, b;
} particle;

typedef struct {
  int32_t x1, y1, x2, y2;
} box;

static struct {
  sg_lang lang;
  char notices[2][SG_VIEW_NOTICE_MAX + 1];
  text_model shown;
  int have_shown;
  /* The canvas the cloud is drawn on: the whole screen, opaque. */
  lv_obj_t *canvas;
  uint32_t *buf;
  int32_t buf_w, buf_h;
  int cloud_said; /* 1: that there is no memory for the canvas was said, and it has not been had since */
  /* What moves on every frame. */
  lv_obj_t *marks[SG_SHAPE_LABELS_MAX]; /* the numbered mark beside each body or node */
  int32_t mark_d;                       /* its size */
  lv_obj_t *fills[SG_VIEW_SEGMENTS_MAX];
  int32_t segment_w;
  box cloud, band; /* the room on the right; the whole width between the top line and the figures */
  box shape_room;  /* bodies and a constellation: the room above the list of names */
  int listed;      /* 1: the view has a list of names, and its shape is drawn in shape_room */
  box shapes[SG_SHAPE_LABELS_MAX]; /* where each body or node stands, for the tests */
  unsigned shape_count;
  /* The particles. */
  particle p[SG_VIEW_PARTICLES];
  int settled; /* 0: the next frame puts every particle at its point */
  int clear;   /* 1: the next frame starts from a black screen, with no trail */
  box dirty;   /* where trails may be: every room drawn in since the screen was last black; x2 < x1 when none */
  float last_t;
  sg_view_source last_source;
} vd;

void sg_view_set_lang(sg_lang lang) { vd.lang = lang < SG_LANG_COUNT ? lang : SG_LANG_TR; }

static void keep_notice(char *out, const char *text) {
  size_t n = text ? strlen(text) : 0;
  if (n > SG_VIEW_NOTICE_MAX) n = SG_VIEW_NOTICE_MAX;
  /* Not cut inside a letter. */
  while (n > 0 && text[n] && ((unsigned char)text[n] & 0xC0) == 0x80) n--;
  memset(out, 0, SG_VIEW_NOTICE_MAX + 1);
  if (n) memcpy(out, text, n);
}

void sg_view_set_notices(const char *first, const char *second) {
  /* The lines in the order they stand, with no gap where one is not set. */
  keep_notice(vd.notices[0], first && first[0] ? first : second);
  keep_notice(vd.notices[1], first && first[0] ? second : NULL);
}

static uint32_t level_color(sg_level level) {
  switch (level) {
    case SG_LEVEL_CALM: return SG_UI_COLOR_CALM;
    case SG_LEVEL_DECISION_PENDING: return SG_UI_COLOR_WARN;
    case SG_LEVEL_CRITICAL: return SG_UI_COLOR_CRITICAL;
    default: return SG_UI_COLOR_CLOSED;
  }
}

/* A part's colour at full light. A local view knows only blue, whatever a point or the view says. */
static uint32_t tone_color(sg_view_source source, sg_tone tone, int lit) {
  if (source == SG_VIEW_LOCAL) return lit ? COLOR_LOCAL_LIGHT : COLOR_LOCAL_DARK;
  switch (tone) {
    case SG_TONE_CALM: return SG_UI_COLOR_CALM;
    case SG_TONE_ATTENTION: return SG_UI_COLOR_WARN;
    case SG_TONE_CRITICAL: return SG_UI_COLOR_CRITICAL;
    default: return SG_UI_COLOR_CLOSED;
  }
}

/* How light a colour looks (CIE L*): 0 black, 100 white. */
static float lightness(uint32_t c) {
  float lin[3], y;
  int i;
  for (i = 0; i < 3; i++) {
    float v = (float)((c >> (16 - 8 * i)) & 0xFF) / 255.0f;
    lin[i] = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
  }
  y = 0.2126f * lin[0] + 0.7152f * lin[1] + 0.0722f * lin[2];
  return y > 216.0f / 24389.0f ? 116.0f * cbrtf(y) - 16.0f : y * 24389.0f / 27.0f;
}

/* How the emphasised part of the line is drawn. The word that carries the state is never harder to read than the words
 * around it: it takes its tone's colour only when that colour is at most EMPHASIS_MARGIN less light than the text's,
 * and otherwise the text's own colour, underlined. The grey of no tone is that case. */
static uint32_t emphasis_color(sg_view_source source, sg_tone tone, int *underline) {
  uint32_t c;
  if (source == SG_VIEW_LOCAL) c = TEXT_LOCAL;
  else if (tone == SG_TONE_CALM) c = TEXT_CALM;
  else if (tone == SG_TONE_ATTENTION) c = TEXT_ATTENTION;
  else if (tone == SG_TONE_CRITICAL) c = TEXT_CRITICAL;
  else c = SG_UI_COLOR_CLOSED;
  *underline = lightness(c) < lightness(SG_UI_COLOR_TEXT) - EMPHASIS_MARGIN;
  return *underline ? SG_UI_COLOR_TEXT : c;
}

/* The view's own tone: a local view's is the owner's blue; a service view has a level's, or none. */
static sg_tone view_tone(const sg_view *v) {
  if (v->source == SG_VIEW_LOCAL) return SG_TONE_LOCAL;
  return v->tone >= SG_TONE_CALM && v->tone <= SG_TONE_CRITICAL ? v->tone : SG_TONE_NONE;
}

/* The colour of body or node k's mark: the colour its lit particles are drawn in (sg_shape.c), at full light. */
static uint32_t mark_color(const sg_view *v, unsigned k) {
  sg_tone tone;
  if (v->shape.kind == SG_SHAPE_BODIES) {
    tone = sg_view_fill_tone(v, v->shape.bodies[k].fill);
  } else {
    const sg_tone own = v->shape.nodes[k].tone;
    tone = v->source == SG_VIEW_SERVICE && own >= SG_TONE_CALM && own <= SG_TONE_CRITICAL ? own : sg_view_fill_tone(v, 0);
  }
  return tone_color(v->source, tone, 1);
}

/* Shapes that step back behind the words, across the whole width. */
static int listed_kind(sg_shape_kind kind) { return kind == SG_SHAPE_BODIES || kind == SG_SHAPE_CONSTELLATION; }

static int behind(sg_shape_kind kind) { return kind == SG_SHAPE_STREAM || kind == SG_SHAPE_HORIZON; }

static void describe(const sg_view *v, sg_level level, const char *company, unsigned count, text_model *m) {
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  unsigned i;
  memset(m, 0, sizeof *m);
  sg_ui_size(&m->w, &m->h);
  m->lang = vd.lang;
  m->level = level;
  m->source = v->source;
  m->tone = view_tone(v);
  m->kind = v->shape.kind;
  sg_ui_drawable(m->company, sizeof m->company, company);
  sg_ui_drawable(m->notices[0], sizeof m->notices[0], vd.notices[0]);
  sg_ui_drawable(m->notices[1], sizeof m->notices[1], vd.notices[1]);
  sg_ui_drawable(m->eyebrow, sizeof m->eyebrow, v->eyebrow);
  sg_ui_drawable(m->line, sizeof m->line, v->line);
  m->mark_start = v->mark_start;
  m->mark_len = v->mark_len;
  sg_ui_drawable(m->more, sizeof m->more, v->more);
  m->figure_count = v->figure_count < SG_VIEW_FIGURES_MAX ? v->figure_count : SG_VIEW_FIGURES_MAX;
  for (i = 0; i < m->figure_count; i++) {
    sg_ui_drawable(m->figures[i].value, sizeof m->figures[i].value, v->figures[i].value);
    sg_ui_drawable(m->figures[i].label, sizeof m->figures[i].label, v->figures[i].label);
  }
  /* The names and numbers stay; only where they stand moves, and that is not part of the model. */
  m->labels = sg_shape_labels(v, 0.0f, labels);
  for (i = 0; i < m->labels; i++) {
    sg_ui_drawable(m->names[i], sizeof m->names[i], labels[i].name);
    if (!labels[i].fill) snprintf(m->values[i], sizeof m->values[i], "%u", (unsigned)labels[i].value);
    else if (m->lang == SG_LANG_TR) snprintf(m->values[i], sizeof m->values[i], "%%%u", (unsigned)labels[i].value);
    else snprintf(m->values[i], sizeof m->values[i], "%u%%", (unsigned)labels[i].value);
    m->marks[i] = mark_color(v, i);
  }
  m->segments = count >= 2 ? (count < SG_VIEW_SEGMENTS_MAX ? count : SG_VIEW_SEGMENTS_MAX) : 0;
}

/* ---- the texts ---- */

static void plain(lv_obj_t *obj) {
  lv_obj_remove_style_all(obj);
  lv_obj_set_scrollable(obj, false);
  lv_obj_set_clickable(obj, false);
}

static lv_obj_t *box_obj(lv_obj_t *parent, const char *name, uint32_t color) {
  lv_obj_t *obj = lv_obj_create(parent);
  plain(obj);
  lv_obj_set_user_data(obj, (void *)(uintptr_t)name);
  lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
  return obj;
}

/* A text that wraps within `width`; `lines` above 0: at most that many, the rest cut with "...". */
static lv_obj_t *text(lv_obj_t *parent, const char *name, const char *value, const lv_font_t *font, uint32_t color, int32_t width, int lines) {
  lv_obj_t *label = lv_label_create(parent);
  lv_obj_set_user_data(label, (void *)(uintptr_t)name);
  lv_obj_set_width(label, width);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  lv_label_set_long_mode(label, lines > 0 ? LV_LABEL_LONG_MODE_DOTS : LV_LABEL_LONG_MODE_WRAP);
  if (lines > 0) lv_obj_set_height(label, lines * lv_font_get_line_height(font));
  lv_label_set_text(label, value);
  return label;
}

/* Bytes of `s` up to code point `cp`. */
static size_t byte_of(const char *s, unsigned cp) {
  size_t i = 0;
  unsigned n = 0;
  while (s[i]) {
    if (((unsigned char)s[i] & 0xC0) != 0x80) {
      if (n == cp) return i;
      n++;
    }
    i++;
  }
  return i;
}

/* The line with every space inside a short pair of parentheses, and every space after a number ("12 gün", "%82
 * dolu"), made a no-break space (U+00A0), so that "(7 hizmet)" wraps as one word: a number is never parted from what
 * it counts. The same code points, so the emphasis still counts the same. */
#define GROUP_POINTS 24
static int number_char(char c) { return (c >= '0' && c <= '9') || c == '%' || c == '+' || c == '.' || c == ','; }
static void keep_groups(const char *line, char *out, size_t cap) {
  size_t i = 0, o = 0, word = 0; /* word: where the word now being copied starts in `line` */
  while (line[i] && o + 3 < cap) {
    if (line[i] == '(') {
      size_t j = i + 1;
      unsigned points = 0;
      while (line[j] && line[j] != ')' && line[j] != '(') {
        if (((unsigned char)line[j] & 0xC0) != 0x80) points++;
        j++;
      }
      if (line[j] == ')' && points <= GROUP_POINTS) {
        for (; i <= j && o + 3 < cap; i++) {
          if (line[i] == ' ') {
            out[o++] = (char)0xC2;
            out[o++] = (char)0xA0;
          } else {
            out[o++] = line[i];
          }
        }
        word = i;
        continue;
      }
    }
    if (line[i] == ' ') {
      /* The word before it is a number: digits and their signs only, and a digit among them. */
      size_t k;
      int number = i > word, digit = 0;
      for (k = word; k < i && number; k++) {
        number = number_char(line[k]);
        if (line[k] >= '0' && line[k] <= '9') digit = 1;
      }
      if (number && digit) {
        out[o++] = (char)0xC2;
        out[o++] = (char)0xA0;
      } else {
        out[o++] = ' ';
      }
      i++;
      word = i;
      continue;
    }
    out[o++] = line[i++];
  }
  out[o] = 0;
}

/* The line: one text that wraps as one, its emphasised part as emphasis_color() says. `lines` as in text(). */
static lv_obj_t *the_line(lv_obj_t *parent, const text_model *m, const lv_font_t *font, int32_t width, int lines) {
  lv_obj_t *group = lv_spangroup_create(parent);
  char line[sizeof m->line + SG_VIEW_LINE_POINTS], part[sizeof line];
  size_t a, b;
  size_t cuts[4];
  int i;
  keep_groups(m->line, line, sizeof line);
  a = byte_of(line, m->mark_start);
  b = m->mark_len ? byte_of(line, (unsigned)m->mark_start + m->mark_len) : a;
  cuts[0] = 0;
  cuts[1] = a;
  cuts[2] = b;
  cuts[3] = strlen(line);
  lv_obj_set_user_data(group, (void *)(uintptr_t)(lines > 0 ? "line-cut" : "line"));
  lv_obj_set_width(group, width);
  lv_obj_set_height(group, LV_SIZE_CONTENT);
  lv_obj_set_style_text_font(group, font, 0);
  lv_obj_set_style_text_color(group, lv_color_hex(SG_UI_COLOR_TEXT), 0);
  if (lines > 0) {
    lv_spangroup_set_max_lines(group, lines);
    lv_spangroup_set_overflow(group, LV_SPAN_OVERFLOW_ELLIPSIS);
  }
  for (i = 0; i < 3; i++) {
    lv_span_t *span;
    if (cuts[i + 1] <= cuts[i]) continue;
    memcpy(part, line + cuts[i], cuts[i + 1] - cuts[i]);
    part[cuts[i + 1] - cuts[i]] = 0;
    span = lv_spangroup_add_span(group);
    lv_span_set_text(span, part);
    if (i == 1) {
      int underline;
      lv_style_set_text_color(lv_span_get_style(span), lv_color_hex(emphasis_color(m->source, m->tone, &underline)));
      if (underline) lv_style_set_text_decor(lv_span_get_style(span), LV_TEXT_DECOR_UNDERLINE);
    }
  }
  lv_spangroup_refresh(group);
  return group;
}

static int lines_of(const char *value, const lv_font_t *font, int32_t width) {
  lv_point_t size;
  int32_t lh = lv_font_get_line_height(font);
  lv_text_get_size(&size, value, font, 0, 0, width, LV_TEXT_FLAG_NONE);
  return (int)((size.y + lh - 1) / lh);
}


/* The width of a text on one line. */
static int32_t width_of(const char *value, const lv_font_t *font) {
  lv_point_t size;
  lv_text_get_size(&size, value, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  return size.x;
}

/* The lines the line takes in `font` within `width`. */
static int32_t lines_in(lv_obj_t *parent, const text_model *m, const lv_font_t *font, int32_t width) {
  lv_obj_t *probe = the_line(parent, m, font, width, 0);
  int32_t lh = lv_font_get_line_height(font), n = (lv_spangroup_get_expand_height(probe, width) + lh - 1) / lh;
  lv_obj_delete(probe);
  return n;
}

/* The line's letters: the display face at the title's size, or one size smaller when the title's would take a third
 * line and the smaller ones do not; a sentence that takes three lines in the display face either way (it is wider
 * than the plain one) is drawn in the plain face, at the title's size or one smaller, if that keeps it to two. A line
 * that needs three in every one keeps the display face's title size, and the densities below make it give way. */
static const lv_font_t *line_font(lv_obj_t *parent, const text_model *m, int density, int32_t width) {
  const lv_font_t *tries[4] = {sg_ui_display_font(density, SG_UI_FONT_TITLE),
                               density ? sg_ui_display_font(1, SG_UI_FONT_TEXT) : sg_ui_display_font(1, SG_UI_FONT_TITLE),
                               sg_ui_font(density, SG_UI_FONT_TITLE),
                               density ? sg_ui_font(1, SG_UI_FONT_TEXT) : sg_ui_font(1, SG_UI_FONT_TITLE)};
  size_t i;
  for (i = 0; i < sizeof tries / sizeof tries[0]; i++)
    if (lines_in(parent, m, tries[i], width) <= 2) return tries[i];
  return tries[0];
}

/* ---- the list of names ---- */

/* How a list of names is laid out: its letters, its columns and rows, and the sizes of its parts. */
typedef struct {
  const lv_font_t *font, *digits; /* the names and numbers; the number in a mark */
  int cols, rows, cut;            /* cut: a name that does not fit is cut (the last resort) */
  int32_t lh, row_gap, col_gap, mark_d, mark_gap, value_gap, value_w, name_w, col_w, list_h, shape_h;
} list_layout;

/* The list in `font` and `cols` columns under the shape in `room`: 1 when every name fits whole beside its mark and
 * number, and the shape keeps at least `least` pixels of height above it. */
static int list_try(const text_model *m, const lv_font_t *font, int cols, const box *room, int32_t least, list_layout *l) {
  const int32_t room_w = room->x2 + 1 - room->x1, room_h = room->y2 + 1 - room->y1;
  unsigned i;
  memset(l, 0, sizeof *l);
  l->font = font;
  l->cols = cols;
  l->rows = ((int)m->labels + cols - 1) / cols;
  l->lh = lv_font_get_line_height(font);
  l->row_gap = l->lh / 8;
  l->col_gap = l->lh;
  /* A mark three quarters of a line high, and never lower than the smallest letters its number can take. */
  l->mark_d = l->lh * 3 / 4;
  if (l->mark_d < lv_font_get_line_height(sg_ui_list_font(SG_UI_LIST_SIZES - 1))) l->mark_d = lv_font_get_line_height(sg_ui_list_font(SG_UI_LIST_SIZES - 1));
  l->mark_gap = l->lh / 3;
  l->value_gap = l->lh / 2;
  for (i = 0; i < m->labels; i++) {
    int32_t nw = width_of(m->names[i], font), vw = width_of(m->values[i], font);
    if (nw > l->name_w) l->name_w = nw;
    if (vw > l->value_w) l->value_w = vw;
  }
  l->col_w = l->mark_d + l->mark_gap + l->name_w + l->value_gap + l->value_w;
  l->list_h = l->rows * l->lh + (l->rows - 1) * l->row_gap;
  l->shape_h = room_h - l->list_h - l->lh / 2;
  return cols * l->col_w + (cols - 1) * l->col_gap <= room_w && l->shape_h >= least;
}

/* The list's letters and columns: the largest letters with which every name is whole and the shape keeps
 * SHAPE_HEIGHT_SHARE of the screen's height, in two columns before one. On a screen too small for that, the shape
 * keeps half its room, then a third; past that the names are cut, in the smallest letters, as the texts are. */
static void list_choose(const text_model *m, const box *room, int32_t screen_h, list_layout *l) {
  const int32_t room_h = room->y2 + 1 - room->y1;
  const int32_t least[3] = {(screen_h * SHAPE_HEIGHT_SHARE + 99) / 100 + 2 * PARTICLE_REACH, room_h / 2, room_h / 3};
  const lv_font_t *digits;
  unsigned pass, step;
  int cols, found = 0;
  for (pass = 0; pass < 3 && !found; pass++)
    for (step = 0; step < SG_UI_LIST_SIZES && !found; step++)
      for (cols = m->labels > 1 ? 2 : 1; cols >= 1 && !found; cols--) found = list_try(m, sg_ui_list_font(step), cols, room, least[pass], l);
  if (!found) {
    const int32_t room_w = room->x2 + 1 - room->x1;
    list_try(m, sg_ui_list_font(SG_UI_LIST_SIZES - 1), m->labels > 3 ? 2 : 1, room, 0, l);
    l->name_w = (room_w - (l->cols - 1) * l->col_gap) / l->cols - l->mark_d - l->mark_gap - l->value_gap - l->value_w;
    if (l->name_w < 1) l->name_w = 1;
    l->col_w = l->mark_d + l->mark_gap + l->name_w + l->value_gap + l->value_w;
    l->cut = 1;
  }
  /* The number in a mark: the largest letters that stand inside it. */
  l->digits = sg_ui_list_font(SG_UI_LIST_SIZES - 1);
  for (step = 0; step < SG_UI_LIST_SIZES; step++) {
    digits = sg_ui_list_font(step);
    if (lv_font_get_line_height(digits) <= l->mark_d) {
      l->digits = digits;
      break;
    }
  }
}

/* A numbered mark in `color`, its number in black. */
static lv_obj_t *mark(lv_obj_t *parent, const char *name, const char *index_name, unsigned k, uint32_t color, const list_layout *l) {
  char number[4];
  lv_obj_t *obj = box_obj(parent, name, color), *digit;
  lv_obj_set_size(obj, l->mark_d, l->mark_d);
  lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
  snprintf(number, sizeof number, "%u", k + 1);
  digit = lv_label_create(obj);
  lv_obj_set_user_data(digit, (void *)(uintptr_t)index_name);
  lv_obj_set_style_text_font(digit, l->digits, 0);
  lv_obj_set_style_text_color(digit, lv_color_hex(SG_UI_COLOR_BG), 0);
  lv_label_set_text(digit, number);
  lv_obj_center(digit);
  return obj;
}

/* The list at the bottom of `room`, its columns side by side and centred, the names in the order of the shape's
 * bodies or nodes, down the first column and then the second; and the marks the shape carries. The shape takes what
 * is above (vd.shape_room). */
static void list_build(lv_obj_t *root, const text_model *m, const box *room) {
  list_layout l;
  const int32_t room_w = room->x2 + 1 - room->x1;
  int32_t block_w, x0, y0;
  unsigned i;
  list_choose(m, room, m->h, &l);
  block_w = l.cols * l.col_w + (l.cols - 1) * l.col_gap;
  x0 = room->x1 + (room_w - block_w) / 2;
  if (x0 < room->x1) x0 = room->x1;
  y0 = room->y2 + 1 - l.list_h;
  vd.shape_room = (box){room->x1, room->y1, room->x2, y0 - l.lh / 2 - 1};
  vd.mark_d = l.mark_d;
  for (i = 0; i < m->labels; i++) {
    const int32_t x = x0 + (int32_t)(i / (unsigned)l.rows) * (l.col_w + l.col_gap), y = y0 + (int32_t)(i % (unsigned)l.rows) * (l.lh + l.row_gap);
    lv_obj_t *obj = mark(root, "list-mark", "list-index", i, m->marks[i], &l);
    lv_obj_set_pos(obj, x, y + (l.lh - l.mark_d) / 2);
    /* A name as wide as it is, and a pixel more, so that nothing rounds it into "...". */
    obj = text(root, l.cut ? "list-name-cut" : "list-name", m->names[i], l.font, SG_UI_COLOR_TEXT, l.name_w + 1, 1);
    lv_obj_set_pos(obj, x + l.mark_d + l.mark_gap, y);
    obj = text(root, "list-value", m->values[i], l.font, SG_UI_COLOR_DIM, l.value_w, 1);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(obj, x + l.col_w - l.value_w, y);
    vd.marks[i] = mark(root, "shape-mark", "shape-index", i, m->marks[i], &l);
  }
}

/* Where the texts, the cloud and the bar stand, and which fonts they take. `density` 0: the usual sizes; 1: smaller
 * letters; 2: smaller letters and every text cut to what fits. */
static void build(const text_model *m, int density) {
  lv_obj_t *root = sg_ui_root(), *column, *row, *obj;
  const int d = density ? 1 : 0;
  const lv_font_t *small = sg_ui_font(d, SG_UI_FONT_SMALL), *body = sg_ui_font(d, SG_UI_FONT_TEXT);
  const int32_t w = m->w, h = m->h, edge = sg_ui_px(6), gap = sg_ui_px(4);
  const int32_t lh_small = lv_font_get_line_height(small), lh_body = lv_font_get_line_height(body);
  const int32_t dot = lh_small * 11 / 20 > 4 ? lh_small * 11 / 20 : 4;
  const int32_t bar_h = sg_ui_px(2) > 2 ? sg_ui_px(2) : 2, bar_y = h - edge / 2 - bar_h;
  const int32_t fig_h = m->figure_count ? lh_body + lh_small : 0;
  /* The figures stand clear of the bar: half a label's height at least between them. */
  const int32_t fig_gap = (lh_small + 1) / 2 > gap ? (lh_small + 1) / 2 : gap;
  /* The board's own lines take the top of the screen, a line each; everything else stands below them. On a round
   * display's narrower room each takes as many lines as it needs, so that it is never cut, and the smallest letters
   * when the view has more to say. */
  const lv_font_t *warn = sg_ui_is_round() && density ? sg_ui_font(1, SG_UI_FONT_TINY) : small;
  const int32_t lh_warn = lv_font_get_line_height(warn);
  const int notice_lines[2] = {!m->notices[0][0] ? 0 : sg_ui_is_round() ? lines_of(m->notices[0], warn, w - 2 * edge) : 1,
                               !m->notices[1][0] ? 0 : sg_ui_is_round() ? lines_of(m->notices[1], warn, w - 2 * edge) : 1};
  const int32_t head = (m->notices[0][0] ? notice_lines[0] * lh_warn + gap : 0) + (m->notices[1][0] ? notice_lines[1] * lh_warn + gap : 0);
  const int32_t top = edge + head + lh_small + gap, bottom = m->figure_count ? bar_y - fig_gap - fig_h - gap : bar_y - gap;
  /* The texts take a little over half the width: every sentence of the status fits on two lines of the line's letters
   * (or one size smaller) on the displays this board is made for, and the cloud keeps the rest. */
  const int32_t column_w = w * COLUMN_SHARE / 100 - edge;
  const lv_font_t *line_letters;
  unsigned i;
  sg_ui_clean_root();
  for (i = 0; i < SG_SHAPE_LABELS_MAX; i++) vd.marks[i] = NULL;
  for (i = 0; i < SG_VIEW_SEGMENTS_MAX; i++) vd.fills[i] = NULL;

  /* The cloud first, under everything. */
  if (vd.buf_w != w || vd.buf_h != h || !vd.buf) {
    free(vd.buf);
    vd.buf = calloc((size_t)w * (size_t)h, sizeof *vd.buf);
    vd.buf_w = vd.buf ? w : 0;
    vd.buf_h = vd.buf ? h : 0;
    /* The texts and figures still say the view; the cloud is asked for again at the next layout. Said once, until a
     * cloud is had again, so that a lasting shortage is one line and not one a frame. */
    if (!vd.buf && !vd.cloud_said) fprintf(stderr, "sg: no memory for the cloud of %dx%d; the views are drawn without it\n", (int)w, (int)h);
    vd.cloud_said = vd.buf ? 0 : 1;
    vd.settled = 0;
    vd.clear = 1;
  }
  vd.canvas = NULL;
  if (vd.buf) {
    vd.canvas = lv_canvas_create(root);
    lv_obj_set_user_data(vd.canvas, (void *)(uintptr_t) "cloud");
    lv_obj_set_clickable(vd.canvas, false);
    lv_canvas_set_buffer(vd.canvas, vd.buf, w, h, LV_COLOR_FORMAT_XRGB8888);
    lv_obj_set_pos(vd.canvas, 0, 0);
  }
  vd.band = (box){edge, top, w - edge - 1, bottom};
  vd.cloud = (box){edge + column_w + sg_ui_px(8), top, w - edge - 1, bottom};
  vd.shape_room = vd.cloud;
  vd.listed = 0;

  /* The company's level, and its name. */
  obj = box_obj(root, "dot", level_color(m->level));
  lv_obj_set_size(obj, dot, dot);
  lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_pos(obj, edge, edge + head + (lh_small - dot) / 2);
  obj = text(root, "company-cut", m->company, small, SG_UI_COLOR_DIM, column_w - dot - gap, 1);
  lv_obj_set_pos(obj, edge + dot + gap, edge + head);
  /* The board's own lines, across the whole width, never cut: what they say is read whole or the layout gives way. */
  for (i = 0; i < 2; i++) {
    if (!m->notices[i][0]) continue;
    obj = text(root, "notice", m->notices[i], warn, SG_UI_COLOR_WARN, w - 2 * edge, notice_lines[i]);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(obj, edge, edge + (!sg_ui_is_round() ? (int32_t)i * (lh_warn + gap) : i && m->notices[0][0] ? notice_lines[0] * lh_warn + gap : 0));
  }

  /* The texts, in the middle of the room on the left. */
  column = lv_obj_create(root);
  plain(column);
  lv_obj_set_user_data(column, (void *)(uintptr_t) "texts");
  lv_obj_set_pos(column, edge, top);
  lv_obj_set_size(column, column_w, bottom - top);
  lv_obj_set_flex_flow(column, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(column, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
  lv_obj_set_style_pad_row(column, sg_ui_px(density ? 3 : 4), 0);
  line_letters = line_font(column, m, d, column_w);
  {
    const lv_font_t *eyebrow_letters = sg_ui_display_font(d, SG_UI_FONT_SMALL);
    const int32_t lh_eyebrow = lv_font_get_line_height(eyebrow_letters);
    int eyebrow_lines = 0, line_lines = 0, more_lines = 0;
    if (density >= 2) {
      /* Each text as many lines as it needs, the line three at most and "more" two, then fewer until all fit. */
      int32_t room = bottom - top, row_gap = sg_ui_px(3), need, lh_title = lv_font_get_line_height(line_letters);
      int32_t natural = lines_in(column, m, line_letters, column_w);
      eyebrow_lines = 1;
      line_lines = natural < 1 ? 1 : natural > 3 ? 3 : (int)natural;
      more_lines = m->more[0] ? lines_of(m->more, small, column_w) : 0;
      if (more_lines > 2) more_lines = 2;
      for (;;) {
        need = lh_eyebrow * eyebrow_lines + lh_small * more_lines + lh_title * line_lines + row_gap * (m->more[0] ? 2 : 1);
        if (need <= room) break;
        if (more_lines > 1) more_lines--;
        else if (line_lines > 1) line_lines--;
        else break;
      }
    }
    text(column, density >= 2 ? "eyebrow-cut" : "eyebrow", m->eyebrow, eyebrow_letters, tone_color(m->source, m->tone, 1), column_w, eyebrow_lines);
    the_line(column, m, line_letters, column_w, line_lines);
    if (m->more[0]) text(column, density >= 2 ? "more-cut" : "more", m->more, small, SG_UI_COLOR_DIM, column_w, more_lines);
  }

  /* The figures, value above label, from the left. */
  if (m->figure_count) {
    int32_t each = (w - 2 * edge) / (int32_t)SG_VIEW_FIGURES_MAX;
    row = lv_obj_create(root);
    plain(row);
    lv_obj_set_user_data(row, (void *)(uintptr_t) "figures");
    lv_obj_set_pos(row, edge, bar_y - fig_gap - fig_h);
    lv_obj_set_size(row, w - 2 * edge, fig_h);
    for (i = 0; i < m->figure_count; i++) {
      obj = text(row, density >= 2 ? "figure-value-cut" : "figure-value", m->figures[i].value, body, SG_UI_COLOR_TEXT, each - gap, 1);
      lv_obj_set_pos(obj, (int32_t)i * each, 0);
      obj = text(row, density >= 2 ? "figure-label-cut" : "figure-label", m->figures[i].label, small, SG_UI_COLOR_DIM, each - gap, 1);
      lv_obj_set_pos(obj, (int32_t)i * each, lh_body);
    }
  }

  /* Bodies and a constellation: their names in a list under them. */
  if (m->labels && listed_kind(m->kind)) {
    list_build(root, m, &vd.cloud);
    vd.listed = 1;
  }

  /* How far the turn has gone. */
  if (m->segments) {
    int32_t across = w - 2 * edge, seg_gap = sg_ui_px(3);
    obj = lv_obj_create(root);
    plain(obj);
    lv_obj_set_user_data(obj, (void *)(uintptr_t) "progress");
    lv_obj_set_pos(obj, edge, bar_y);
    lv_obj_set_size(obj, across, bar_h);
    vd.segment_w = (across - (int32_t)(m->segments - 1) * seg_gap) / (int32_t)m->segments;
    for (i = 0; i < m->segments; i++) {
      lv_obj_t *segment = box_obj(obj, "segment", SG_UI_COLOR_BUTTON);
      lv_obj_set_pos(segment, (int32_t)i * (vd.segment_w + seg_gap), 0);
      lv_obj_set_size(segment, vd.segment_w, bar_h);
      vd.fills[i] = box_obj(segment, "segment-fill", SG_UI_COLOR_DIM);
      lv_obj_set_size(vd.fills[i], 0, bar_h);
    }
  }
}

/* ---- every frame ---- */

/* The bodies or nodes at `t` (and a constellation's centre, last): where each stands and how far it reaches, in unit
 * space. Their number. */
typedef struct {
  float x, y, reach;
} centre;
static unsigned centres_of(const sg_view *v, float t, centre *out) {
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  unsigned i, n = sg_shape_labels(v, t, labels);
  for (i = 0; i < n; i++) out[i] = (centre){labels[i].cx, labels[i].cy, labels[i].reach};
  /* The cluster at a constellation's middle (sg_shape.c: 0.2 across). */
  if (v->shape.kind == SG_SHAPE_CONSTELLATION) out[n++] = (centre){0.0f, 0.0f, 0.2f};
  return n;
}

/* How far body or node i reaches across and down on the screen, from the shape's centre, at scales sx, sy and sr. */
static void reach_of(const centre *c, unsigned n, float sx, float sy, float sr, float *x1, float *y1, float *x2, float *y2) {
  unsigned i;
  *x1 = *y1 = 1e30f;
  *x2 = *y2 = -1e30f;
  for (i = 0; i < n; i++) {
    *x1 = fminf(*x1, c[i].x * sx - c[i].reach * sr);
    *x2 = fmaxf(*x2, c[i].x * sx + c[i].reach * sr);
    *y1 = fminf(*y1, c[i].y * sy - c[i].reach * sr);
    *y2 = fmaxf(*y2, c[i].y * sy + c[i].reach * sr);
  }
}

/* Where the shape stands on the screen: the point its origin is drawn at, pixels for one unit across (sx) and down
 * (sy), pixels for one unit of a body's or node's own size (sr), and the room it is drawn in. sx, sy and sr are one
 * scale but for bodies and a constellation, which fill their room: as wide as it, and as tall too, their orbit or
 * spokes drawn up to STRETCH_MAX taller than their own proportions (map_point); the bodies and nodes stay round. */
static void frame_of(const sg_view *v, float *cx, float *cy, float *sx, float *sy, float *sr, box *room) {
  const sg_shape_kind kind = v->shape.kind;
  /* How far each other shape reaches in its unit space; it is drawn as large as its room allows. */
  float ex = SG_SHAPE_X_MAX, ey = SG_SHAPE_Y_MAX, w, h;
  switch (kind) {
    case SG_SHAPE_SPHERE: ex = ey = 1.05f; break;
    case SG_SHAPE_RING: ex = ey = 1.1f; break;
    case SG_SHAPE_ROW: ey = 0.6f; break;
    default: break;
  }
  *room = behind(kind) ? vd.band : vd.listed && listed_kind(kind) ? vd.shape_room : vd.cloud;
  /* A pixel more on each side than a particle reaches: a centre is rounded to a pixel. */
  w = (float)(room->x2 - room->x1) - 2.0f * (float)(PARTICLE_REACH + 1);
  h = (float)(room->y2 - room->y1) - 2.0f * (float)(PARTICLE_REACH + 1);
  *cx = (float)(room->x1 + room->x2) / 2.0f;
  *cy = (float)(room->y1 + room->y2) / 2.0f;
  if (listed_kind(kind)) {
    /* Where the bodies or nodes can be: the nodes where they stand (they stand still) and the middle; the bodies
     * anywhere on their orbit (sg_shape.c: 1.15 by 0.5 round the origin), each as large as the largest. */
    centre c[SG_SHAPE_LABELS_MAX + 1];
    unsigned n = centres_of(v, 0.0f, c), i;
    float x1, y1, x2, y2, s, lo, hi;
    if (kind == SG_SHAPE_BODIES) {
      float own = 0.0f;
      for (i = 0; i < n; i++) own = fmaxf(own, c[i].reach);
      c[0] = (centre){-1.15f, -0.5f, own};
      c[1] = (centre){1.15f, 0.5f, own};
      n = 2;
    }
    reach_of(c, n, 1.0f, 1.0f, 1.0f, &x1, &y1, &x2, &y2);
    s = w / fmaxf(x2 - x1, 1e-3f);
    reach_of(c, n, s, s, s, &x1, &y1, &x2, &y2);
    if (y2 - y1 > h) {
      s *= h / (y2 - y1);
      *sy = s;
    } else {
      /* As tall as the room, by halving: the height grows with sy. */
      lo = s;
      hi = s * STRETCH_MAX;
      for (i = 0; i < 24; i++) {
        const float mid = (lo + hi) / 2.0f;
        reach_of(c, n, s, mid, s, &x1, &y1, &x2, &y2);
        if (y2 - y1 <= h) lo = mid;
        else hi = mid;
      }
      *sy = lo;
    }
    *sx = *sr = fmaxf(s, 0.0f);
    *sy = fmaxf(*sy, 0.0f);
    /* Centred in its room. */
    reach_of(c, n, *sx, *sy, *sr, &x1, &y1, &x2, &y2);
    *cx -= (x1 + x2) / 2.0f;
    *cy -= (y1 + y2) / 2.0f;
    return;
  }
  *sx = fmaxf(fminf(w / (2.0f * ex), h / (2.0f * ey)), 0.0f);
  *sy = *sr = *sx;
}

/*
 * Where point (x, y) of the unit space is on the screen. The shape as a whole is drawn sx across and sy down; a point
 * of a body or node is drawn round where that body or node stands at its own scale sr, so that a body stays round
 * however much taller the orbit is drawn. A point just outside one (a particle of the orbit or a spoke passing by) is
 * taken there gradually, so that nothing jumps.
 */
static void map_point(float x, float y, const centre *c, unsigned n, float cx, float cy, float sx, float sy, float sr, float *ox, float *oy) {
  float gx = cx + x * sx, gy = cy + y * sy, best = 1e30f;
  unsigned i, near = n;
  for (i = 0; i < n; i++) {
    float dx = x - c[i].x, dy = y - c[i].y, d = (dx * dx + dy * dy) / (c[i].reach * c[i].reach);
    if (d < best) {
      best = d;
      near = i;
    }
  }
  if (near < n && best < 1.69f) {
    /* Wholly the body's own within its reach, wholly the orbit's at 1.3 times it, and between them a blend. */
    const float d = sqrtf(best), k = d <= 1.0f ? 1.0f : (1.3f - d) / 0.3f;
    const float lx = cx + c[near].x * sx + (x - c[near].x) * sr, ly = cy + c[near].y * sy + (y - c[near].y) * sr;
    gx += (lx - gx) * k;
    gy += (ly - gy) * k;
  }
  *ox = gx;
  *oy = gy;
}

/* The marks beside the bodies or nodes at `t`: a body's up and to the right of it, a node's out from the middle
 * past it; inside the shape's room whatever happens. Each body's or node's place is kept for the tests. */
static void place_marks(const sg_view *v, float t) {
  centre c[SG_SHAPE_LABELS_MAX + 1];
  float cx, cy, sx, sy, sr;
  unsigned i, n;
  box room;
  vd.shape_count = 0;
  if (!vd.listed || !listed_kind(v->shape.kind)) return;
  frame_of(v, &cx, &cy, &sx, &sy, &sr, &room);
  n = centres_of(v, t, c);
  if (v->shape.kind == SG_SHAPE_CONSTELLATION) n--; /* the middle has no mark */
  for (i = 0; i < n && i < SG_SHAPE_LABELS_MAX; i++) {
    const float bx = cx + c[i].x * sx, by = cy + c[i].y * sy, r = c[i].reach * sr, d = (float)vd.mark_d;
    float ux = 0.70710678f, uy = -0.70710678f, mx, my;
    int32_t x, y, reach = (int32_t)ceilf(r) + PARTICLE_REACH;
    vd.shapes[i] = (box){(int32_t)lroundf(bx) - reach, (int32_t)lroundf(by) - reach, (int32_t)lroundf(bx) + reach, (int32_t)lroundf(by) + reach};
    if (v->shape.kind == SG_SHAPE_CONSTELLATION) {
      const float len = sqrtf((bx - cx) * (bx - cx) + (by - cy) * (by - cy));
      if (len > 1e-3f) {
        ux = (bx - cx) / len;
        uy = (by - cy) / len;
      }
    }
    mx = bx + ux * (r + d * 0.6f) - d / 2.0f;
    my = by + uy * (r + d * 0.6f) - d / 2.0f;
    x = (int32_t)lroundf(mx);
    y = (int32_t)lroundf(my);
    if (x > room.x2 + 1 - vd.mark_d) x = room.x2 + 1 - vd.mark_d;
    if (x < room.x1) x = room.x1;
    if (y > room.y2 + 1 - vd.mark_d) y = room.y2 + 1 - vd.mark_d;
    if (y < room.y1) y = room.y1;
    if (vd.marks[i]) lv_obj_set_pos(vd.marks[i], x, y);
  }
  vd.shape_count = i;
}

/* A box of the root as it stands on the screen (they differ on a round display, where the root is the views'
 * rectangle in the circle). */
static void on_screen(const box *b, int32_t out[4]) {
  lv_area_t at;
  lv_obj_get_coords(sg_ui_root(), &at);
  out[0] = b->x1 + at.x1;
  out[1] = b->y1 + at.y1;
  out[2] = b->x2 + at.x1;
  out[3] = b->y2 + at.y1;
}

int sg_view_shape_box(unsigned k, int32_t out[4]) {
  if (k >= vd.shape_count) return 0;
  on_screen(&vd.shapes[k], out);
  return 1;
}

int sg_view_shape_room(int32_t out[4]) {
  if (!vd.listed) return 0;
  on_screen(&vd.shape_room, out);
  return 1;
}

static void show_progress(unsigned segments, unsigned progress, unsigned index) {
  unsigned i;
  if (progress > 1000) progress = 1000;
  for (i = 0; i < segments && vd.fills[i]; i++) {
    int32_t done = i < index ? vd.segment_w : i > index ? 0 : (int32_t)((int64_t)vd.segment_w * progress / 1000);
    lv_obj_set_width(vd.fills[i], done);
  }
}

/* A lit particle in the front half glows: a bright centre in an edge that fades outwards, half the particle's side
 * on every side of it (a 3x3 dot for a side of 1 or 2, 5x5 for 3 or 4). The edge only ever lightens what is under it,
 * so it never dims a neighbour's centre. */
static void glow_dot(const particle *q, int32_t side, uint32_t c, const box *room) {
  const int32_t reach = (side + 1) / 2, x0 = (int32_t)lroundf(q->x), y0 = (int32_t)lroundf(q->y), w = vd.buf_w;
  int32_t dx, dy;
  for (dy = -reach; dy <= reach; dy++) {
    if (y0 + dy < room->y1 || y0 + dy > room->y2) continue;
    for (dx = -reach; dx <= reach; dx++) {
      const int32_t ring = abs(dx) > abs(dy) ? abs(dx) : abs(dy), part = 256 - 128 * ring / reach;
      uint32_t *px, under, out = 0;
      int32_t shift;
      if (x0 + dx < room->x1 || x0 + dx > room->x2) continue;
      px = &vd.buf[(y0 + dy) * w + x0 + dx];
      under = *px;
      if (!ring) {
        *px = c;
        continue;
      }
      for (shift = 0; shift <= 16; shift += 8) {
        uint32_t mine = (((c >> shift) & 0xFF) * (uint32_t)part) >> 8, theirs = (under >> shift) & 0xFF;
        out |= (mine > theirs ? mine : theirs) << shift;
      }
      *px = out;
    }
  }
}

/* Every pixel of `area` keeps `keep` 256ths of its light: two multiplications a pixel, red and blue in one. A channel
 * at 1 goes to 0, so a trail ends in black, never in a faint stain. */
static void fade(const box *area, uint32_t keep) {
  int32_t x, y;
  for (y = area->y1; y <= area->y2; y++) {
    uint32_t *px = &vd.buf[y * vd.buf_w + area->x1];
    /* No branch: the compiler does several pixels at once. */
    for (x = area->x1; x <= area->x2; x++, px++) {
      const uint32_t c = *px;
      *px = ((((c & 0xFF00FFu) * keep) >> 8) & 0xFF00FFu) | ((((c & 0x00FF00u) * keep) >> 8) & 0x00FF00u);
    }
  }
}

static void draw_cloud(const sg_view *v, float t) {
  const int32_t w = vd.buf_w, h = vd.buf_h;
  /* Pixels for one pixel of a 320x240 display, as the rest of the screen is sized. */
  const float unit = (float)w * 240.0f < (float)h * 320.0f ? (float)w / 320.0f : (float)h / 240.0f;
  const float light = behind(v->shape.kind) ? BEHIND : 1.0f;
  const int snap_color = !vd.settled || vd.last_source != v->source;
  centre c[SG_SHAPE_LABELS_MAX + 1];
  unsigned i, n_centres = 0;
  float cx, cy, sx, sy, sr, k, dt = t - vd.last_t;
  box room;
  lv_area_t changed;
  if (!vd.buf || !vd.canvas) return;
  frame_of(v, &cx, &cy, &sx, &sy, &sr, &room);
  if (listed_kind(v->shape.kind)) n_centres = centres_of(v, t, c);
  /* A frame's worth of time when the clock says nothing useful. */
  if (!(dt > 0.0f && dt <= 0.5f)) dt = 1.0f / FPS;
  /* As much of the way as the time since the last frame is worth. */
  k = vd.settled ? 1.0f - powf(1.0f - EASE, dt * FPS) : 1.0f;
  /* The trails: the screen goes black when the view starts afresh, when the screen was another's, and when the source
   * changes (a local view never shows a service view's trail); otherwise what was drawn fades. */
  if (!vd.settled || vd.clear || vd.last_source != v->source) {
    memset(vd.buf, 0, (size_t)w * (size_t)h * sizeof *vd.buf);
    vd.clear = 0;
    vd.dirty = (box){0, 0, -1, -1};
    changed = (lv_area_t){0, 0, w - 1, h - 1};
  } else {
    if (vd.dirty.x2 >= vd.dirty.x1) fade(&vd.dirty, (uint32_t)fminf(255.0f, roundf(256.0f * powf(TRAIL_KEEP, dt * FPS))));
    changed = (lv_area_t){vd.dirty.x1, vd.dirty.y1, vd.dirty.x2, vd.dirty.y2};
  }
  /* This frame's room, kept until the screen is black again: its trails fade wherever the shape moves next. */
  if (vd.dirty.x2 < vd.dirty.x1) vd.dirty = room;
  else vd.dirty = (box){vd.dirty.x1 < room.x1 ? vd.dirty.x1 : room.x1, vd.dirty.y1 < room.y1 ? vd.dirty.y1 : room.y1,
                        vd.dirty.x2 > room.x2 ? vd.dirty.x2 : room.x2, vd.dirty.y2 > room.y2 ? vd.dirty.y2 : room.y2};
  if (changed.x2 >= changed.x1) {
    changed.x1 = changed.x1 < room.x1 ? changed.x1 : room.x1;
    changed.y1 = changed.y1 < room.y1 ? changed.y1 : room.y1;
    changed.x2 = changed.x2 > room.x2 ? changed.x2 : room.x2;
    changed.y2 = changed.y2 > room.y2 ? changed.y2 : room.y2;
  } else {
    changed = (lv_area_t){room.x1, room.y1, room.x2, room.y2};
  }
  for (i = 0; i < SG_VIEW_PARTICLES; i++) {
    sg_point pt;
    particle *q = &vd.p[i];
    uint32_t col;
    float depth, glow, px, py;
    int32_t x, y, s, xx, yy;
    sg_shape_point(v, i, SG_VIEW_PARTICLES, t, &pt);
    /* Nearer is brighter: from full light at the front to a little over half at the back. */
    depth = 1.0f - 0.45f * (pt.z + SG_SHAPE_Z_MAX) / (2.0f * SG_SHAPE_Z_MAX);
    glow = light * depth * (pt.lit ? 1.0f : v->source == SG_VIEW_LOCAL ? 0.8f : DIM);
    col = tone_color(v->source, pt.tone, pt.lit);
    if (snap_color) {
      q->r = (float)((col >> 16) & 0xFF) * glow;
      q->g = (float)((col >> 8) & 0xFF) * glow;
      q->b = (float)(col & 0xFF) * glow;
    } else {
      q->r += ((float)((col >> 16) & 0xFF) * glow - q->r) * k;
      q->g += ((float)((col >> 8) & 0xFF) * glow - q->g) * k;
      q->b += ((float)(col & 0xFF) * glow - q->b) * k;
    }
    map_point(pt.x, pt.y, c, n_centres, cx, cy, sx, sy, sr, &px, &py);
    q->x += (px - q->x) * k;
    q->y += (py - q->y) * k;
    q->side += (pt.size * unit * 0.55f - q->side) * k;
    s = (int32_t)lroundf(q->side);
    s = s < 1 ? 1 : s > 4 ? 4 : s;
    x = (int32_t)lroundf(q->x) - s / 2;
    y = (int32_t)lroundf(q->y) - s / 2;
    col = ((uint32_t)lroundf(q->r) << 16) | ((uint32_t)lroundf(q->g) << 8) | (uint32_t)lroundf(q->b);
    if (pt.lit && pt.z < 0.0f) {
      glow_dot(q, s, col, &room);
      continue;
    }
    for (yy = y; yy < y + s; yy++) {
      if (yy < room.y1 || yy > room.y2) continue;
      for (xx = x; xx < x + s; xx++) {
        if (xx < room.x1 || xx > room.x2) continue;
        vd.buf[yy * w + xx] = col;
      }
    }
  }
  vd.settled = 1;
  vd.last_t = t;
  vd.last_source = v->source;
  /* Only what changed is drawn again: outside every room the cloud has been in, the canvas stays black. The rooms are
   * on the canvas; LVGL takes the area on the screen (they differ on a round display, where the canvas is the views'
   * rectangle in the circle). */
  {
    lv_area_t at;
    lv_obj_get_coords(vd.canvas, &at);
    lv_area_move(&changed, at.x1, at.y1);
  }
  lv_obj_invalidate_area(vd.canvas, &changed);
}

/* ---- a round display: the dial ----
 *
 * On a round display a view is a dial, after Maylo Quota Dial (see the notice at the top of this file): ticks around
 * the bezel; a thick gauge along the edge with its gap at the bottom; the view's short name in capitals above the
 * middle; under it a large number in seven-segment digits, or the line itself when it holds no number; one small line
 * under that; the turn as a row of short pills at the bottom. Bodies and a constellation are bars instead of the
 * number. No particles: the canvas is never made on a round display. Every length is Maylo's on a circle 360 across,
 * as many more as the circle is larger. */

/* The gauge: from DIAL_FROM degrees (clockwise from three o'clock, y downwards), DIAL_SPAN degrees round; Maylo's
 * 0.77 pi and 1.46 pi. */
#define DIAL_FROM 139
#define DIAL_SPAN 263
#define DIAL_R 147
#define DIAL_W 11
/* The thin ring inside it (Maylo's second ring): a stream's peak. */
#define DIAL_INNER_R 132
#define DIAL_INNER_W 4
/* The ticks: 60, every fifth longer. */
#define TICK_OUT 173
#define TICK_IN 168
#define TICK_IN_LONG 162
/* What stands inside the gauge stays within this radius: every view has a gauge or an edge ring there. The pills of
 * the turn stand in the gauge's gap at the foot, within the ticks. */
#define DIAL_ROOM_GAUGE 134
#define DIAL_ROOM_OPEN 156
/* A view whose gauge says no fill (a horizon, bodies): a thin ring in the view's own colour on the gauge's line,
 * quieter than a fill (spec/device.md 10.3: a view is drawn in its tone, a local view in blue). */
#define DIAL_EDGE_R 143
#define DIAL_EDGE_W 3
#define DIAL_EDGE_OPA 150
/* The large digits: a cell 36 wide and 55 high, 40 apart (Maylo's Dial::number). */
#define DIGIT_W 36
#define DIGIT_H 55
#define DIGIT_GAP 4
#define DIGIT_SEG 5
/* The rows the parts stand on, on a circle 360 across. */
/* The status dot: in the upper left quarter, between the title and the gauge; the "!" across from it. Both well
 * inside the thin ring a stream's peak runs on (DIAL_INNER_R less its width and the peak's point), so that the peak
 * never meets either, wherever it stands. */
#define ROW_DOT_ANGLE 242
#define ROW_DOT_R 108
#define ROW_TITLE 98
#define ROW_DIGITS 130
#define ROW_PAGES 290
/* The ink of the digits, and the soft colour of the title and the small line: a white and greys with no colour in
 * them, which say nothing of a level (a grey with blue in it would be taken for the owner's blue, 10.3). */
#define DIAL_INK 0xF4F4F4
#define DIAL_SOFT 0xBDBDBD
#define DIAL_TICK 0xC4C4C4
/* The pills of the turn: Maylo's 10 by 4, here a little larger so that the one that is turning can be seen to fill. */
#define PILL_W 14
#define PILL_H 5
#define PILL_GAP 6

/* A hue as the dial draws it: dark at the start of a gauge or the foot of a bar, light at its end. One hue: a gauge
 * goes from dark to light in its own colour, never through another (spec/device.md 10.3). */
typedef struct {
  uint32_t dark, light;
} hue;

static hue hue_of(sg_view_source source, sg_tone tone) {
  if (source == SG_VIEW_LOCAL) return (hue){COLOR_LOCAL_DARK, TEXT_LOCAL};
  switch (tone) {
    case SG_TONE_CALM: return (hue){0x1C7A52, 0x62E0A0};
    case SG_TONE_ATTENTION: return (hue){0xA86A0C, 0xF7C258};
    case SG_TONE_CRITICAL: return (hue){0xA0261E, 0xFF7E70};
    default: return (hue){0x5A5A5A, 0xB4B4B4};
  }
}

static uint32_t mix_rgb(uint32_t a, uint32_t b, float t) {
  int i;
  uint32_t out = 0;
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  for (i = 0; i < 3; i++) {
    const int sh = 16 - 8 * i, x = (int)((a >> sh) & 255), y = (int)((b >> sh) & 255);
    out |= (uint32_t)(x + (int)lroundf((float)(y - x) * t)) << sh;
  }
  return out;
}

/* What the dial draws on the root beneath its children, kept for the draw hook. */
typedef enum { GAUGE_NONE, GAUGE_FILL, GAUGE_PARTS, GAUGE_EDGE } gauge_kind;
#define DIAL_PARTS_MAX (SG_VIEW_NODES_MAX > SG_VIEW_STEPS_MAX ? SG_VIEW_NODES_MAX : SG_VIEW_STEPS_MAX)
static struct {
  int on, hooked;
  gauge_kind gauge;
  hue fill_hue, track_hue;
  unsigned fill;             /* GAUGE_FILL: 0..100 */
  int peak;                  /* a stream's peak, 0..100; -1: none */
  hue peak_hue;
  unsigned parts;            /* GAUGE_PARTS: that many arcs, each its share of the span */
  float share[DIAL_PARTS_MAX];
  hue part_hue[DIAL_PARTS_MAX];
  uint8_t part_lit[DIAL_PARTS_MAX];
  /* The large number: its characters, its scale, and the colour of its signs. */
  char digits[16];
  float digit_k;
  uint32_t accent;
} dial;

/* A model of what the dial shows: the texts, and the numbers of the shape that the gauge and the bars draw. */
typedef struct {
  text_model t;
  uint8_t fill, peak, count;
  uint8_t steps[SG_VIEW_STEPS_MAX];
  uint16_t counts[SG_VIEW_NODES_MAX];
  uint8_t node_tones[SG_VIEW_NODES_MAX];
  uint8_t body_fills[SG_VIEW_BODIES_MAX], body_sizes[SG_VIEW_BODIES_MAX];
  int dev_mark;
} dial_model;

static int dev_mark_on;
/* 1: what the dial last built ran into the turn's pills (a notice of 9.5 above the title pushed it down): the next
 * density is tried. */
static int dial_crowded;

void sg_view_set_dev_mark(int on) { dev_mark_on = on ? 1 : 0; }

static int32_t dpx(int32_t side, float n) { return (int32_t)lroundf(n * (float)side / 360.0f); }

/* How wide a band from y1 to y2 (rows of the root, a square `side` across) is inside a circle of radius `r` about its
 * centre. */
static int32_t band_w(int32_t side, int32_t y1, int32_t y2, int32_t r) {
  /* The narrowest row of the band is the one furthest from the centre. */
  const int32_t c = side / 2, dy = abs(y1 - c) > abs(y2 - c) ? abs(y1 - c) : abs(y2 - c);
  const int64_t h = (int64_t)r * r - (int64_t)dy * dy;
  return h > 0 ? 2 * (int32_t)sqrtf((float)h) : 0;
}

/* The point at `deg` degrees and radius `r` about the centre of `a`. */
static lv_point_t at_angle(const lv_area_t *a, float deg, float r) {
  const float rad = deg * 3.14159265f / 180.0f;
  const int32_t cx = (a->x1 + a->x2 + 1) / 2, cy = (a->y1 + a->y2 + 1) / 2;
  return (lv_point_t){cx + (int32_t)lroundf(cosf(rad) * r), cy + (int32_t)lroundf(sinf(rad) * r)};
}

static void disc(lv_layer_t *layer, lv_point_t c, int32_t d, uint32_t color, lv_opa_t opa) {
  lv_draw_rect_dsc_t r;
  lv_area_t a = {c.x - d / 2, c.y - d / 2, c.x - d / 2 + d - 1, c.y - d / 2 + d - 1};
  lv_draw_rect_dsc_init(&r);
  r.radius = LV_RADIUS_CIRCLE;
  r.bg_color = lv_color_hex(color);
  r.bg_opa = opa;
  lv_draw_rect(layer, &r, &a);
}

/* An arc of the gauge from `from` degrees, `span` degrees round, its colour from h.dark to h.light along the way, with
 * round ends. Drawn in pieces of a few degrees, each one colour; the ends are discs. */
static void gauge_arc(lv_layer_t *layer, const lv_area_t *a, float from, float span, int32_t r, int32_t w, hue h, lv_opa_t opa) {
  const int32_t cx = (a->x1 + a->x2 + 1) / 2, cy = (a->y1 + a->y2 + 1) / 2;
  int pieces = (int)ceilf(span / 3.0f), i;
  lv_draw_arc_dsc_t d;
  if (span <= 0.0f) return;
  /* One colour: one arc, with round ends of its own (pieces would overlap, and show it where they are see-through). */
  if (h.dark == h.light) pieces = 1;
  if (pieces < 1) pieces = 1;
  lv_draw_arc_dsc_init(&d);
  d.center.x = cx;
  d.center.y = cy;
  d.radius = (uint16_t)(r + w / 2);
  d.width = w;
  d.opa = opa;
  for (i = 0; i < pieces; i++) {
    const float s = from + span * (float)i / (float)pieces, e = from + span * (float)(i + 1) / (float)pieces;
    d.color = lv_color_hex(mix_rgb(h.dark, h.light, pieces > 1 ? (float)i / (float)(pieces - 1) : 1.0f));
    /* Whole degrees; each piece reaches a degree into the next, so that no seam shows between two. */
    d.start_angle = (lv_value_precise_t)(int32_t)floorf(s);
    d.end_angle = (lv_value_precise_t)(int32_t)ceilf(e + (i + 1 < pieces ? 1.0f : 0.0f));
    if (d.end_angle <= d.start_angle) d.end_angle = d.start_angle + 1;
    d.rounded = h.dark == h.light;
    lv_draw_arc(layer, &d);
  }
  if (h.dark == h.light) return;
  disc(layer, at_angle(a, from, (float)r), w, h.dark, opa);
  disc(layer, at_angle(a, from + span, (float)r), w, h.light, opa);
}

static void dial_paint(lv_event_t *e) {
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_obj_t *root = lv_event_get_target(e);
  lv_area_t a;
  int32_t side;
  int i;
  if (!dial.on) return;
  lv_obj_get_coords(root, &a);
  side = lv_area_get_width(&a);
  /* The ticks. */
  for (i = 0; i < 60; i++) {
    lv_draw_line_dsc_t l;
    const int long_one = i % 5 == 0;
    lv_point_t p1 = at_angle(&a, (float)i * 6.0f, (float)dpx(side, long_one ? TICK_IN_LONG : TICK_IN)), p2 = at_angle(&a, (float)i * 6.0f, (float)dpx(side, TICK_OUT));
    lv_draw_line_dsc_init(&l);
    l.p1.x = p1.x;
    l.p1.y = p1.y;
    l.p2.x = p2.x;
    l.p2.y = p2.y;
    l.width = long_one ? dpx(side, 2) : 1;
    l.color = lv_color_hex(DIAL_TICK);
    l.opa = long_one ? 150 : 70;
    lv_draw_line(layer, &l);
  }
  if (dial.gauge == GAUGE_NONE) return;
  if (dial.gauge == GAUGE_EDGE) {
    gauge_arc(layer, &a, DIAL_FROM, DIAL_SPAN, dpx(side, DIAL_EDGE_R), dpx(side, DIAL_EDGE_W), (hue){dial.track_hue.light, dial.track_hue.light},
              DIAL_EDGE_OPA);
    return;
  }
  {
    const int32_t r = dpx(side, DIAL_R), w = dpx(side, DIAL_W);
    /* The track, faint, in the view's own hue: the whole of what the gauge can show. */
    gauge_arc(layer, &a, DIAL_FROM, DIAL_SPAN, r, w, (hue){dial.track_hue.light, dial.track_hue.light}, 46);
    if (dial.gauge == GAUGE_FILL) {
      if (dial.peak >= 0) {
        /* A stream's highest: the thin ring inside, to the peak, ending in a bright point. */
        const float span = (float)DIAL_SPAN * (float)dial.peak / 100.0f;
        const int32_t ri = dpx(side, DIAL_INNER_R), wi = dpx(side, DIAL_INNER_W);
        gauge_arc(layer, &a, DIAL_FROM, DIAL_SPAN, ri, wi, (hue){dial.peak_hue.light, dial.peak_hue.light}, 30);
        if (dial.peak > 0) {
          gauge_arc(layer, &a, DIAL_FROM, span, ri, wi, dial.peak_hue, LV_OPA_COVER);
          disc(layer, at_angle(&a, DIAL_FROM + span, (float)ri), wi * 2 + 1, dial.peak_hue.light, LV_OPA_COVER);
        }
      }
      if (dial.fill > 0) gauge_arc(layer, &a, DIAL_FROM, (float)DIAL_SPAN * (float)dial.fill / 100.0f, r, w, dial.fill_hue, LV_OPA_COVER);
    } else {
      /* Parts: each its share of the span, a few degrees apart. */
      const float gap = dial.parts > 1 ? 5.0f : 0.0f, usable = (float)DIAL_SPAN - gap * (float)(dial.parts - 1);
      float from = DIAL_FROM;
      unsigned k;
      for (k = 0; k < dial.parts; k++) {
        const float span = usable * dial.share[k];
        if (dial.part_lit[k]) gauge_arc(layer, &a, from, span, r, w, dial.part_hue[k], LV_OPA_COVER);
        else gauge_arc(layer, &a, from, span, r, w, (hue){dial.part_hue[k].dark, dial.part_hue[k].dark}, 110);
        from += span + gap;
      }
    }
  }
}

/* The seven segments of a digit, Maylo's bits: 1 top, 2 upper right, 4 lower right, 8 bottom, 16 lower left, 32
 * upper left, 64 middle. */
static const uint8_t seven[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};

/* How wide a character of the number is, unscaled. */
static float glyph_w(char c) {
  if (c >= '0' && c <= '9') return DIGIT_W;
  if (c == '%') return 24;
  if (c == '+') return 30;
  return 9; /* '.' ',' */
}

static float number_w(const char *s) {
  float w = 0;
  size_t i;
  for (i = 0; s[i]; i++) w += glyph_w(s[i]) + (i ? DIGIT_GAP : 0);
  return w;
}

static void seg(lv_layer_t *layer, float x, float y, float w, float h, float k, uint32_t color) {
  lv_draw_rect_dsc_t r;
  lv_area_t a = {(int32_t)lroundf(x), (int32_t)lroundf(y), (int32_t)lroundf(x + w * k) - 1, (int32_t)lroundf(y + h * k) - 1};
  lv_draw_rect_dsc_init(&r);
  r.radius = (int32_t)lroundf(2.0f * k);
  r.bg_color = lv_color_hex(color);
  r.bg_opa = LV_OPA_COVER;
  lv_draw_rect(layer, &r, &a);
}

/* A ring for the percent sign. */
static void ring(lv_layer_t *layer, float x, float y, float d, float k, uint32_t color) {
  lv_draw_rect_dsc_t r;
  lv_area_t a = {(int32_t)lroundf(x), (int32_t)lroundf(y), (int32_t)lroundf(x + d * k) - 1, (int32_t)lroundf(y + d * k) - 1};
  lv_draw_rect_dsc_init(&r);
  r.radius = LV_RADIUS_CIRCLE;
  r.bg_opa = LV_OPA_TRANSP;
  r.border_color = lv_color_hex(color);
  r.border_width = (int32_t)lroundf(3.0f * k) > 1 ? (int32_t)lroundf(3.0f * k) : 1;
  r.border_opa = LV_OPA_COVER;
  lv_draw_rect(layer, &r, &a);
}

/* The number, drawn on its own object: its segments as Maylo draws them (Dial::number), the signs around it in the
 * view's colour. */
static void number_paint(lv_event_t *e) {
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_obj_t *obj = lv_event_get_target(e);
  const float k = dial.digit_k, S = DIGIT_SEG;
  lv_area_t a;
  float x;
  size_t i;
  lv_obj_get_coords(obj, &a);
  x = (float)a.x1;
  for (i = 0; dial.digits[i]; i++) {
    const char c = dial.digits[i];
    const float y = (float)a.y1;
    if (c >= '0' && c <= '9') {
      const uint8_t bits = seven[c - '0'];
      if (bits & 1) seg(layer, x + 5 * k, y, 26, S, k, DIAL_INK);
      if (bits & 2) seg(layer, x + 30 * k, y + 4 * k, S, 22, k, DIAL_INK);
      if (bits & 4) seg(layer, x + 30 * k, y + 29 * k, S, 22, k, DIAL_INK);
      if (bits & 8) seg(layer, x + 5 * k, y + 50 * k, 26, S, k, DIAL_INK);
      if (bits & 16) seg(layer, x + 1 * k, y + 29 * k, S, 22, k, DIAL_INK);
      if (bits & 32) seg(layer, x + 1 * k, y + 4 * k, S, 22, k, DIAL_INK);
      if (bits & 64) seg(layer, x + 5 * k, y + 25 * k, 26, S, k, DIAL_INK);
    } else if (c == '%') {
      /* Smaller than a digit and lower, as Maylo's: two rings and a stroke between them. */
      lv_draw_line_dsc_t l;
      ring(layer, x + 1 * k, y + 18 * k, 9, k, dial.accent);
      ring(layer, x + 14 * k, y + 37 * k, 9, k, dial.accent);
      lv_draw_line_dsc_init(&l);
      l.p1.x = (lv_value_precise_t)lroundf(x + 21 * k);
      l.p1.y = (lv_value_precise_t)lroundf(y + 17 * k);
      l.p2.x = (lv_value_precise_t)lroundf(x + 3 * k);
      l.p2.y = (lv_value_precise_t)lroundf(y + 46 * k);
      l.width = (int32_t)lroundf(3.0f * k) > 1 ? (int32_t)lroundf(3.0f * k) : 1;
      l.round_start = l.round_end = 1;
      l.color = lv_color_hex(dial.accent);
      lv_draw_line(layer, &l);
    } else if (c == '+') {
      seg(layer, x + 4 * k, y + 25 * k, 22, S, k, dial.accent);
      seg(layer, x + 12.5f * k, y + 16.5f * k, S, 22, k, dial.accent);
    } else if (c == ',') {
      /* A comma, not a full stop: its square higher, and a tail from it down to the foot ("12,5" in Turkish). */
      seg(layer, x + 2 * k, y + 43 * k, S, S, k, DIAL_INK);
      seg(layer, x + 3 * k, y + 47 * k, 3, 8, k, DIAL_INK);
    } else {
      seg(layer, x + 2 * k, y + 50 * k, S, S, k, DIAL_INK);
    }
    x += (glyph_w(c) + DIGIT_GAP) * k;
  }
}

/* The number in `s` that the dial can draw: digits, at most one percent sign at either end, at most one '+' before
 * them and '.' or ',' between them; 0 when there is none, or anything else. */
static int drawable_number(const char *s, char *out, size_t cap) {
  size_t i, n = 0;
  int digits = 0, pct = 0;
  for (i = 0; s[i]; i++) {
    const char c = s[i];
    if (c == ' ' && (i == 0 || !s[i + 1])) continue;
    if (c >= '0' && c <= '9') digits++;
    else if (c == '%') {
      if (pct++ || (digits && s[i + 1])) return 0;
    } else if (c == '+') {
      if (digits) return 0;
    } else if (c == '.' || c == ',') {
      if (!digits || !(s[i + 1] >= '0' && s[i + 1] <= '9')) return 0;
    } else {
      return 0;
    }
    if (n + 1 >= cap) return 0;
    out[n++] = c;
  }
  out[n] = 0;
  return digits > 0 && digits <= 4;
}

/* The view's short name in capitals: Turkish casing in Turkish (i -> İ, ı -> I), the plain one otherwise. Only the
 * letters a view's language has are raised; anything else is copied as it is. */
static void caps(char *out, size_t cap, const char *in, sg_lang lang) {
  size_t i = 0, o = 0;
  while (in[i] && o + 3 < cap) {
    const unsigned char c = (unsigned char)in[i], d = (unsigned char)in[i + 1];
    if (c == 'i' && lang == SG_LANG_TR) {
      out[o++] = (char)0xC4;
      out[o++] = (char)0xB0;
      i++;
    } else if (c >= 'a' && c <= 'z') {
      out[o++] = (char)(c - 32);
      i++;
    } else if (c == 0xC4 && d == 0xB1) { /* ı */
      out[o++] = 'I';
      i += 2;
    } else if (c == 0xC3 && (d == 0xA7 || d == 0xB6 || d == 0xBC || d == 0xA2 || d == 0xAE || d == 0xBB)) { /* ç ö ü â î û */
      out[o++] = (char)c;
      out[o++] = (char)(d - 0x20);
      i += 2;
    } else if ((c == 0xC4 && d == 0x9F) || (c == 0xC5 && d == 0x9F)) { /* ğ ş */
      out[o++] = (char)c;
      out[o++] = (char)(d - 1);
      i += 2;
    } else {
      out[o++] = (char)in[i++];
    }
  }
  out[o] = 0;
}

/* The line without its emphasised part, the spaces closed up; "" when nothing is left. */
static void line_rest(const text_model *m, char *out, size_t cap) {
  const size_t a = byte_of(m->line, m->mark_start), b = byte_of(m->line, (unsigned)m->mark_start + m->mark_len);
  size_t i, o = 0;
  int space = 1;
  for (i = 0; m->line[i] && o + 1 < cap; i++) {
    if (i >= a && i < b) continue;
    if (m->line[i] == ' ') {
      if (space) continue;
      space = 1;
    } else {
      space = 0;
    }
    out[o++] = m->line[i];
  }
  while (o && out[o - 1] == ' ') o--;
  out[o] = 0;
}

/* 1 when the emphasised part of the line stands as words of its own, so that taking it out leaves a sentence: a
 * space or the line's end on either side of it, or a comma or a full stop after it that ends the number ("7 gecenin
 * *6*'sı" is not: its ending would be left behind; neither is "*%15*,5 dolu": its decimals would be). */
static int rest_ok(const text_model *m) {
  const size_t a = byte_of(m->line, m->mark_start), b = byte_of(m->line, (unsigned)m->mark_start + m->mark_len);
  const char after = m->line[b];
  if (!m->mark_len || (a && m->line[a - 1] != ' ')) return 0;
  /* A comma or a full stop that a digit follows carries the number on ("*%15*,5", "*15*.5%"): what the line holds is
   * not the emphasised part. */
  if ((after == ',' || after == '.') && m->line[b + 1] >= '0' && m->line[b + 1] <= '9') return 0;
  return !after || after == ' ' || after == ',' || after == '.';
}

/* 1 when the emphasised part of the line is only part of a number: a digit, or a comma or a full stop with a digit
 * beyond it, touches it on either side ("*15*.5", "1.*5*", "*1*5"), or a sign of the number does, left outside the
 * emphasis: a minus or a plus before it, a percent sign before it (Turkish) or after it ("-*5* °C", "%*40*",
 * "*12*% used"). Such a part is never the large number: a large "15" over "15.5 GB free", or "5" over "-5 °C", says
 * what the line does not. An emphasis that holds its sign ("*+5* °C", "*12%* used") is the whole number. */
static int mark_in_number(const text_model *m) {
  const size_t a = byte_of(m->line, m->mark_start), b = byte_of(m->line, (unsigned)m->mark_start + m->mark_len);
  const char *l = m->line;
#define DIGIT(c) ((c) >= '0' && (c) <= '9')
  if (a && (l[a - 1] == '-' || l[a - 1] == '+' || l[a - 1] == '%')) return 1;
  /* After it: a percent sign or a plus ("*12*% used", "*12*+ users"), or a dash that opens a range
   * ("*5*-10 minutes"): the mark is one end of a number or of a range, not the number. */
  if (l[b] == '%' || l[b] == '+' || (l[b] == '-' && l[b + 1] >= '0' && l[b + 1] <= '9')) return 1;
  if (a && (DIGIT(l[a - 1]) || ((l[a - 1] == ',' || l[a - 1] == '.') && a > 1 && DIGIT(l[a - 2])))) return 1;
  if (DIGIT(l[b]) || ((l[b] == ',' || l[b] == '.') && DIGIT(l[b + 1]))) return 1;
#undef DIGIT
  return 0;
}

/* The figures on one line, "7 watched / 7 reachable", or `more`: whichever fits on one line of `font` within `w`
 * (figures first); 0 when neither does. */
static int one_small_line(const text_model *m, const lv_font_t *font, int32_t w, char *out, size_t cap) {
  unsigned i;
  out[0] = 0;
  for (i = 0; i < m->figure_count; i++) {
    const size_t n = strlen(out);
    snprintf(out + n, cap - n, "%s%s %s", i ? " / " : "", m->figures[i].value, m->figures[i].label);
  }
  if (out[0] && width_of(out, font) <= w) return 1;
  if (m->more[0] && width_of(m->more, font) <= w) {
    snprintf(out, cap, "%s", m->more);
    return 1;
  }
  out[0] = 0;
  return 0;
}

/* A label centred on the root at row y, `w` wide, at most `lines` lines (0: as many as it needs). */
static lv_obj_t *centred_text(lv_obj_t *root, const char *name, const char *value, const lv_font_t *font, uint32_t color, int32_t side, int32_t y, int32_t w, int lines) {
  lv_obj_t *obj = text(root, name, value, font, color, w, lines);
  lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(obj, (side - w) / 2, y);
  return obj;
}

/* The line, centred, its emphasised part in its colour: `width` wide, at most `lines` lines. Its height. */
static int32_t centred_line(lv_obj_t *root, const text_model *m, const lv_font_t *font, int32_t side, int32_t y, int32_t width, int lines, int cut) {
  lv_obj_t *obj = the_line(root, m, font, width, cut ? lines : 0);
  int32_t h;
  lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
  lv_spangroup_refresh(obj);
  h = lv_spangroup_get_expand_height(obj, width);
  lv_obj_set_pos(obj, (side - width) / 2, y);
  return h;
}

/* How much of `len` pixels a share of `part` in `whole` fills: in proportion, rounded, and a pixel at least for any
 * share above none. */
static int32_t filled(int32_t len, unsigned part, unsigned whole) {
  int32_t f;
  if (!whole || !part) return 0;
  if (part > whole) part = whole;
  f = (int32_t)(((int64_t)len * part + whole / 2) / whole);
  return f < 1 ? 1 : f;
}

/* A vertical bar: its track and its fill from the foot, in its hue, `part` of `whole` of its height, in proportion;
 * its corners no rounder than the fill is high. */
static void bar(lv_obj_t *root, int32_t x, int32_t y, int32_t w, int32_t h, unsigned part, unsigned whole, hue hh) {
  lv_obj_t *track = box_obj(root, "bar", hh.light), *in;
  const int32_t f = filled(h, part, whole);
  lv_obj_set_style_bg_opa(track, 40, 0);
  lv_obj_set_style_radius(track, w / 3, 0);
  lv_obj_set_pos(track, x, y);
  lv_obj_set_size(track, w, h);
  if (f == 0) return;
  in = box_obj(root, "bar-fill", hh.light);
  lv_obj_set_style_radius(in, w / 3 < f / 2 ? w / 3 : f / 2, 0);
  lv_obj_set_style_bg_grad_color(in, lv_color_hex(hh.dark), 0);
  lv_obj_set_style_bg_grad_dir(in, LV_GRAD_DIR_VER, 0);
  lv_obj_set_pos(in, x, y + h - f);
  lv_obj_set_size(in, w, f);
}

/* A horizontal bar in a row of a list: as bar(), lying down, filled from the left. */
static void hbar(lv_obj_t *root, int32_t x, int32_t y, int32_t w, int32_t h, unsigned part, unsigned whole, hue hh) {
  lv_obj_t *track = box_obj(root, "bar", hh.light), *in;
  const int32_t f = filled(w, part, whole);
  lv_obj_set_style_bg_opa(track, 40, 0);
  lv_obj_set_style_radius(track, h / 2, 0);
  lv_obj_set_pos(track, x, y);
  lv_obj_set_size(track, w, h);
  if (f == 0) return;
  in = box_obj(root, "bar-fill", hh.light);
  lv_obj_set_style_radius(in, h / 2 < f / 2 ? h / 2 : f / 2, 0);
  /* From the dark left to the light end. */
  lv_obj_set_style_bg_color(in, lv_color_hex(hh.dark), 0);
  lv_obj_set_style_bg_grad_color(in, lv_color_hex(hh.light), 0);
  lv_obj_set_style_bg_grad_dir(in, LV_GRAD_DIR_HOR, 0);
  lv_obj_set_pos(in, x, y);
  lv_obj_set_size(in, f, h);
}

/* The screens took the root, or the dial is built again: nothing of it is drawn until it is. */
static void dial_gone(lv_event_t *e) {
  (void)e;
  dial.on = 0;
}

/* The hue of body or node k's bar: a body's its fill's, a node's its own tone's (a service view), or the view's. */
static hue bar_hue(const text_model *m, const sg_view *v, unsigned k) {
  if (m->kind == SG_SHAPE_BODIES) return hue_of(m->source, sg_view_fill_tone(v, v->shape.bodies[k].fill));
  return hue_of(m->source, v->source == SG_VIEW_SERVICE && v->shape.nodes[k].tone >= SG_TONE_CALM ? v->shape.nodes[k].tone : sg_view_fill_tone(v, 0));
}

/* Bodies or a constellation as bars, from row `y1` to `y2`, inside radius `r`: up to three standing side by side,
 * each its value over it and its name under it (Maylo's overview); four or more as a table, a row each, its name, a
 * bar lying down and its value. A constellation's bars are its counts against the largest. */
static void dial_bars(lv_obj_t *root, const text_model *m, const sg_view *v, int32_t side, int32_t y1, int32_t y2, int32_t r) {
  const unsigned n = m->labels;
  unsigned i, top = 1;
  if (m->kind == SG_SHAPE_CONSTELLATION)
    for (i = 0; i < n; i++)
      if (v->shape.nodes[i].count > top) top = v->shape.nodes[i].count;
  if (n <= 3) {
    const lv_font_t *value_f = sg_ui_display_font(0, SG_UI_FONT_SMALL);
    /* The columns as wide as the circle lets them be at the names' row, the lowest and so the narrowest: the outer
     * ones' names stay inside radius `r`, off the gauge. */
    const int32_t half = band_w(side, y2 - lv_font_get_line_height(sg_ui_font(0, SG_UI_FONT_SMALL)), y2, r) / 2 - dpx(side, 4);
    const int32_t most = n == 2 ? half + dpx(side, 3) : (2 * half + dpx(side, 6)) / 3, want = n == 2 ? dpx(side, 110) : dpx(side, 92);
    const int32_t pitch = want < most ? want : most;
    const int32_t col_w = n == 1 ? (dpx(side, 180) < 2 * half ? dpx(side, 180) : 2 * half) : pitch - dpx(side, 6);
    const int32_t lh_v = lv_font_get_line_height(value_f);
    const int32_t bar_y = y1 + lh_v + dpx(side, 4);
    const lv_font_t *name_f = sg_ui_font(0, SG_UI_FONT_SMALL);
    unsigned step;
    int32_t lh_n, bar_h;
    /* The names' letters: the largest in which every name is whole on its line. */
    for (step = 0; step < 2; step++) {
      int whole = 1;
      name_f = step ? sg_ui_font(1, SG_UI_FONT_SMALL) : sg_ui_font(0, SG_UI_FONT_SMALL);
      for (i = 0; i < n; i++)
        if (width_of(m->names[i], name_f) > col_w) whole = 0;
      if (whole) break;
    }
    lh_n = lv_font_get_line_height(name_f);
    bar_h = y2 - lh_n - dpx(side, 6) - bar_y;
    for (i = 0; i < n; i++) {
      const int32_t cx = side / 2 + (int32_t)(2 * i - (n - 1)) * pitch / 2;
      const unsigned part = m->kind == SG_SHAPE_BODIES ? v->shape.bodies[i].fill : v->shape.nodes[i].count, whole = m->kind == SG_SHAPE_BODIES ? 100u : top;
      int32_t bw = m->kind == SG_SHAPE_BODIES ? dpx(side, 16 + 6 * v->shape.bodies[i].size) : dpx(side, 26);
      const hue hh = bar_hue(m, v, i);
      lv_obj_t *obj;
      if (bw > col_w) bw = col_w;
      bar(root, cx - bw / 2, bar_y, bw, bar_h, part, whole, hh);
      obj = text(root, "list-value", m->values[i], value_f, hh.light, col_w, 1);
      lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
      lv_obj_set_pos(obj, cx - col_w / 2, y1);
      obj = text(root, width_of(m->names[i], name_f) > col_w ? "list-name-cut" : "list-name", m->names[i], name_f, DIAL_SOFT, col_w, 1);
      lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
      lv_obj_set_pos(obj, cx - col_w / 2, y2 - lh_n);
    }
  } else {
    /* A table as wide as the circle is at its narrowest row, the same for every row; under notices of section 9.5, in
     * two columns side by side when its rows, at the smallest letters, are more than its room is high. */
    const lv_font_t *f = sg_ui_font(0, SG_UI_FONT_TINY);
    const int32_t gap = dpx(side, 8);
    int32_t lh, row_h, y, w, x, cw, name_w = 0, value_w = 0, bar_w;
    unsigned step, cols, rows;
    /* The rows' letters: the tiny ones, or the list's smaller ones while the rows do not fit, never under a line of
     * 16 pixels on a circle 360 across. */
    for (step = 0; step < SG_UI_LIST_SIZES; step++) {
      const lv_font_t *g = sg_ui_list_font(step);
      if (lv_font_get_line_height(f) * (int32_t)n <= y2 - y1) break;
      if (g && lv_font_get_line_height(g) < lv_font_get_line_height(f) && lv_font_get_line_height(g) >= dpx(side, 16)) f = g;
    }
    lh = lv_font_get_line_height(f);
    cols = (m->notices[0][0] || m->notices[1][0]) && lh * (int32_t)n > y2 - y1 ? 2 : 1;
    rows = (n + cols - 1) / cols;
    row_h = lh + dpx(side, 4);
    if (row_h * (int32_t)rows > y2 - y1) row_h = (y2 - y1) / (int32_t)rows > lh ? (y2 - y1) / (int32_t)rows : lh;
    y = y1 + ((y2 - y1) - row_h * (int32_t)rows) / 2;
    w = band_w(side, y, y + row_h * (int32_t)rows, r) - dpx(side, 10);
    x = (side - w) / 2;
    cw = (w - (int32_t)(cols - 1) * 2 * gap) / (int32_t)cols;
    for (i = 0; i < n; i++) {
      if (width_of(m->names[i], f) > name_w) name_w = width_of(m->names[i], f);
      if (width_of(m->values[i], f) > value_w) value_w = width_of(m->values[i], f);
    }
    value_w += 1;
    if (name_w > cw * 45 / 100) name_w = cw * 45 / 100;
    /* In two columns a bar is still a bar, never a dot: the names give way first. */
    if (cols > 1 && name_w > cw - value_w - 2 * gap - dpx(side, 16)) name_w = cw - value_w - 2 * gap - dpx(side, 16);
    bar_w = cw - name_w - value_w - 2 * gap;
    for (i = 0; i < n; i++) {
      const unsigned part = m->kind == SG_SHAPE_BODIES ? v->shape.bodies[i].fill : v->shape.nodes[i].count, whole = m->kind == SG_SHAPE_BODIES ? 100u : top;
      /* A body's size is its bar's thickness, as it is its column's width above; a node's bars are all alike. */
      int32_t bh = m->kind == SG_SHAPE_BODIES ? dpx(side, 3 + 2 * v->shape.bodies[i].size) : dpx(side, 6);
      const hue hh = bar_hue(m, v, i);
      const int32_t cx = x + (int32_t)(i / rows) * (cw + 2 * gap), ry = y + (int32_t)(i % rows) * row_h;
      if (bh > lh - 2) bh = lh - 2;
      lv_obj_t *obj = text(root, width_of(m->names[i], f) > name_w ? "list-name-cut" : "list-name", m->names[i], f, SG_UI_COLOR_TEXT, name_w + 1, 1);
      lv_obj_set_pos(obj, cx, ry);
      hbar(root, cx + name_w + gap, ry + (lh - bh) / 2, bar_w, bh, part, whole, hh);
      obj = text(root, "list-value", m->values[i], f, hh.light, value_w, 1);
      lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_RIGHT, 0);
      lv_obj_set_pos(obj, cx + cw - value_w, ry);
    }
  }
}

/* The texts a dial is built from while it is built: static, so that they take nothing of the stack the main task
 * shares with the font rasteriser (on a board that places this file's .bss in PSRAM, they go there too). */
static struct {
  char number[16], extra[sizeof(((text_model *)0)->more) + 64], eyebrow[sizeof(((text_model *)0)->eyebrow) * 2];
  char part[sizeof(((text_model *)0)->line)], found[16];
  text_model rest; /* the line without its emphasis, when that is the gauge's number */
} dial_work;

/* The model of the view being drawn, and on a round display the dial's model and the one last built: static, as the
 * texts above (a text model is 2 KB). Each holds the company's name, its services' names and figures: sg_view_forget
 * wipes them, with vd.shown, dial_work and the dial's number, so that a board that drops the company's data (a
 * refusal, a newer version: spec/device.md 7.5) and draws another screen keeps nothing of it here either. */
static text_model view_model;
static dial_model dial_now, dial_shown;

void sg_view_forget(void) {
  vd.settled = 0;
  vd.clear = 1;
  vd.have_shown = 0;
  sg_wipe(&vd.shown, sizeof vd.shown);
  sg_wipe(&view_model, sizeof view_model);
  sg_wipe(&dial_now, sizeof dial_now);
  sg_wipe(&dial_shown, sizeof dial_shown);
  sg_wipe(&dial_work, sizeof dial_work);
  {
    /* What the draw hook paints, the figures of the last view among it (its fill, its peak, the share and the state of
     * each of its steps or nodes, its tones, its number): all of it, but whether the hook is on the root. */
    const int hooked = dial.hooked;
    sg_wipe(&dial, sizeof dial);
    dial.hooked = hooked;
  }
}

/* `needle` in `hay`, as bytes. */
static int holds(const void *hay, size_t n, const char *needle) {
  const unsigned char *h = hay;
  const size_t k = strlen(needle);
  size_t i;
  if (!k || k > n) return 0;
  for (i = 0; i + k <= n; i++)
    if (h[i] == (unsigned char)needle[0] && memcmp(h + i, needle, k) == 0) return 1;
  return 0;
}

int sg_view_cache_holds(const char *needle) {
  return holds(&vd.shown, sizeof vd.shown, needle) || holds(&view_model, sizeof view_model, needle) ||
         holds(&dial_now, sizeof dial_now, needle) || holds(&dial_shown, sizeof dial_shown, needle) ||
         holds(&dial_work, sizeof dial_work, needle) || holds(&dial, sizeof dial, needle);
}

/* Whether `n` bytes at `p` are all zero. */
static int zero(const void *p, size_t n) {
  const unsigned char *b = p;
  size_t i;
  for (i = 0; i < n; i++)
    if (b[i]) return 0;
  return 1;
}

int sg_view_cache_empty(void) {
  int empty;
  const int hooked = dial.hooked;
  dial.hooked = 0;
  empty = zero(&vd.shown, sizeof vd.shown) && zero(&view_model, sizeof view_model) && zero(&dial_now, sizeof dial_now) &&
          zero(&dial_shown, sizeof dial_shown) && zero(&dial_work, sizeof dial_work) && zero(&dial, sizeof dial);
  dial.hooked = hooked;
  return empty;
}

/* The root the dial's paint hook is on was deleted (a display gone): a new root gets the hook again. */
static void dial_root_gone(lv_event_t *e) {
  (void)e;
  dial.hooked = 0;
  dial.on = 0;
}

/* The dial for `v`. `density` 0: the usual sizes; 1 and 2: smaller letters for a view with more to say. */
static void build_dial(const text_model *m, const sg_view *v, int density) {
  lv_obj_t *root = sg_ui_root(), *obj;
  const int32_t side = m->w;
  const int d = density ? 1 : 0;
  const lv_font_t *title_f = sg_ui_display_font(d, SG_UI_FONT_SMALL), *small = sg_ui_font(d, SG_UI_FONT_SMALL);
  const int barred = m->kind == SG_SHAPE_BODIES || m->kind == SG_SHAPE_CONSTELLATION;
  /* Every view has a gauge or an edge ring: everything else stands inside it. */
  const int32_t room_r = dpx(side, DIAL_ROOM_GAUGE);
  const int32_t pages_y = dpx(side, ROW_PAGES);
  const hue view_hue = hue_of(m->source, m->tone);
  char *const number = dial_work.number, *const extra = dial_work.extra, *const eyebrow = dial_work.eyebrow;
  const char *rest = NULL;
  int32_t y, w;
  int have_number = 0, rest_is_line = 0;
  unsigned i;

  sg_ui_clean_root();
  dial_crowded = 0;
  for (i = 0; i < SG_SHAPE_LABELS_MAX; i++) vd.marks[i] = NULL;
  for (i = 0; i < SG_VIEW_SEGMENTS_MAX; i++) vd.fills[i] = NULL;
  vd.shape_count = 0;
  vd.listed = 0;

  /* What the gauge draws: by default the thin edge ring in the view's colour. */
  number[0] = 0;
  dial.gauge = GAUGE_EDGE;
  dial.peak = -1;
  dial.track_hue = view_hue;
  dial.accent = view_hue.light;
  switch (m->kind) {
    case SG_SHAPE_RING:
    case SG_SHAPE_STREAM:
      dial.gauge = GAUGE_FILL;
      dial.fill = v->shape.fill;
      dial.fill_hue = hue_of(m->source, sg_view_fill_tone(v, v->shape.fill));
      dial.accent = dial.fill_hue.light;
      if (m->kind == SG_SHAPE_STREAM) {
        dial.peak = v->shape.peak;
        dial.peak_hue = hue_of(m->source, sg_view_fill_tone(v, v->shape.peak));
      }
      /* The gauge's own number: how full. */
      if (m->lang == SG_LANG_TR) snprintf(number, sizeof dial_work.number, "%%%u", (unsigned)v->shape.fill);
      else snprintf(number, sizeof dial_work.number, "%u%%", (unsigned)v->shape.fill);
      have_number = 1;
      rest_is_line = 1;
      break;
    case SG_SHAPE_SPHERE:
      /* The status: the whole gauge in the level's colour. */
      dial.gauge = GAUGE_FILL;
      dial.fill = 100;
      dial.fill_hue = view_hue;
      break;
    case SG_SHAPE_ROW:
      dial.gauge = GAUGE_PARTS;
      dial.parts = v->shape.count;
      for (i = 0; i < dial.parts && i < DIAL_PARTS_MAX; i++) {
        dial.share[i] = 1.0f / (float)dial.parts;
        /* A step that is done: the view's own colour, lit; one that is not: the same, dim. A step has no fill. */
        dial.part_lit[i] = v->shape.steps[i] ? 1 : 0;
        dial.part_hue[i] = view_hue;
      }
      break;
    case SG_SHAPE_CONSTELLATION: {
      unsigned total = 0;
      dial.gauge = GAUGE_PARTS;
      dial.parts = v->shape.count;
      for (i = 0; i < dial.parts; i++) total += v->shape.nodes[i].count;
      for (i = 0; i < dial.parts && i < DIAL_PARTS_MAX; i++) {
        /* Each family its share of the whole, and never less than a sliver: a family of none is still there. */
        const float least = 0.03f;
        dial.share[i] = total ? (float)v->shape.nodes[i].count / (float)total : 1.0f / (float)dial.parts;
        dial.share[i] = least + dial.share[i] * (1.0f - least * (float)dial.parts);
        dial.part_lit[i] = v->shape.nodes[i].count > 0;
        dial.part_hue[i] = hue_of(m->source, v->source == SG_VIEW_SERVICE && v->shape.nodes[i].tone >= SG_TONE_CALM ? v->shape.nodes[i].tone : sg_view_fill_tone(v, 0));
      }
      break;
    }
    default: break;
  }
  if (!barred && m->mark_len) {
    /* The line's emphasised part, when it is a number: the large digits, and the rest of the line under them when
     * taking it out leaves a sentence; otherwise the whole line. A gauge's own number stands whatever the line says,
     * and the line loses its number only when it is that very number, its sign and decimals and all: "1.5" in "1.5 GB
     * free" is not a fill of 15. */
    char *const part = dial_work.part, *const found = dial_work.found;
    const int gauge_number = have_number;
    const size_t a = byte_of(m->line, m->mark_start), b = byte_of(m->line, (unsigned)m->mark_start + m->mark_len);
    memcpy(part, m->line + a, b - a);
    part[b - a] = 0;
    if (drawable_number(part, found, sizeof dial_work.found)) {
      if (!have_number && !mark_in_number(m)) {
        snprintf(number, sizeof dial_work.number, "%s", found);
        have_number = 1;
        rest_is_line = 1;
      }
      if (gauge_number && strcmp(found, number) == 0 && rest_ok(m)) {
        dial_work.rest = *m;
        line_rest(m, dial_work.rest.line, sizeof dial_work.rest.line);
        dial_work.rest.mark_len = 0;
        rest = dial_work.rest.line[0] ? dial_work.rest.line : NULL;
        rest_is_line = 0;
      }
    }
  }
  if (!have_number && m->kind == SG_SHAPE_SPHERE) {
    /* The status: the count its sentence holds (first in Turkish, last in English), and the whole sentence under it,
     * which says the level in words. */
    size_t k = 0, j = 0;
    while (m->line[j] && !(m->line[j] >= '0' && m->line[j] <= '9')) j++;
    while (m->line[j] >= '0' && m->line[j] <= '9' && k + 1 < sizeof dial_work.number) number[k++] = m->line[j++];
    number[k] = 0;
    /* A whole number only: "15" of "15.5" is not one. */
    if ((m->line[j] == '.' || m->line[j] == ',') && m->line[j + 1] >= '0' && m->line[j + 1] <= '9') number[k = 0] = 0;
    if (k && k <= 4) {
      have_number = 1;
      rest_is_line = 1;
    }
  }
  if (have_number) {
    const float avail = (float)band_w(side, dpx(side, ROW_DIGITS), dpx(side, ROW_DIGITS + DIGIT_H), room_r) - (float)dpx(side, 16);
    const float nw = number_w(number) * (float)side / 360.0f;
    snprintf(dial.digits, sizeof dial.digits, "%s", number);
    dial.digit_k = (float)side / 360.0f * (nw > avail ? avail / nw : 1.0f);
    if (dial.digit_k < (float)side / 360.0f * 0.55f) have_number = 0; /* too wide: said in letters instead */
  }

  /* The status dot: inside the circle, in its upper left quarter, the same on every view. */
  {
    const int32_t dd = dpx(side, 14);
    const float rad = (float)ROW_DOT_ANGLE * 3.14159265f / 180.0f;
    obj = box_obj(root, "dot", level_color(m->level));
    lv_obj_set_size(obj, dd, dd);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_pos(obj, side / 2 + (int32_t)lroundf(cosf(rad) * (float)dpx(side, ROW_DOT_R)) - dd / 2,
                   side / 2 + (int32_t)lroundf(sinf(rad) * (float)dpx(side, ROW_DOT_R)) - dd / 2);
    lv_obj_add_event_cb(obj, dial_gone, LV_EVENT_DELETE, NULL);
  }
  /* A development build: a small "!" across from the dot, in the attention colour. Its words are on the board's
   * other screens. */
  if (dev_mark_on) {
    const int32_t dd = dpx(side, 24);
    const float rad = (float)(540 - ROW_DOT_ANGLE) * 3.14159265f / 180.0f;
    lv_obj_t *mark_obj = lv_obj_create(root), *bang;
    plain(mark_obj);
    lv_obj_set_user_data(mark_obj, (void *)(uintptr_t) "dev-mark");
    lv_obj_set_size(mark_obj, dd, dd);
    lv_obj_set_style_radius(mark_obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_color(mark_obj, lv_color_hex(SG_UI_COLOR_WARN), 0);
    lv_obj_set_style_border_width(mark_obj, dpx(side, 2), 0);
    lv_obj_set_pos(mark_obj, side / 2 + (int32_t)lroundf(cosf(rad) * (float)dpx(side, ROW_DOT_R)) - dd / 2,
                   side / 2 + (int32_t)lroundf(sinf(rad) * (float)dpx(side, ROW_DOT_R)) - dd / 2);
    bang = text(mark_obj, "dev-mark-sign", "!", sg_ui_font(1, SG_UI_FONT_TINY), SG_UI_COLOR_WARN, dd - 2 * dpx(side, 2), 0);
    lv_obj_set_style_text_align(bang, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(bang);
  }

  /* The board's own lines (a notice of section 9.5, "every screen says so"), whole, in words, above the title and under
   * the dot's row, so that neither the dot nor the "!" is ever covered. A development build is the "!" above and is not
   * among them. */
  y = dpx(side, ROW_TITLE);
  for (i = 0; i < 2; i++) {
    const lv_font_t *warn = sg_ui_font(1, SG_UI_FONT_TINY);
    const float rad = (float)ROW_DOT_ANGLE * 3.14159265f / 180.0f;
    int32_t ny = i ? y : side / 2 + (int32_t)lroundf(sinf(rad) * (float)dpx(side, ROW_DOT_R)) + dpx(side, 12 + 4), nw;
    if (!m->notices[i][0]) continue;
    nw = band_w(side, ny, ny + 2 * lv_font_get_line_height(warn), room_r) - dpx(side, 8);
    obj = centred_text(root, "notice", m->notices[i], warn, SG_UI_COLOR_WARN, side, ny, nw, 0);
    lv_obj_update_layout(obj);
    y = ny + lv_obj_get_height(obj) + dpx(side, 4);
    if (y < dpx(side, ROW_TITLE)) y = dpx(side, ROW_TITLE);
  }

  /* The title: the view's short name in capitals, a little spaced, on one line. */
  caps(eyebrow, sizeof dial_work.eyebrow, m->eyebrow, m->lang);
  w = band_w(side, y, y + lv_font_get_line_height(title_f), room_r) - dpx(side, 12);
  {
    const int32_t ls = dpx(side, 2);
    lv_point_t size;
    lv_text_get_size(&size, eyebrow, title_f, ls, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    obj = text(root, size.x > w ? "eyebrow-cut" : "eyebrow", eyebrow, title_f, DIAL_SOFT, w, 1);
    lv_obj_set_style_text_letter_space(obj, ls, 0);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(obj, (side - w) / 2, y);
  }
  y += lv_font_get_line_height(title_f) + dpx(side, 6);

  if (barred) {
    /* The line small under the title, two lines at most; the bars under it. */
    const lv_font_t *f = small;
    const int32_t lw = band_w(side, y, y + 2 * lv_font_get_line_height(f), room_r) - dpx(side, 16);
    /* Two lines at most: past them the next density first, and cut only at the last; under notices at the last
     * density, one. */
    const int most = density >= 2 && (m->notices[0][0] || m->notices[1][0]) ? 1 : 2, lines = lines_in(root, m, f, lw);
    int32_t h;
    if (lines > most && density < 2) dial_crowded = 1;
    h = centred_line(root, m, f, side, y, lw, most, lines > most);
    y += h + dpx(side, 10);
    /* The bars need a line's height for each name or row, and the room of a bar besides. */
    if (pages_y - dpx(side, 12) - y < dpx(side, m->labels <= 3 ? 90 : 16 * (int32_t)m->labels)) dial_crowded = 1;
    dial_bars(root, m, v, side, y, pages_y - dpx(side, 12), room_r);
  } else if (have_number) {
    /* The digits' row, or lower when notices pushed the title down; and then, at the last density, smaller. */
    const int32_t row = y > dpx(side, ROW_DIGITS) ? y : dpx(side, ROW_DIGITS);
    float nw;
    int32_t nh;
    lv_obj_t *big;
    if (density >= 2 && row > dpx(side, ROW_DIGITS)) dial.digit_k *= 0.7f;
    nw = number_w(dial.digits) * dial.digit_k;
    nh = (int32_t)lroundf(DIGIT_H * dial.digit_k);
    big = lv_obj_create(root);
    plain(big);
    lv_obj_set_user_data(big, (void *)(uintptr_t) "number");
    lv_obj_set_size(big, (int32_t)ceilf(nw) + 1, nh + 1);
    y = row + (row > dpx(side, ROW_DIGITS) ? 0 : (dpx(side, DIGIT_H) - nh) / 2);
    lv_obj_set_pos(big, (side - (int32_t)ceilf(nw)) / 2, y);
    lv_obj_add_event_cb(big, number_paint, LV_EVENT_DRAW_MAIN, NULL);
    y += nh + dpx(side, 14);
    {
      int32_t h = 0;
      const int32_t lh = lv_font_get_line_height(small);
      const int32_t lw = band_w(side, y, y + 2 * lh, room_r) - dpx(side, 12);
      /* Its real height decides: past two lines the next density; only the last cuts it to two. */
      if (rest_is_line) {
        h = centred_line(root, m, small, side, y, lw, 2, density >= 2);
      } else if (rest) {
        h = centred_line(root, &dial_work.rest, small, side, y, lw, 2, density >= 2);
      } else if (one_small_line(m, small, band_w(side, y, y + lh, room_r) - dpx(side, 12), extra, sizeof dial_work.extra)) {
        centred_text(root, "small", extra, small, DIAL_SOFT, side, y, band_w(side, y, y + lh, room_r) - dpx(side, 12), 1);
        h = lh;
      }
      if (h > 2 * lh) {
        if (density < 2) dial_crowded = 1;
        else h = 2 * lh;
      }
      if (y + h > pages_y - dpx(side, 4)) dial_crowded = 1;
    }
  } else {
    /* No number: the line itself, large, in the middle. */
    const lv_font_t *tries[3] = {sg_ui_display_font(d, SG_UI_FONT_TITLE), sg_ui_display_font(1, SG_UI_FONT_TEXT), sg_ui_font(1, SG_UI_FONT_TEXT)};
    const int32_t top = y + dpx(side, 4), bottom = pages_y - dpx(side, 14);
    int32_t h = 0, lw = 0;
    const lv_font_t *f = tries[0];
    size_t k;
    int lines = 0;
    for (k = 0; k < 3; k++) {
      f = tries[k];
      lw = band_w(side, top, bottom, room_r) - dpx(side, 8);
      lines = lines_in(root, m, f, lw);
      h = lines * lv_font_get_line_height(f);
      if (h <= (bottom - top) * 2 / 3) break;
    }
    /* Three lines at most: past them the next density first, and cut only at the last. */
    if (lines > 3 && density < 2) dial_crowded = 1;
    {
      /* Centred between the title and the turn, and the one small line under it when there is room. */
      const int32_t lh = lv_font_get_line_height(small);
      const int32_t sw = band_w(side, bottom - lh, bottom, room_r) - dpx(side, 12);
      const int extra_on = one_small_line(m, small, sw, extra, sizeof dial_work.extra) && h + lh + dpx(side, 10) <= bottom - top;
      const int32_t block = h + (extra_on ? lh + dpx(side, 10) : 0);
      int32_t ly = top + (bottom - top - block) / 2;
      lw = band_w(side, ly, ly + h, room_r) - dpx(side, 8);
      if (h > bottom - top && density < 2) dial_crowded = 1;
      centred_line(root, m, f, side, ly, lw, 3, density >= 2);
      if (extra_on) centred_text(root, "small", extra, small, DIAL_SOFT, side, ly + h + dpx(side, 10), band_w(side, ly + h + dpx(side, 10), ly + h + dpx(side, 10) + lh, room_r) - dpx(side, 12), 1);
    }
  }

  /* The turn: a pill a view, the one on the screen filling as its time goes. */
  if (m->segments) {
    const int32_t most = band_w(side, pages_y, pages_y + dpx(side, PILL_H), dpx(side, DIAL_ROOM_OPEN)) - dpx(side, 40);
    int32_t pw = dpx(side, PILL_W), gap = dpx(side, PILL_GAP), total;
    lv_obj_t *bar_obj;
    total = (int32_t)m->segments * pw + ((int32_t)m->segments - 1) * gap;
    if (total > most) {
      gap = dpx(side, 3);
      pw = (most - ((int32_t)m->segments - 1) * gap) / (int32_t)m->segments;
      if (pw < dpx(side, 4)) pw = dpx(side, 4);
      total = (int32_t)m->segments * pw + ((int32_t)m->segments - 1) * gap;
    }
    bar_obj = lv_obj_create(root);
    plain(bar_obj);
    lv_obj_set_user_data(bar_obj, (void *)(uintptr_t) "progress");
    lv_obj_set_size(bar_obj, total, dpx(side, PILL_H));
    lv_obj_set_pos(bar_obj, (side - total) / 2, pages_y);
    for (i = 0; i < m->segments; i++) {
      lv_obj_t *pill = box_obj(bar_obj, "segment", DIAL_SOFT);
      lv_obj_set_style_bg_opa(pill, 70, 0);
      lv_obj_set_style_radius(pill, dpx(side, PILL_H) / 2, 0);
      lv_obj_set_style_clip_corner(pill, true, 0);
      lv_obj_set_size(pill, pw, dpx(side, PILL_H));
      lv_obj_set_pos(pill, (int32_t)i * (pw + gap), 0);
      vd.fills[i] = box_obj(pill, "segment-fill", view_hue.light);
      lv_obj_set_size(vd.fills[i], 0, dpx(side, PILL_H));
    }
    vd.segment_w = pw;
  }

  dial.on = 1;
  if (!dial.hooked) {
    lv_obj_add_event_cb(root, dial_paint, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_add_event_cb(root, dial_root_gone, LV_EVENT_DELETE, NULL);
    dial.hooked = 1;
  }
  lv_obj_invalidate(root);
}

void sg_view_draw(const sg_view *v, sg_level status_level, const char *company, float t, unsigned progress, unsigned index, unsigned count) {
  /* Static (view_model): the model is 2 KB, and the main task's stack is shared with the font rasteriser. */
  text_model *const mp = &view_model;
  int taken, density;
  char where[64];
  if (!v || !sg_ui_root()) return;
  if (!isfinite(t)) t = 0.0f;
  /* Taken first: on a round display the views' room is not the screens' (sg_ui_size). */
  taken = sg_ui_take(SG_UI_OWNER_VIEWS);
  describe(v, status_level, company, count, mp);
  if (sg_ui_is_round()) {
    /* A round display draws the dial: no cloud. What the gauge and the bars draw is part of what is compared. */
    dial_model *const dm = &dial_now;
    unsigned k;
    memset(dm, 0, sizeof *dm);
    dm->t = *mp;
    dm->fill = v->shape.fill;
    dm->peak = v->shape.peak;
    dm->count = v->shape.count;
    memcpy(dm->steps, v->shape.steps, sizeof dm->steps);
    for (k = 0; k < SG_VIEW_NODES_MAX; k++) {
      dm->counts[k] = v->shape.nodes[k].count;
      dm->node_tones[k] = (uint8_t)v->shape.nodes[k].tone;
    }
    for (k = 0; k < SG_VIEW_BODIES_MAX; k++) {
      dm->body_fills[k] = v->shape.bodies[k].fill;
      dm->body_sizes[k] = v->shape.bodies[k].size;
    }
    dm->dev_mark = dev_mark_on;
    if (taken || !vd.have_shown || memcmp(dm, &dial_shown, sizeof *dm) != 0) {
      for (density = 0; density < 3; density++) {
        build_dial(mp, v, density);
        show_progress(mp->segments, progress, index);
        if (!sg_ui_overflowing(where, sizeof where) && !dial_crowded) break;
      }
      dial_shown = *dm;
      vd.have_shown = 1;
    }
    show_progress(mp->segments, progress, index);
    return;
  }
  /* The canvas was another screen's meanwhile: no trail of what was drawn before it. */
  if (taken) vd.clear = 1;
  if (taken || !vd.have_shown || memcmp(mp, &vd.shown, sizeof *mp) != 0) {
    for (density = 0; density < 3; density++) {
      build(mp, density);
      place_marks(v, t);
      show_progress(mp->segments, progress, index);
      if (!sg_ui_overflowing(where, sizeof where)) break;
    }
    vd.shown = *mp;
    vd.have_shown = 1;
  }
  place_marks(v, t);
  show_progress(mp->segments, progress, index);
  draw_cloud(v, t);
}
