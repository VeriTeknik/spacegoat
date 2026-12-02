/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host check: every character of every screen text has a glyph in both screen fonts. A missing glyph is drawn as
 * an empty box, which is how the first build showed Turkish. Build: see the CI job, or
 *   cc -I main tests/font_coverage.c main/sg_strings.c main/third_party/u8g2_fonts/sg_fonts.c -o /tmp/fc && /tmp/fc */
#include <stdint.h>
#include <stdio.h>

#include "sg_strings.h"
#include "third_party/u8g2_fonts/sg_fonts.h"

/* The lookup the display library does for a u8g2 font. */
static int has_glyph(const uint8_t *f, unsigned enc) {
  const uint8_t *font = f + 23;
  unsigned e;
  if (enc <= 255) {
    if (enc >= 'a') font += (unsigned)(f[19] << 8) | f[20];
    else if (enc >= 'A') font += (unsigned)(f[17] << 8) | f[18];
    for (; font[1]; font += font[1])
      if (font[0] == enc) return 1;
    return 0;
  }
  if (enc > 0xFFFF) return 0;
  font += (unsigned)(f[21] << 8) | f[22];
  const uint8_t *lut = font;
  do {
    font += (unsigned)(lut[0] << 8) + lut[1];
    e = (unsigned)(lut[2] << 8) + lut[3];
    lut += 4;
  } while (e < enc);
  for (; 0 != (e = (unsigned)(font[0] << 8) + font[1]); font += font[2])
    if (e == enc) return 1;
  return 0;
}

/* Strict UTF-8, one code point; returns bytes used or 0. */
static int decode(const unsigned char *s, unsigned *cp) {
  if (s[0] < 0x80) { *cp = s[0]; return 1; }
  if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) { *cp = (unsigned)(s[0] & 0x1F) << 6 | (s[1] & 0x3F); return *cp >= 0x80 ? 2 : 0; }
  if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
    *cp = (unsigned)(s[0] & 0x0F) << 12 | (unsigned)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    return *cp >= 0x800 ? 3 : 0;
  }
  return 0;
}

int main(void) {
  static const struct { const char *name; const uint8_t *data; } fonts[] = {
      {"text", sg_font_helvR10_te}, {"title", sg_font_helvB18_te}};
  int bad = 0, seen = 0;
  for (int lang = 0; lang < SG_LANG_COUNT; lang++) {
    for (int id = 0; id < SG_T_COUNT; id++) {
      const unsigned char *s = (const unsigned char *)sg_text_of((sg_lang)lang, (sg_text)id);
      while (*s) {
        unsigned cp = 0;
        int n = decode(s, &cp);
        if (!n) { printf("lang %d text %d: not UTF-8\n", lang, id); bad++; break; }
        s += n;
        seen++;
        for (unsigned f = 0; f < sizeof fonts / sizeof fonts[0]; f++)
          if (!has_glyph(fonts[f].data, cp)) { printf("lang %d text %d: U+%04X missing from the %s font\n", lang, id, cp, fonts[f].name); bad++; }
      }
    }
  }
  /* The check checks: a letter no screen font has must be reported. */
  if (has_glyph(sg_font_helvR10_te, 0x4E2D)) { printf("self-check failed\n"); bad++; }
  printf("%d characters checked, %d problems\n", seen, bad);
  return bad != 0;
}
