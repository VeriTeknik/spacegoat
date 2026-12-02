/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host check: every character of every screen text has a glyph in both screen fonts. A missing glyph is drawn as
 * an empty box, which is how the first build showed Turkish. Build: see the CI job, or
 *   cc -I main -I ../common tests/font_coverage.c main/sg_glyph.c ../common/sg_strings.c main/third_party/u8g2_fonts/sg_fonts.c -o /tmp/fc && /tmp/fc */
#include <stdint.h>
#include <stdio.h>

#include "sg_glyph.h"
#include "sg_strings.h"
#include "third_party/u8g2_fonts/sg_fonts.h"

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
          if (!sg_glyph_has(fonts[f].data, cp)) { printf("lang %d text %d: U+%04X missing from the %s font\n", lang, id, cp, fonts[f].name); bad++; }
      }
    }
  }
  /* The check checks: a letter no screen font has must be reported. */
  if (sg_glyph_has(sg_font_helvR10_te, 0x4E2D)) { printf("self-check failed\n"); bad++; }
  printf("%d characters checked, %d problems\n", seen, bad);
  return bad != 0;
}
