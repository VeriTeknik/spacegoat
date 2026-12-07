/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Internal to the core and its tests. */
#ifndef SG_RELEASE_INTERNAL_H
#define SG_RELEASE_INTERNAL_H

/* 1 when the curve constants sg_release.c holds as bytes (d, 2d, sqrt(-1), B) equal the ones RFC 8032 section 5.1
 * defines, derived here again by exponentiation; 0 otherwise. */
int sg_release_curve_selftest(void);

#endif
