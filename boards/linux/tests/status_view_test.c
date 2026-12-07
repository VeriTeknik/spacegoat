/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The status as a view (spec/device.md 10.7): every view it makes is whole, in both languages, at every extreme. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "sg_status_view.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static unsigned points(const char *s) {
  unsigned n = 0;
  for (; *s; s++) if (((unsigned char)*s & 0xc0) != 0x80) n++;
  return n;
}

/* The emphasised part of the line, as text. */
static void marked(const sg_view *v, char *out, size_t cap) {
  size_t i = 0, o = 0;
  unsigned cp = 0;
  while (v->line[i] && o + 1 < cap) {
    if (((unsigned char)v->line[i] & 0xc0) != 0x80) cp++;
    if (cp > v->mark_start && cp <= (unsigned)v->mark_start + v->mark_len) out[o++] = v->line[i];
    i++;
  }
  out[o] = 0;
}

static void status_of(sg_status *s, sg_level level, sg_label label, uint32_t count) {
  memset(s, 0, sizeof *s);
  s->have = 1;
  s->confirmed = 1;
  s->view = SG_SVIEW_STATUS;
  strcpy(s->body.company, "Example Ltd");
  s->body.level = level;
  s->body.label = label;
  s->body.count = count;
  s->body.fresh = 1;
  s->body.show_names = 1;
  s->body.total = 7;
  s->body.reachable = 6;
}

static void items_of(sg_status *s, unsigned n, int long_names) {
  unsigned i, j;
  s->body.item_count = (uint8_t)n;
  for (i = 0; i < n; i++) {
    s->body.items[i].kind = (sg_kind)(i % 5);
    s->body.items[i].since_unix = 1;
    if (long_names) {
      char *p = s->body.items[i].name;
      for (j = 0; j < SG_ITEM_NAME_POINTS; j++, p += 4) memcpy(p, "\xF0\x9F\x98\x80", 4);
      *p = 0;
    } else {
      s->body.items[i].name[0] = 0;
    }
  }
}

/* A view the status makes is always the status view, whole. */
static int whole(const sg_view *v) {
  return sg_view_ok(v) && strcmp(v->id, "status") == 0 && v->source == SG_VIEW_SERVICE && v->shape.kind == SG_SHAPE_SPHERE &&
         strstr(v->eyebrow, "Example") == NULL && strstr(v->more, "Example") == NULL && strstr(v->line, "Example") == NULL;
}

static const uint32_t extremes[] = {0, 1, 2, 5, 6, 9, 10, 99, 100, 999, 1000, 9999, 99999, 100000, 9999999, 10000000, 123456789, UINT32_MAX};
#define N_EXTREMES (sizeof extremes / sizeof extremes[0])

int main(void) {
  sg_status s;
  sg_view v;
  char buf[256];
  unsigned lang, level, label, n, e, names, fresh, k;
  uint32_t count;
  unsigned longest[SG_LANG_COUNT][6] = {{0}};

  /* Every pair of the vocabulary (and every pair outside it), every count 0..100000, no items and five long ones. */
  for (lang = 0; lang < SG_LANG_COUNT; lang++)
    for (level = 0; level < 4; level++)
      for (label = 0; label < 6; label++)
        for (names = 0; names < 2; names++)
          for (count = 0; count <= 100000; count++) {
            int ok;
            status_of(&s, (sg_level)level, (sg_label)label, count);
            if (names) items_of(&s, 5, 1);
            sg_view_from_status(&s, (sg_lang)lang, &v);
            ok = whole(&v);
            checked++;
            if (!ok) {
              CHECK(ok);
              printf("  lang %u level %u label %u count %u: \"%s\" / \"%s\"\n", lang, level, label, (unsigned)count, v.line, v.more);
              goto out_full;
            }
          }
out_full:

  /* At the extremes: every count of the table, 0 to 5 items, names long, empty, or of plain letters; fresh or not;
   * monitored numbers at their largest. */
  for (lang = 0; lang < SG_LANG_COUNT; lang++)
    for (level = 0; level < 4; level++)
      for (label = 0; label < 6; label++)
        for (e = 0; e < N_EXTREMES; e++)
          for (n = 0; n <= SG_STATUS_ITEMS_MAX; n++)
            for (names = 0; names < 2; names++)
              for (fresh = 0; fresh < 2; fresh++)
                for (k = 0; k < N_EXTREMES; k++) {
                  status_of(&s, (sg_level)level, (sg_label)label, extremes[e]);
                  items_of(&s, n, (int)names);
                  s.body.fresh = (uint8_t)fresh;
                  s.body.total = extremes[k];
                  s.body.reachable = extremes[N_EXTREMES - 1 - k];
                  s.body.not_live = extremes[k];
                  sg_view_from_status(&s, (sg_lang)lang, &v);
                  checked++;
                  if (!whole(&v)) {
                    CHECK(whole(&v));
                    printf("  lang %u level %u label %u count %u items %u: \"%s\" / \"%s\"\n", lang, level, label,
                           (unsigned)extremes[e], n, v.line, v.more);
                    goto out_extremes;
                  }
                  if (points(v.line) > longest[lang][label]) longest[lang][label] = points(v.line);
                }
out_extremes:
  /* The lines of the vocabulary fit in 48 code points at their largest number. */
  for (lang = 0; lang < SG_LANG_COUNT; lang++)
    for (label = 0; label < 6; label++) CHECK(longest[lang][label] >= 1 && longest[lang][label] <= SG_VIEW_LINE_POINTS);

  /* The tone follows the level; unknown, and a status that is not fresh, have none. */
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 6);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_CALM);
  status_of(&s, SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, 2);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_ATTENTION);
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 1);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_CRITICAL);
  for (label = SG_LABEL_NO_MONITORING; label <= SG_LABEL_MONITORING_STALE; label++) {
    status_of(&s, SG_LEVEL_UNKNOWN, (sg_label)label, 0);
    sg_view_from_status(&s, SG_LANG_EN, &v);
    CHECK(v.tone == SG_TONE_NONE);
  }
  /* Data that is not current does not hide a problem: the tone follows the level whatever `fresh` says. */
  status_of(&s, SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, 2);
  s.body.fresh = 0;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_ATTENTION);
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 2);
  s.body.fresh = 0;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_CRITICAL);
  status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_STALE, 0);
  s.body.fresh = 0;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.tone == SG_TONE_NONE);

  /* The eyebrow is the device's word for the status, never the company. */
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 6);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.eyebrow, "Durum") == 0);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.eyebrow, "Status") == 0);

  /* The line says what the status screen says, and the word that carries the state is emphasised. */
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 6);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.line, "6 hizmet çalışıyor") == 0);
  marked(&v, buf, sizeof buf);
  CHECK(strcmp(buf, "çalışıyor") == 0);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.line, "Services running: 6") == 0);
  marked(&v, buf, sizeof buf);
  CHECK(strcmp(buf, "running") == 0);
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 2);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.line, "2 hizmete ulaşılamıyor") == 0);
  marked(&v, buf, sizeof buf);
  CHECK(strcmp(buf, "ulaşılamıyor") == 0);
  status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED, 3);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.line, "Monitoring paused (services: 3)") == 0);
  status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_NO_MONITORING, 0);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.line, "İzlenen hizmet yok") == 0);
  /* A number too long for a figure is written as its largest and a plus, in the line as in the figures. */
  status_of(&s, SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, 10000000);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.line, "9999999+ karar bekliyor") == 0);
  status_of(&s, SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, 9999999);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.line, "Decisions waiting: 9999999") == 0);

  /* Figures: watched and reachable while there is monitoring; critical adds the unreachable count. */
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 6);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.figure_count == 2);
  CHECK(strcmp(v.figures[0].value, "7") == 0 && strcmp(v.figures[0].label, "İzlenen") == 0);
  CHECK(strcmp(v.figures[1].value, "6") == 0 && strcmp(v.figures[1].label, "Ulaşılabilen") == 0);
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 3);
  s.body.total = 4294967295u;
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(v.figure_count == 3);
  CHECK(strcmp(v.figures[0].value, "9999999+") == 0 && strcmp(v.figures[0].label, "Monitored") == 0);
  CHECK(strcmp(v.figures[1].label, "Reachable") == 0);
  CHECK(strcmp(v.figures[2].value, "3") == 0 && strcmp(v.figures[2].label, "Unreachable") == 0);
  status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_NO_MONITORING, 0);
  s.body.total = s.body.reachable = 0;
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(v.figure_count == 0);
  for (lang = 0; lang < SG_LANG_COUNT; lang++)
    for (label = 0; label < 6; label++) {
      unsigned i;
      status_of(&s, SG_LEVEL_CRITICAL, (sg_label)label, 1);
      sg_view_from_status(&s, (sg_lang)lang, &v);
      for (i = 0; i < v.figure_count; i++) CHECK(points(v.figures[i].label) <= SG_VIEW_FIGURE_LABEL_POINTS);
    }

  /* More: the first item, and how many services the sentence does not name (the count less the one named). */
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 4);
  s.body.item_count = 1;
  s.body.items[0].kind = SG_KIND_VPS;
  strcpy(s.body.items[0].name, "svc-a");
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.more, "Sanal sunucu: svc-a, +3 hizmet daha") == 0);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.more, "Virtual server: svc-a, +3 more") == 0);
  /* Five down, three listed: four are not in the sentence. */
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 5);
  items_of(&s, 3, 0);
  s.body.items[0].kind = SG_KIND_VPS;
  strcpy(s.body.items[0].name, "svc-a");
  strcpy(s.body.items[1].name, "svc-b");
  strcpy(s.body.items[2].name, "svc-c");
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.more, "Sanal sunucu: svc-a, +4 hizmet daha") == 0);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.more, "Virtual server: svc-a, +4 more") == 0);
  /* One down, one listed: nothing more to say. */
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 1);
  s.body.item_count = 1;
  s.body.items[0].kind = SG_KIND_VPS;
  strcpy(s.body.items[0].name, "svc-a");
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(strcmp(v.more, "Virtual server: svc-a") == 0);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.more, "Sanal sunucu: svc-a") == 0);
  s.body.items[0].name[0] = 0;
  s.body.count = 2;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(strcmp(v.more, "Sanal sunucu, +1 hizmet daha") == 0);
  s.body.item_count = 0;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.more[0] == 0);
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 6);
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(v.more[0] == 0);
  /* A name the parser would never let through still leaves a whole view. */
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 1);
  s.body.item_count = 1;
  strcpy(s.body.items[0].name, "a\x01" "b\xff");
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(whole(&v));

  /* While no status is shown, nothing of the company is: before confirmation, when the hub cannot be read. */
  status_of(&s, SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 3);
  s.view = SG_SVIEW_CONFIRM;
  sg_view_from_status(&s, SG_LANG_TR, &v);
  CHECK(whole(&v) && v.tone == SG_TONE_NONE && v.figure_count == 0 && v.more[0] == 0);
  CHECK(strcmp(v.line, "Durum okunuyor") == 0);
  status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 3);
  s.view = SG_SVIEW_UNREACHABLE;
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(whole(&v) && v.tone == SG_TONE_NONE && v.figure_count == 0);
  memset(&s, 0, sizeof s);
  sg_view_from_status(&s, SG_LANG_EN, &v);
  CHECK(whole(&v) && v.tone == SG_TONE_NONE);
  sg_view_from_status(NULL, SG_LANG_EN, &v);
  CHECK(whole(&v) && v.tone == SG_TONE_NONE);

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
