/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The status as a view (spec/device.md 10.7). The core reads the status; what it is called is the board's. */
#include "sg_status_view.h"

#include <stdio.h>
#include <string.h>

/* At most eight code points: the number, or SG_STATUS_VIEW_NUMBER_MAX and a plus. */
static void number(uint32_t n, char *out, size_t cap) {
  if (n > SG_STATUS_VIEW_NUMBER_MAX) snprintf(out, cap, "%u+", (unsigned)SG_STATUS_VIEW_NUMBER_MAX);
  else snprintf(out, cap, "%u", (unsigned)n);
}

/* The line from its text: the two asterisks become the emphasised range, counted in code points of what is drawn. */
static void put_line(sg_view *v, const char *text, const char *num) {
  char raw[sizeof v->line + 32];
  size_t i, o = 0;
  unsigned cp = 0, stars = 0, start = 0;
  /* A text without a number ignores the argument. */
  snprintf(raw, sizeof raw, text, num);
  for (i = 0; raw[i] && o + 1 < sizeof v->line; i++) {
    if (raw[i] == '*') {
      if (stars == 0) start = cp;
      else if (stars == 1 && cp > start) {
        v->mark_start = (uint8_t)start;
        v->mark_len = (uint8_t)(cp - start);
      }
      stars++;
      continue;
    }
    if (((unsigned char)raw[i] & 0xc0) != 0x80) cp++;
    v->line[o++] = raw[i];
  }
  v->line[o] = 0;
}

static sg_text kind_text(sg_kind kind) {
  switch (kind) {
    case SG_KIND_VPS: return SG_T_KIND_VPS;
    case SG_KIND_SERVER: return SG_T_KIND_SERVER;
    case SG_KIND_DOMAIN: return SG_T_KIND_DOMAIN;
    default: return SG_T_KIND_SERVICE; /* as the status screen draws it */
  }
}

/* An item's name as it is shown, from a buffer that may not be ended: at most SG_ITEM_NAME_POINTS code points, a
 * byte below U+0020 as `?`. The parser lets neither through; what it would not have let through either, the check of
 * the whole view below catches. */
static void item_name(const char *name, size_t cap, char *out, size_t out_cap) {
  size_t i, o = 0;
  unsigned cp = 0;
  for (i = 0; i < cap && name[i] && o + 1 < out_cap; i++) {
    unsigned char c = (unsigned char)name[i];
    if ((c & 0xc0) != 0x80 && ++cp > SG_ITEM_NAME_POINTS) break;
    out[o++] = c < 0x20 ? '?' : (char)c;
  }
  out[o] = 0;
}

static void figure(sg_view *v, uint32_t n, const char *label) {
  sg_figure *f = &v->figures[v->figure_count++];
  number(n, f->value, sizeof f->value);
  snprintf(f->label, sizeof f->label, "%s", label);
}

static void more_of(const sg_status_body *b, sg_lang lang, sg_view *v) {
  const sg_status_item *first = &b->items[0];
  char name[SG_ITEM_NAME_POINTS * 4 + 1], num[16];
  size_t len;
  item_name(first->name, sizeof first->name, name, sizeof name);
  if (name[0]) snprintf(v->more, sizeof v->more, sg_text_of(lang, SG_T_VIEW_ITEM_NAMED), sg_text_of(lang, kind_text(first->kind)), name);
  else snprintf(v->more, sizeof v->more, "%s", sg_text_of(lang, kind_text(first->kind)));
  /* The sentence names one service, the first item; every other service of the count is said as a number, also
   * those listed after it (the drawer turns through them; this text is the still summary). */
  if (b->count > 1) {
    number(b->count - 1, num, sizeof num);
    len = strlen(v->more);
    snprintf(v->more + len, sizeof v->more - len, sg_text_of(lang, SG_T_VIEW_AND_MORE), num);
  }
}

/* The view while nothing of the company is shown. */
static void reading(sg_lang lang, sg_view *out) {
  memset(out, 0, sizeof *out);
  snprintf(out->id, sizeof out->id, "%s", SG_VIEW_STATUS_ID);
  out->source = SG_VIEW_SERVICE;
  out->shape.kind = SG_SHAPE_SPHERE;
  out->tone = SG_TONE_NONE;
  snprintf(out->eyebrow, sizeof out->eyebrow, "%s", sg_text_of(lang, SG_T_VIEW_EYEBROW));
  snprintf(out->line, sizeof out->line, "%s", sg_text_of(lang, SG_T_READING));
}

void sg_view_from_status(const sg_status *s, sg_lang lang, sg_view *out) {
  const sg_status_body *b;
  char num[16];
  sg_text line;
  if (lang != SG_LANG_TR && lang != SG_LANG_EN) lang = SG_LANG_TR;
  reading(lang, out);
  if (!s || !s->have || !s->confirmed || s->view != SG_SVIEW_STATUS) return;
  b = &s->body;
  switch (b->label) {
    case SG_LABEL_ALL_CALM: line = SG_T_VIEW_CALM; break;
    case SG_LABEL_DECISIONS_PENDING: line = SG_T_VIEW_DECISIONS; break;
    case SG_LABEL_UNREACHABLE: line = SG_T_VIEW_DOWN; break;
    case SG_LABEL_NO_MONITORING: line = SG_T_VIEW_NO_MONITORING; break;
    case SG_LABEL_MONITORING_PAUSED: line = SG_T_VIEW_PAUSED; break;
    case SG_LABEL_MONITORING_STALE: line = SG_T_VIEW_STALE; break;
    default: return; /* not a label of the status: nothing is guessed */
  }
  /* The tone follows the level whatever `fresh` says: data that is not current must not hide a problem. A calm
   * headline over such data is not a status (spec 7.3) and never gets here. Only unknown is grey. */
  switch (b->level) {
    case SG_LEVEL_CALM: out->tone = SG_TONE_CALM; break;
    case SG_LEVEL_DECISION_PENDING: out->tone = SG_TONE_ATTENTION; break;
    case SG_LEVEL_CRITICAL: out->tone = SG_TONE_CRITICAL; break;
    default: out->tone = SG_TONE_NONE; break;
  }
  number(b->count, num, sizeof num);
  out->line[0] = 0;
  put_line(out, sg_text_of(lang, line), num);
  if (b->label != SG_LABEL_NO_MONITORING) {
    figure(out, b->total, sg_text_of(lang, SG_T_VIEW_FIG_MONITORED));
    figure(out, b->reachable, sg_text_of(lang, SG_T_VIEW_FIG_REACHABLE));
    if (b->level == SG_LEVEL_CRITICAL && b->label == SG_LABEL_UNREACHABLE)
      figure(out, b->count, sg_text_of(lang, SG_T_VIEW_FIG_UNREACHABLE));
  }
  if (b->level == SG_LEVEL_CRITICAL && b->item_count > 0) more_of(b, lang, out);
  /* Only `more` carries text from the hub; a view that is not whole without it loses it, and one that is still not
   * whole says only that the status is being read. */
  if (!sg_view_ok(out)) {
    out->more[0] = 0;
    if (!sg_view_ok(out)) reading(lang, out);
  }
}
