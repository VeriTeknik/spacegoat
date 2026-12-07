/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check that the status screen cuts none of its texts: for every label, in every language, with counts up to the
 * largest a view writes, the view's line fits the width the screen gives it in one of the ways ui.cpp tries (the
 * large font on one line, the small font on one, the small font on two broken at a space), and the eyebrow fits on
 * one line of the small font. Widths are measured as the display library measures them, from the fonts' own glyphs.
 * Build: see the CI job, or
 *   cc -I main -I ../common -I ../../core/include tests/status_line_width.c ../common/sg_status_view.c \
 *      ../common/sg_strings.c ../../core/src/sg_view.c main/third_party/u8g2_fonts/sg_fonts.c -o /tmp/slw && /tmp/slw
 */
#include <stdio.h>
#include <string.h>

#include "sg_status_view.h"
#include "third_party/u8g2_fonts/sg_fonts.h"

#define WIDTH (320 - 16) /* as ui.cpp's sentence() and centered() */

/* A u8g2 glyph's bit fields, read as u8g2 reads them. */
typedef struct {
  const uint8_t *p;
  unsigned bit;
} bits;

static unsigned take(bits *b, unsigned cnt) {
  unsigned v = *b->p >> b->bit, end = b->bit + cnt;
  if (end >= 8) {
    b->p++;
    v |= (unsigned)*b->p << (8 - b->bit);
    end -= 8;
  }
  b->bit = end;
  return v & ((1u << cnt) - 1u);
}

static int take_signed(bits *b, unsigned cnt) { return (int)take(b, cnt) - (1 << (cnt - 1)); }

/* The glyph's bit data, or NULL: the lookup of main/sg_glyph.c. */
static const uint8_t *glyph(const uint8_t *f, unsigned enc) {
  const uint8_t *font = f + 23, *lut;
  unsigned e;
  if (enc <= 255) {
    if (enc >= 'a') font += (unsigned)(f[19] << 8) | f[20];
    else if (enc >= 'A') font += (unsigned)(f[17] << 8) | f[18];
    for (; font[1]; font += font[1])
      if (font[0] == enc) return font + 2;
    return NULL;
  }
  font += (unsigned)(f[21] << 8) | f[22];
  lut = font;
  do {
    font += (unsigned)(lut[0] << 8) + lut[1];
    e = (unsigned)(lut[2] << 8) + lut[3];
    lut += 4;
  } while (e < enc);
  for (; 0 != (e = (unsigned)(font[0] << 8) + font[1]); font += font[2])
    if (e == enc) return font + 3;
  return NULL;
}

/* Strict UTF-8, one code point; bytes used, 0 at the end or on a fault. */
static int decode(const unsigned char *s, unsigned *cp) {
  if (!s[0]) return 0;
  if (s[0] < 0x80) { *cp = s[0]; return 1; }
  if ((s[0] & 0xE0) == 0xC0) { *cp = (unsigned)(s[0] & 0x1F) << 6 | (s[1] & 0x3F); return 2; }
  if ((s[0] & 0xF0) == 0xE0) { *cp = (unsigned)(s[0] & 0x0F) << 12 | (unsigned)(s[1] & 0x3F) << 6 | (s[2] & 0x3F); return 3; }
  return 0;
}

/* The width of `n` bytes of `text`, as LGFXBase::text_width counts it at text size 1. -1: a glyph is missing. */
static int width(const uint8_t *f, const char *text, size_t n) {
  const unsigned char *s = (const unsigned char *)text, *end = s + n;
  int left = 0, right = 0;
  while (s < end) {
    unsigned cp = 0;
    int used = decode(s, &cp), w, xo, adv;
    const uint8_t *g;
    bits b;
    if (!used) return -1;
    s += used;
    if (!(g = glyph(f, cp))) return -1;
    b.p = g;
    b.bit = 0;
    w = (int)take(&b, f[4]);
    (void)take(&b, f[5]);
    xo = take_signed(&b, f[6]);
    (void)take_signed(&b, f[7]);
    adv = take_signed(&b, f[8]);
    if (left == 0 && right == 0 && xo < 0) left = right = -xo;
    right = left + (adv > w + xo ? adv : w + xo);
    left += adv;
  }
  return right;
}

static int failures, checks;

/* How ui.cpp's sentence() would set `line`: 2 the large font, 1 the small font on one line, 0 on two, -1 not at all. */
static int setting(const char *line, int *widest) {
  const size_t len = strlen(line);
  size_t i, at_space = 0, rest;
  int w = width(sg_font_helvB18_te, line, len);
  *widest = w;
  if (w >= 0 && w <= WIDTH) return 2;
  w = width(sg_font_helvR10_te, line, len);
  *widest = w;
  if (w >= 0 && w <= WIDTH) return 1;
  for (i = 1; i < len; i++)
    if (line[i] == ' ' && width(sg_font_helvR10_te, line, i) <= WIDTH) at_space = i;
  if (!at_space) return -1;
  rest = at_space;
  while (line[rest] == ' ') rest++;
  w = width(sg_font_helvR10_te, line + rest, len - rest);
  *widest = w;
  return w >= 0 && w <= WIDTH ? 0 : -1;
}

int main(void) {
  static const struct { sg_level level; sg_label label; } heads[] = {
      {SG_LEVEL_CALM, SG_LABEL_ALL_CALM},           {SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING},
      {SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE},    {SG_LEVEL_UNKNOWN, SG_LABEL_NO_MONITORING},
      {SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED}, {SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_STALE}};
  static const uint32_t counts[] = {0, 1, 9, 10, 999, 1000000, 9999999, 10000000, 4294967295u};
  static const char *settings[] = {"two small lines", "one small line", "one large line"};
  static sg_status s;
  static sg_view v;
  int used[3] = {0, 0, 0};
  for (int lang = 0; lang < SG_LANG_COUNT; lang++)
    for (unsigned h = 0; h < sizeof heads / sizeof heads[0]; h++)
      for (unsigned c = 0; c < sizeof counts / sizeof counts[0]; c++) {
        int widest = 0, how;
        memset(&s, 0, sizeof s);
        s.have = s.confirmed = 1;
        s.view = SG_SVIEW_STATUS;
        s.body.level = heads[h].level;
        s.body.label = heads[h].label;
        s.body.count = counts[c] ? counts[c] : (heads[h].level == SG_LEVEL_CRITICAL ? 1 : 0);
        s.body.fresh = 1;
        s.body.show_names = 1;
        snprintf(s.body.company, sizeof s.body.company, "Example Ltd");
        snprintf(s.body.revision, sizeof s.body.revision, "0123456789abcdef");
        sg_view_from_status(&s, (sg_lang)lang, &v);
        /* The line measured is the label's sentence with its number, not a stand-in: a sentence that did not make a
         * whole view would come back as "reading the status", which fits. */
        {
          static const sg_text texts[] = {SG_T_VIEW_CALM, SG_T_VIEW_DECISIONS, SG_T_VIEW_DOWN, SG_T_VIEW_NO_MONITORING,
                                          SG_T_VIEW_PAUSED, SG_T_VIEW_STALE};
          char num[16], raw[256], want[256];
          size_t i, o = 0;
          if (s.body.count > SG_STATUS_VIEW_NUMBER_MAX) snprintf(num, sizeof num, "%u+", (unsigned)SG_STATUS_VIEW_NUMBER_MAX);
          else snprintf(num, sizeof num, "%u", (unsigned)s.body.count);
          snprintf(raw, sizeof raw, sg_text_of((sg_lang)lang, texts[h]), num);
          for (i = 0; raw[i]; i++)
            if (raw[i] != '*') want[o++] = raw[i];
          want[o] = 0;
          checks++;
          if (strcmp(v.line, want) != 0) {
            printf("FAIL lang %d label %d count %u: the line is \"%s\", not \"%s\"\n", lang, (int)heads[h].label, (unsigned)counts[c], v.line, want);
            failures++;
          }
        }
        how = setting(v.line, &widest);
        checks++;
        if (how < 0) {
          printf("FAIL lang %d label %d count %u: \"%s\" does not fit (%d px)\n", lang, (int)heads[h].label, (unsigned)counts[c], v.line, widest);
          failures++;
        } else {
          used[how]++;
        }
        checks++;
        if (width(sg_font_helvR10_te, v.eyebrow, strlen(v.eyebrow)) > WIDTH || width(sg_font_helvR10_te, v.eyebrow, strlen(v.eyebrow)) < 0) {
          printf("FAIL lang %d: the eyebrow \"%s\" does not fit\n", lang, v.eyebrow);
          failures++;
        }
        if (c == sizeof counts / sizeof counts[0] - 1)
          printf("lang %d label %d: \"%s\", %s\n", lang, (int)heads[h].label, v.line, how >= 0 ? settings[how] : "cut");
      }
  /* The measure measures: a line of the widest letters is wider than the screen in both fonts. */
  checks++;
  if (width(sg_font_helvB18_te, "WWWWWWWWWWWWWWWWWWWW", 20) <= WIDTH || width(sg_font_helvR10_te, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", 30) <= WIDTH ||
      width(sg_font_helvR10_te, "i", 1) <= 0) {
    printf("FAIL the width measure does not measure\n");
    failures++;
  }
  printf("lines set: %d on one large line, %d on one small line, %d on two small lines; %d checks, %d failed\n", used[2], used[1],
         used[0], checks, failures);
  return failures != 0;
}
