/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg_glyph.h"

int sg_glyph_has(const uint8_t *f, unsigned enc) {
  const uint8_t *font = f + 23;
  const uint8_t *lut;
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
  lut = font;
  do {
    font += (unsigned)(lut[0] << 8) + lut[1];
    e = (unsigned)(lut[2] << 8) + lut[3];
    lut += 4;
  } while (e < enc);
  for (; 0 != (e = (unsigned)(font[0] << 8) + font[1]); font += font[2])
    if (e == enc) return 1;
  return 0;
}
