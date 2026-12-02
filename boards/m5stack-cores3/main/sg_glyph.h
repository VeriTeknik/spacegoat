/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SG_GLYPH_H
#define SG_GLYPH_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Whether a u8g2 font holds a glyph for a code point: the lookup the display library does. A code point without
 * one would be drawn as nothing at all, so text from outside (a company or service name) is checked first. */
int sg_glyph_has(const uint8_t *font, unsigned code_point);
#ifdef __cplusplus
}
#endif
#endif
