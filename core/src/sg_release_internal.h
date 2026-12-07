/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Internal to the core and its tests. */
#ifndef SG_RELEASE_INTERNAL_H
#define SG_RELEASE_INTERNAL_H

#include <stdint.h>

/* The curve constants as bytes, little endian: d, 2d, sqrt(-1), B's x and B's encoding (its y, sign bit 0). */
typedef struct {
  uint8_t d[32], d2[32], sqrt_m1[32], base_x[32], base[32];
} sg_release_curve_bytes;

/* The constants sg_release.c holds. */
void sg_release_curve_written(sg_release_curve_bytes *out);

/* 1 when each constant given equals the one RFC 8032 section 5.1 defines, derived here again by exponentiation;
 * 0 otherwise. A test hands it a wrong constant. */
int sg_release_curve_check(const sg_release_curve_bytes *b);

/* sg_release_curve_check over the constants sg_release.c holds (d, 2d, sqrt(-1), B). */
int sg_release_curve_selftest(void);

#endif
