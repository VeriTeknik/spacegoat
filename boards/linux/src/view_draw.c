/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A view on the screen (spec/device.md, "Views"): one cloud of particles that takes the view's shape, and the view's
 * texts beside it. The texts are built again only when they change, as the other screens are; the cloud is drawn on
 * every call. Each particle keeps where it stands and eases towards the point its shape gives it, so a new view
 * morphs out of the last. Its colour eases too, but never across a change of source: a local view is blue from its
 * first frame, and a service view never starts blue.
 *
 * Layout: the company and the status dot on a line at the top; the texts in a column on the left; the cloud in the
 * room on the right (a stream and a horizon span the whole width behind the texts, dimmed); the figures in a row at
 * the bottom left; the progress of the turn as a thin bar at the very bottom.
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
/* The share of the way a particle goes in one frame of the loop's 30 a second. */
#define EASE 0.07f
#define FPS 30.0f
/* How bright the dim part of a service shape is, and a shape drawn behind the texts. */
#define DIM 0.38f
#define BEHIND 0.45f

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
  /* What moves on every frame. */
  lv_obj_t *names[SG_SHAPE_LABELS_MAX], *values[SG_SHAPE_LABELS_MAX];
  lv_obj_t *fills[SG_VIEW_SEGMENTS_MAX];
  int32_t segment_w;
  box cloud, band; /* the room on the right; the whole width between the top line and the figures */
  int32_t name_h;
  /* The particles. */
  particle p[SG_VIEW_PARTICLES];
  int settled; /* 0: the next frame puts every particle at its point */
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

void sg_view_forget(void) {
  vd.settled = 0;
  vd.have_shown = 0;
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

/* The view's own tone: a local view's is the owner's blue; a service view has a level's, or none. */
static sg_tone view_tone(const sg_view *v) {
  if (v->source == SG_VIEW_LOCAL) return SG_TONE_LOCAL;
  return v->tone >= SG_TONE_CALM && v->tone <= SG_TONE_CRITICAL ? v->tone : SG_TONE_NONE;
}

/* Shapes that step back behind the words, across the whole width. */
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

/* The line: one text that wraps as one, its emphasised part in the view's colour. `lines` as in text(). */
static lv_obj_t *the_line(lv_obj_t *parent, const text_model *m, const lv_font_t *font, int32_t width, int lines) {
  lv_obj_t *group = lv_spangroup_create(parent);
  size_t a = byte_of(m->line, m->mark_start), b = m->mark_len ? byte_of(m->line, (unsigned)m->mark_start + m->mark_len) : a;
  const size_t cuts[4] = {0, a, b, strlen(m->line)};
  char part[sizeof m->line];
  int i;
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
    memcpy(part, m->line + cuts[i], cuts[i + 1] - cuts[i]);
    part[cuts[i + 1] - cuts[i]] = 0;
    span = lv_spangroup_add_span(group);
    lv_span_set_text(span, part);
    if (i == 1) lv_style_set_text_color(lv_span_get_style(span), lv_color_hex(tone_color(m->source, m->tone, 1)));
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

/* Where the texts, the cloud and the bar stand, and which fonts they take. `density` 0: the usual sizes; 1: smaller
 * letters; 2: smaller letters and every text cut to what fits. */
static void build(const text_model *m, int density) {
  lv_obj_t *root = sg_ui_root(), *column, *row, *obj;
  const int d = density ? 1 : 0;
  const lv_font_t *small = sg_ui_font(d, SG_UI_FONT_SMALL), *body = sg_ui_font(d, SG_UI_FONT_TEXT);
  const lv_font_t *title = sg_ui_font(d, SG_UI_FONT_TITLE), *tiny = sg_ui_font(d, SG_UI_FONT_TINY);
  const int32_t w = m->w, h = m->h, edge = sg_ui_px(6), gap = sg_ui_px(4);
  const int32_t lh_small = lv_font_get_line_height(small), lh_body = lv_font_get_line_height(body);
  const int32_t dot = lh_small * 11 / 20 > 4 ? lh_small * 11 / 20 : 4;
  const int32_t bar_h = sg_ui_px(2) > 2 ? sg_ui_px(2) : 2, bar_y = h - edge / 2 - bar_h;
  const int32_t fig_h = m->figure_count ? lh_body + lh_small : 0;
  /* The board's own lines take the top of the screen, a line each; everything else stands below them. */
  const int32_t head = ((m->notices[0][0] ? 1 : 0) + (m->notices[1][0] ? 1 : 0)) * (lh_small + gap);
  const int32_t top = edge + head + lh_small + gap, bottom = m->figure_count ? bar_y - gap - fig_h - gap : bar_y - gap;
  /* A wide display gives the texts a little less of its width than a 4:3 one; both leave the cloud more than half. */
  const int32_t column_w = w * (w * 10 >= h * 14 ? 44 : 47) / 100 - edge;
  unsigned i;
  lv_obj_clean(root);
  plain(root);
  lv_obj_set_clickable(root, true); /* a pointer device reports where the screen was touched */
  lv_obj_set_style_bg_color(root, lv_color_hex(SG_UI_COLOR_BG), 0);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
  for (i = 0; i < SG_SHAPE_LABELS_MAX; i++) vd.names[i] = vd.values[i] = NULL;
  for (i = 0; i < SG_VIEW_SEGMENTS_MAX; i++) vd.fills[i] = NULL;

  /* The cloud first, under everything. */
  if (vd.buf_w != w || vd.buf_h != h || !vd.buf) {
    free(vd.buf);
    vd.buf = calloc((size_t)w * (size_t)h, sizeof *vd.buf);
    vd.buf_w = vd.buf ? w : 0;
    vd.buf_h = vd.buf ? h : 0;
    vd.settled = 0;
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
    obj = text(root, "notice", m->notices[i], small, SG_UI_COLOR_WARN, w - 2 * edge, 1);
    lv_obj_set_style_text_align(obj, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(obj, edge, edge + (int32_t)i * (lh_small + gap));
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
  {
    int eyebrow_lines = 0, line_lines = 0, more_lines = 0;
    if (density >= 2) {
      /* Each text as many lines as it needs, the line three at most and "more" two, then fewer until all fit. */
      lv_obj_t *probe = the_line(column, m, title, column_w, 0);
      int32_t room = bottom - top, row_gap = sg_ui_px(3), need, lh_title = lv_font_get_line_height(title);
      int32_t natural = (lv_spangroup_get_expand_height(probe, column_w) + lh_title - 1) / lh_title;
      lv_obj_delete(probe);
      eyebrow_lines = 1;
      line_lines = natural < 1 ? 1 : natural > 3 ? 3 : (int)natural;
      more_lines = m->more[0] ? lines_of(m->more, small, column_w) : 0;
      if (more_lines > 2) more_lines = 2;
      for (;;) {
        need = lh_small * (eyebrow_lines + more_lines) + lh_title * line_lines + row_gap * (m->more[0] ? 2 : 1);
        if (need <= room) break;
        if (more_lines > 1) more_lines--;
        else if (line_lines > 1) line_lines--;
        else break;
      }
    }
    text(column, density >= 2 ? "eyebrow-cut" : "eyebrow", m->eyebrow, small, tone_color(m->source, m->tone, 1), column_w, eyebrow_lines);
    the_line(column, m, title, column_w, line_lines);
    if (m->more[0]) text(column, density >= 2 ? "more-cut" : "more", m->more, small, SG_UI_COLOR_DIM, column_w, more_lines);
  }

  /* The figures, value above label, from the left. */
  if (m->figure_count) {
    int32_t each = (w - 2 * edge) / (int32_t)SG_VIEW_FIGURES_MAX;
    row = lv_obj_create(root);
    plain(row);
    lv_obj_set_user_data(row, (void *)(uintptr_t) "figures");
    lv_obj_set_pos(row, edge, bar_y - gap - fig_h);
    lv_obj_set_size(row, w - 2 * edge, fig_h);
    for (i = 0; i < m->figure_count; i++) {
      obj = text(row, density >= 2 ? "figure-value-cut" : "figure-value", m->figures[i].value, body, SG_UI_COLOR_TEXT, each - gap, 1);
      lv_obj_set_pos(obj, (int32_t)i * each, 0);
      obj = text(row, density >= 2 ? "figure-label-cut" : "figure-label", m->figures[i].label, small, SG_UI_COLOR_DIM, each - gap, 1);
      lv_obj_set_pos(obj, (int32_t)i * each, lh_body);
    }
  }

  /* The names beside the shape: each a name, cut to its room, and its number under it. */
  {
    int32_t room = (vd.cloud.x2 - vd.cloud.x1) / 3;
    if (room > sg_ui_px(80)) room = sg_ui_px(80);
    vd.name_h = lv_font_get_line_height(tiny);
    for (i = 0; i < m->labels; i++) {
      vd.names[i] = text(root, "shape-name-cut", m->names[i], tiny, SG_UI_COLOR_DIM, room, 1);
      lv_obj_set_style_text_align(vd.names[i], LV_TEXT_ALIGN_CENTER, 0);
      vd.values[i] = text(root, "shape-value", m->values[i], small, SG_UI_COLOR_TEXT, room, 1);
      lv_obj_set_style_text_align(vd.values[i], LV_TEXT_ALIGN_CENTER, 0);
    }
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

/* Where the shape stands on the screen: its centre, pixels for one unit, and the room it is drawn in. */
static void frame_of(sg_shape_kind kind, float *cx, float *cy, float *scale, box *room) {
  /* How far each shape reaches in its unit space, names included; a shape is drawn as large as its room allows. */
  float ex = SG_SHAPE_X_MAX, ey = SG_SHAPE_Y_MAX, sx, sy;
  switch (kind) {
    case SG_SHAPE_SPHERE: ex = ey = 1.05f; break;
    case SG_SHAPE_RING: ex = ey = 1.1f; break;
    case SG_SHAPE_BODIES: ex = 1.45f; ey = 1.0f; break;
    case SG_SHAPE_CONSTELLATION: ex = 1.5f; break;
    case SG_SHAPE_ROW: ey = 0.6f; break;
    default: break;
  }
  *room = behind(kind) ? vd.band : vd.cloud;
  sx = (float)(room->x2 - room->x1) / (2.0f * ex);
  sy = (float)(room->y2 - room->y1) / (2.0f * ey);
  *scale = sx < sy ? sx : sy;
  *cx = (float)(room->x1 + room->x2) / 2.0f;
  *cy = (float)(room->y1 + room->y2) / 2.0f;
}

static void place_labels(const sg_view *v, float t) {
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  unsigned i, n = sg_shape_labels(v, t, labels);
  float cx, cy, scale;
  box room;
  frame_of(v->shape.kind, &cx, &cy, &scale, &room);
  for (i = 0; i < n && vd.names[i]; i++) {
    int32_t lw = lv_obj_get_width(vd.names[i]), block = vd.name_h + lv_obj_get_height(vd.values[i]);
    int32_t x = (int32_t)lroundf(cx + labels[i].x * scale) - lw / 2, y = (int32_t)lroundf(cy + labels[i].y * scale) - vd.name_h / 2;
    /* Inside the shape's room, never over the texts or off the screen. */
    if (x > room.x2 + 1 - lw) x = room.x2 + 1 - lw;
    if (x < room.x1) x = room.x1;
    if (y > room.y2 + 1 - block) y = room.y2 + 1 - block;
    if (y < room.y1) y = room.y1;
    lv_obj_set_pos(vd.names[i], x, y);
    lv_obj_set_pos(vd.values[i], x, y + vd.name_h);
  }
}

static void show_progress(unsigned segments, unsigned progress, unsigned index) {
  unsigned i;
  if (progress > 1000) progress = 1000;
  for (i = 0; i < segments && vd.fills[i]; i++) {
    int32_t done = i < index ? vd.segment_w : i > index ? 0 : (int32_t)((int64_t)vd.segment_w * progress / 1000);
    lv_obj_set_width(vd.fills[i], done);
  }
}

static void draw_cloud(const sg_view *v, float t) {
  const int32_t w = vd.buf_w, h = vd.buf_h;
  /* Pixels for one pixel of a 320x240 display, as the rest of the screen is sized. */
  const float unit = (float)w * 240.0f < (float)h * 320.0f ? (float)w / 320.0f : (float)h / 240.0f;
  const float light = behind(v->shape.kind) ? BEHIND : 1.0f;
  const int snap_color = !vd.settled || vd.last_source != v->source;
  float cx, cy, scale, k;
  unsigned i;
  box room;
  if (!vd.buf || !vd.canvas) return;
  frame_of(v->shape.kind, &cx, &cy, &scale, &room);
  /* As much of the way as the time since the last frame is worth; a frame's worth when the clock says nothing. */
  {
    float dt = t - vd.last_t;
    k = dt > 0.0f && dt <= 0.5f ? 1.0f - powf(1.0f - EASE, dt * FPS) : EASE;
  }
  if (!vd.settled) k = 1.0f;
  memset(vd.buf, 0, (size_t)w * (size_t)h * sizeof *vd.buf);
  for (i = 0; i < SG_VIEW_PARTICLES; i++) {
    sg_point pt;
    particle *q = &vd.p[i];
    uint32_t c;
    float depth, glow;
    int32_t x, y, s, xx, yy;
    sg_shape_point(v, i, SG_VIEW_PARTICLES, t, &pt);
    /* Nearer is brighter: from full light at the front to a little over half at the back. */
    depth = 1.0f - 0.45f * (pt.z + SG_SHAPE_Z_MAX) / (2.0f * SG_SHAPE_Z_MAX);
    glow = light * depth * (pt.lit ? 1.0f : v->source == SG_VIEW_LOCAL ? 0.8f : DIM);
    c = tone_color(v->source, pt.tone, pt.lit);
    if (snap_color) {
      q->r = (float)((c >> 16) & 0xFF) * glow;
      q->g = (float)((c >> 8) & 0xFF) * glow;
      q->b = (float)(c & 0xFF) * glow;
    } else {
      q->r += ((float)((c >> 16) & 0xFF) * glow - q->r) * k;
      q->g += ((float)((c >> 8) & 0xFF) * glow - q->g) * k;
      q->b += ((float)(c & 0xFF) * glow - q->b) * k;
    }
    q->x += (cx + pt.x * scale - q->x) * k;
    q->y += (cy + pt.y * scale - q->y) * k;
    q->side += (pt.size * unit * 0.55f - q->side) * k;
    s = (int32_t)lroundf(q->side);
    s = s < 1 ? 1 : s > 4 ? 4 : s;
    x = (int32_t)lroundf(q->x) - s / 2;
    y = (int32_t)lroundf(q->y) - s / 2;
    c = ((uint32_t)lroundf(q->r) << 16) | ((uint32_t)lroundf(q->g) << 8) | (uint32_t)lroundf(q->b);
    for (yy = y; yy < y + s; yy++) {
      if (yy < room.y1 || yy > room.y2) continue;
      for (xx = x; xx < x + s; xx++) {
        if (xx < room.x1 || xx > room.x2) continue;
        vd.buf[yy * w + xx] = c;
      }
    }
  }
  vd.settled = 1;
  vd.last_t = t;
  vd.last_source = v->source;
  lv_obj_invalidate(vd.canvas);
}

void sg_view_draw(const sg_view *v, sg_level status_level, const char *company, float t, unsigned progress, unsigned index, unsigned count) {
  text_model m;
  int taken, density;
  char where[64];
  if (!v || !sg_ui_root()) return;
  if (!isfinite(t)) t = 0.0f;
  describe(v, status_level, company, count, &m);
  taken = sg_ui_take(SG_UI_OWNER_VIEWS);
  if (taken || !vd.have_shown || memcmp(&m, &vd.shown, sizeof m) != 0) {
    for (density = 0; density < 3; density++) {
      build(&m, density);
      place_labels(v, t);
      show_progress(m.segments, progress, index);
      if (!sg_ui_overflowing(where, sizeof where)) break;
    }
    vd.shown = m;
    vd.have_shown = 1;
  }
  place_labels(v, t);
  show_progress(m.segments, progress, index);
  draw_cloud(v, t);
}
