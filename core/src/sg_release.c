/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The release check of spec/update.md. One pass reads the envelope strictly (section 4, step 1); the steps that
 * follow are taken in the order of section 4, the first that applies giving the result. Nothing is allocated, and
 * nothing the caller holds is written unless the result is ok.
 *
 * The signature is verified with the cofactorless equation of update.md section 3 (export.md section 5): the
 * encoding of [S]B - [k]A must equal R byte for byte; R is decoded only to refuse an R of small order (section 3). Monocypher's own check is cofactored (it
 * decodes R and compares [8](R' - R) with the neutral point) and accepts a public key whose y is not below p, so it
 * cannot give this verdict. The group arithmetic for it is below; Monocypher gives SHA-512 and the reduction mod L.
 */
#include <string.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "sg/core.h"
#include "sg/release.h"
#include "sg_json.h"
#include "sg_release_internal.h"

static const char PREFIX[] = "spacegoat-release/v1\n";

const char *sg_release_result_code(sg_release_result result) {
  switch (result) {
    case SG_REL_OK: return "ok";
    case SG_REL_MALFORMED: return "malformed";
    case SG_REL_BUSY: return "busy";
    case SG_REL_UNKNOWN_KEY: return "unknown_key";
    case SG_REL_BAD_SIGNATURE: return "bad_signature";
    case SG_REL_WRONG_FAMILY: return "wrong_family";
    case SG_REL_WRONG_MODEL: return "wrong_model";
    case SG_REL_NOT_NEWER: return "not_newer";
    case SG_REL_FAILED_BEFORE: return "failed_before";
    case SG_REL_NEEDS_INTERMEDIATE: return "needs_intermediate";
  }
  return "malformed";
}

/* ==== the field GF(2^255 - 19) ====
 * Sixteen limbs of 16 bits, little endian. After every operation each limb is at most 2^16 + 37; the value is
 * reduced mod p only when it is written out. Unsigned arithmetic throughout, and variable time: nothing here is
 * secret. */

typedef uint32_t fe[16];

/* 4p, limb by limb: added before a subtraction, so that no limb goes below zero. */
static const uint32_t FOUR_P[16] = {0x3ffb4, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc,
                                    0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x3fffc, 0x1fffc};
static const uint32_t P_LIMBS[16] = {0xffed, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff,
                                     0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x7fff};

/* Carries `passes` times; 2^256 is 38 mod p, so the carry out of the top limb comes back into the first times 38. */
static void carry(uint64_t t[16], int passes) {
  int pass, i;
  for (pass = 0; pass < passes; pass++) {
    for (i = 0; i < 16; i++) {
      uint64_t c = t[i] >> 16;
      t[i] &= 0xffff;
      if (i < 15) t[i + 1] += c;
      else t[0] += 38 * c;
    }
  }
}

static void store(fe o, uint64_t t[16]) {
  int i;
  carry(t, 2);
  for (i = 0; i < 16; i++) o[i] = (uint32_t)t[i];
}

static void fe_set(fe o, uint32_t small) {
  memset(o, 0, sizeof(fe));
  o[0] = small & 0xffff;
  o[1] = small >> 16;
}

static void fe_copy(fe o, const fe a) { memcpy(o, a, sizeof(fe)); }

static void fe_add(fe o, const fe a, const fe b) {
  uint64_t t[16];
  int i;
  for (i = 0; i < 16; i++) t[i] = (uint64_t)a[i] + b[i];
  store(o, t);
}

static void fe_sub(fe o, const fe a, const fe b) {
  uint64_t t[16];
  int i;
  for (i = 0; i < 16; i++) t[i] = (uint64_t)a[i] + FOUR_P[i] - b[i];
  store(o, t);
}

static void fe_mul(fe o, const fe a, const fe b) {
  uint64_t t[31];
  int i, j;
  memset(t, 0, sizeof t);
  for (i = 0; i < 16; i++) {
    for (j = 0; j < 16; j++) t[i + j] += (uint64_t)a[i] * b[j];
  }
  for (i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
  store(o, t);
}

static void fe_neg(fe o, const fe a) {
  fe zero;
  fe_set(zero, 0);
  fe_sub(o, zero, a);
}

/* a^e, e little endian. */
static void fe_pow(fe o, const fe a, const uint8_t e[32]) {
  fe r;
  int bit;
  fe_set(r, 1);
  for (bit = 255; bit >= 0; bit--) {
    fe_mul(r, r, r);
    if ((e[bit / 8] >> (bit % 8)) & 1) fe_mul(r, r, a);
  }
  fe_copy(o, r);
}

/* p - 2, (p - 5) / 8 and (p - 1) / 4, little endian. */
static const uint8_t EXP_INV[32] = {0xeb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                    0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f};
static const uint8_t EXP_SQRT[32] = {0xfd, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                     0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x0f};
static const uint8_t EXP_SQRT_M1[32] = {0xfb, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x1f};

/* The value mod p, as its 32 little-endian bytes. */
static void fe_pack(uint8_t out[32], const fe a) {
  uint64_t t[16];
  int i, round;
  for (i = 0; i < 16; i++) t[i] = a[i];
  /* Three passes leave every limb below 2^16: the value is then below 2^256, which is less than 3p. */
  carry(t, 3);
  for (round = 0; round < 2; round++) {
    uint64_t m[16];
    int borrow = 0;
    for (i = 0; i < 16; i++) {
      int64_t v = (int64_t)t[i] - (int64_t)P_LIMBS[i] - borrow;
      borrow = v < 0;
      m[i] = (uint64_t)(borrow ? v + 65536 : v);
    }
    if (!borrow) memcpy(t, m, sizeof t);
  }
  for (i = 0; i < 16; i++) {
    out[2 * i] = (uint8_t)(t[i] & 0xff);
    out[2 * i + 1] = (uint8_t)(t[i] >> 8);
  }
}

/* The low 255 bits of `s`; the top bit is the caller's. */
static void fe_unpack(fe o, const uint8_t s[32]) {
  int i;
  for (i = 0; i < 16; i++) o[i] = (uint32_t)s[2 * i] | ((uint32_t)s[2 * i + 1] << 8);
  o[15] &= 0x7fff;
}

static int fe_equal(const fe a, const fe b) {
  uint8_t x[32], y[32];
  fe_pack(x, a);
  fe_pack(y, b);
  return memcmp(x, y, 32) == 0;
}

static int fe_is_zero(const fe a) {
  static const uint8_t zero[32] = {0};
  uint8_t x[32];
  fe_pack(x, a);
  return memcmp(x, zero, 32) == 0;
}

static int fe_odd(const fe a) {
  uint8_t x[32];
  fe_pack(x, a);
  return x[0] & 1;
}

/* ==== the curve -x^2 + y^2 = 1 + d x^2 y^2, in extended coordinates (X : Y : Z : T), x = X/Z, y = Y/Z, xy = T/Z ==== */

typedef struct { fe x, y, z, t; } point;

/* The constants of RFC 8032 section 5.1: d = -121665 / 121666, 2d, sqrt(-1) = 2^((p - 1) / 4), and B (y = 4/5, x
 * even). They are written out below as bytes; sg_release_curve_selftest derives each again from its definition and
 * compares. */
typedef struct { fe d, d2, sqrt_m1; point base; } curve;

static void point_neutral(point *p) {
  fe_set(p->x, 0);
  fe_set(p->y, 1);
  fe_set(p->z, 1);
  fe_set(p->t, 0);
}

/* The addition of RFC 8032 section 5.1.4; it is complete on this curve, so it also doubles. */
static void point_add(point *o, const point *p, const point *q, const curve *k) {
  fe a, b, c, d, e, f, g, h, s;
  fe_sub(a, p->y, p->x);
  fe_sub(s, q->y, q->x);
  fe_mul(a, a, s);
  fe_add(b, p->y, p->x);
  fe_add(s, q->y, q->x);
  fe_mul(b, b, s);
  fe_mul(c, p->t, k->d2);
  fe_mul(c, c, q->t);
  fe_mul(d, p->z, q->z);
  fe_add(d, d, d);
  fe_sub(e, b, a);
  fe_sub(f, d, c);
  fe_add(g, d, c);
  fe_add(h, b, a);
  fe_mul(o->x, e, f);
  fe_mul(o->y, g, h);
  fe_mul(o->t, e, h);
  fe_mul(o->z, f, g);
}

/* [n]P, n little endian. */
static void point_mul(point *o, const point *p, const uint8_t n[32], const curve *k) {
  point r;
  int bit;
  point_neutral(&r);
  for (bit = 255; bit >= 0; bit--) {
    point_add(&r, &r, &r, k);
    if ((n[bit / 8] >> (bit % 8)) & 1) point_add(&r, &r, p, k);
  }
  *o = r;
}

/* RFC 8032 section 5.1.2. */
static void point_encode(uint8_t out[32], const point *p) {
  fe zi, x, y;
  fe_pow(zi, p->z, EXP_INV);
  fe_mul(x, p->x, zi);
  fe_mul(y, p->y, zi);
  fe_pack(out, y);
  out[31] = (uint8_t)(out[31] | (fe_odd(x) << 7));
}

/* y, the low 255 bits, is below p = 2^255 - 19. */
static int below_p(const uint8_t s[32]) {
  int i;
  if ((s[31] & 0x7f) != 0x7f) return 1;
  for (i = 30; i >= 1; i--) if (s[i] != 0xff) return 1;
  return s[0] < 0xed;
}

/* RFC 8032 section 5.1.3: a y not below p, a y with no point, and x = 0 with the sign bit set all fail. */
static int point_decode(point *o, const uint8_t s[32], const curve *k) {
  fe one, y, y2, u, v, v3, x, vx2, w, neg_u;
  int sign = s[31] >> 7;
  if (!below_p(s)) return 0;
  fe_unpack(y, s);
  fe_set(one, 1);
  fe_mul(y2, y, y);
  fe_sub(u, y2, one);
  fe_mul(v, y2, k->d);
  fe_add(v, v, one);
  fe_mul(v3, v, v);
  fe_mul(v3, v3, v);      /* v^3 */
  fe_mul(w, v3, v3);
  fe_mul(w, w, v);        /* v^7 */
  fe_mul(w, w, u);        /* u v^7 */
  fe_pow(w, w, EXP_SQRT); /* (u v^7)^((p - 5) / 8) */
  fe_mul(x, u, v3);
  fe_mul(x, x, w);
  fe_mul(vx2, x, x);
  fe_mul(vx2, vx2, v);
  fe_neg(neg_u, u);
  if (fe_equal(vx2, neg_u)) fe_mul(x, x, k->sqrt_m1);
  else if (!fe_equal(vx2, u)) return 0;
  if (fe_is_zero(x) && sign) return 0;
  if (fe_odd(x) != sign) fe_neg(x, x);
  fe_copy(o->x, x);
  fe_copy(o->y, y);
  fe_set(o->z, 1);
  fe_mul(o->t, x, y);
  return 1;
}

/* Little endian, below p. */
static const uint8_t CONST_D[32] = {0xa3, 0x78, 0x59, 0x13, 0xca, 0x4d, 0xeb, 0x75, 0xab, 0xd8, 0x41, 0x41, 0x4d, 0x0a, 0x70, 0x00,
                                    0x98, 0xe8, 0x79, 0x77, 0x79, 0x40, 0xc7, 0x8c, 0x73, 0xfe, 0x6f, 0x2b, 0xee, 0x6c, 0x03, 0x52};
static const uint8_t CONST_D2[32] = {0x59, 0xf1, 0xb2, 0x26, 0x94, 0x9b, 0xd6, 0xeb, 0x56, 0xb1, 0x83, 0x82, 0x9a, 0x14, 0xe0, 0x00,
                                     0x30, 0xd1, 0xf3, 0xee, 0xf2, 0x80, 0x8e, 0x19, 0xe7, 0xfc, 0xdf, 0x56, 0xdc, 0xd9, 0x06, 0x24};
static const uint8_t CONST_SQRT_M1[32] = {0xb0, 0xa0, 0x0e, 0x4a, 0x27, 0x1b, 0xee, 0xc4, 0x78, 0xe4, 0x2f, 0xad, 0x06, 0x18, 0x43, 0x2f,
                                          0xa7, 0xd7, 0xfb, 0x3d, 0x99, 0x00, 0x4d, 0x2b, 0x0b, 0xdf, 0xc1, 0x4f, 0x80, 0x24, 0x83, 0x2b};
static const uint8_t CONST_BASE_X[32] = {0x1a, 0xd5, 0x25, 0x8f, 0x60, 0x2d, 0x56, 0xc9, 0xb2, 0xa7, 0x25, 0x95, 0x60, 0xc7, 0x2c, 0x69,
                                         0x5c, 0xdc, 0xd6, 0xfd, 0x31, 0xe2, 0xa4, 0xc0, 0xfe, 0x53, 0x6e, 0xcd, 0xd3, 0x36, 0x69, 0x21};
/* B's encoding, which is also its y. */
static const uint8_t CONST_BASE[32] = {0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66,
                                       0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66};

/* Unpacking only: no exponentiation, and nothing that can fail. */
static void curve_unpack(curve *k, const uint8_t d[32], const uint8_t d2[32], const uint8_t sqrt_m1[32],
                         const uint8_t base_x[32], const uint8_t base[32]) {
  fe_unpack(k->d, d);
  fe_unpack(k->d2, d2);
  fe_unpack(k->sqrt_m1, sqrt_m1);
  fe_unpack(k->base.x, base_x);
  fe_unpack(k->base.y, base);
  fe_set(k->base.z, 1);
  fe_mul(k->base.t, k->base.x, k->base.y);
}

static void curve_init(curve *k) { curve_unpack(k, CONST_D, CONST_D2, CONST_SQRT_M1, CONST_BASE_X, CONST_BASE); }

void sg_release_curve_written(sg_release_curve_bytes *out) {
  memcpy(out->d, CONST_D, 32);
  memcpy(out->d2, CONST_D2, 32);
  memcpy(out->sqrt_m1, CONST_SQRT_M1, 32);
  memcpy(out->base_x, CONST_BASE_X, 32);
  memcpy(out->base, CONST_BASE, 32);
}

int sg_release_curve_check(const sg_release_curve_bytes *b) {
  curve written, derived;
  fe num, den, two, minus_one, sq, y;
  uint8_t y_bytes[32];
  curve_unpack(&written, b->d, b->d2, b->sqrt_m1, b->base_x, b->base);
  fe_set(num, 121665);
  fe_neg(num, num);
  fe_set(den, 121666);
  fe_pow(den, den, EXP_INV);
  fe_mul(derived.d, num, den);
  fe_add(derived.d2, derived.d, derived.d);
  fe_set(two, 2);
  fe_pow(derived.sqrt_m1, two, EXP_SQRT_M1);
  /* B from its definition, y = 4/5 with x even, decoded with the derived constants: nothing taken from `b`. */
  fe_set(num, 4);
  fe_set(den, 5);
  fe_pow(den, den, EXP_INV);
  fe_mul(y, num, den);
  fe_pack(y_bytes, y); /* below p, so its top bit, the sign of x, is 0 */
  if (!point_decode(&derived.base, y_bytes, &derived)) return 0;
  fe_set(minus_one, 1);
  fe_neg(minus_one, minus_one);
  fe_mul(sq, derived.sqrt_m1, derived.sqrt_m1);
  return fe_equal(sq, minus_one) && fe_equal(written.d, derived.d) && fe_equal(written.d2, derived.d2) &&
         fe_equal(written.sqrt_m1, derived.sqrt_m1) && fe_equal(written.base.x, derived.base.x) &&
         fe_equal(written.base.y, derived.base.y) && fe_equal(written.base.t, derived.base.t);
}

int sg_release_curve_selftest(void) {
  sg_release_curve_bytes b;
  sg_release_curve_written(&b);
  return sg_release_curve_check(&b);
}

/* The group order L = 2^252 + 27742317777372353535851937790883648493, little endian. */
static const uint8_t ORDER_L[32] = {0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58, 0xd6, 0x9c, 0xf7,
                                    0xa2, 0xde, 0xf9, 0xde, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10};

static int below_l(const uint8_t s[32]) {
  int i;
  for (i = 31; i >= 0; i--) {
    if (s[i] != ORDER_L[i]) return s[i] < ORDER_L[i];
  }
  return 0;
}

/* ==== the envelope ==== */

typedef struct {
  sg_release_manifest m;
  char sha_hex[65];
  int chip_null;
  uint8_t signature[64];
  size_t key_id_len;
} envelope;

static int is_lower_alnum(char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'); }

/* ^[a-z0-9][a-z0-9-]*$ of `min` to `max` characters. */
static int id_grammar(const char *s, size_t len, size_t min, size_t max) {
  size_t i;
  if (len < min || len > max || !is_lower_alnum(s[0])) return 0;
  for (i = 1; i < len; i++) if (!is_lower_alnum(s[i]) && s[i] != '-') return 0;
  return 1;
}

/* ^[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}$ */
static int version_ok(const char *s) {
  int part, n;
  for (part = 0; part < 3; part++) {
    for (n = 0; *s >= '0' && *s <= '9'; s++) n++;
    if (n < 1 || n > 4) return 0;
    if (part < 2 && *s++ != '.') return 0;
  }
  return *s == 0;
}

static int digits(const char *s, int n, int *out) {
  int i, v = 0;
  for (i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9') return 0;
    v = v * 10 + (s[i] - '0');
  }
  *out = v;
  return 1;
}

/* YYYY-MM-DDTHH:MM:SS.fffZ, a day of the proleptic Gregorian calendar, hours 00-23, minutes and seconds 00-59. */
static int published_at_ok(const char *s, size_t len) {
  static const int DAYS[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int year, month, day, hour, minute, second, millis, last;
  if (len != 24 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' || s[16] != ':' || s[19] != '.' ||
      s[23] != 'Z')
    return 0;
  if (!digits(s, 4, &year) || !digits(s + 5, 2, &month) || !digits(s + 8, 2, &day) || !digits(s + 11, 2, &hour) ||
      !digits(s + 14, 2, &minute) || !digits(s + 17, 2, &second) || !digits(s + 20, 3, &millis))
    return 0;
  if (month < 1 || month > 12 || hour > 23 || minute > 59 || second > 59) return 0;
  last = DAYS[month - 1];
  if (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) last = 29;
  return day >= 1 && day <= last;
}

static int b64url_value(char ch) {
  if (ch >= 'A' && ch <= 'Z') return ch - 'A';
  if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
  if (ch >= '0' && ch <= '9') return ch - '0' + 52;
  if (ch == '-') return 62;
  if (ch == '_') return 63;
  return -1;
}

/* `chars` characters of base64url in their canonical spelling (the unused low bits of the last are zero): `bytes`
 * bytes. `s` holds at least `chars` characters. */
static int decode_b64url(const char *s, int chars, uint8_t *out, int bytes) {
  uint32_t acc = 0;
  int bits = 0, i, n = 0;
  for (i = 0; i < chars; i++) {
    int v = b64url_value(s[i]);
    if (v < 0) return 0;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (n == bytes) return 0;
      out[n++] = (uint8_t)(acc >> bits);
      acc &= (1u << bits) - 1u;
    }
  }
  return n == bytes && bits < 6 && acc == 0;
}

/* 86 characters: 64 bytes. */
static int decode_signature(const char *s, uint8_t out[64]) { return decode_b64url(s, 86, out, 64); }

/* "ed25519:", a key id of protocol.md section 3, ":" and 86 characters. */
static int read_signature(cursor *c, envelope *e) {
  char text[8 + 63 + 1 + 86 + 1];
  const char *id, *colon;
  size_t len;
  if (!read_ascii(c, text, sizeof text, &len)) return 0;
  if (len < 8 || memcmp(text, "ed25519:", 8) != 0) return 0;
  id = text + 8;
  colon = memchr(id, ':', len - 8);
  if (!colon) return 0;
  e->key_id_len = (size_t)(colon - id);
  if (!id_grammar(id, e->key_id_len, 3, 63)) return 0;
  if (len - 8 - e->key_id_len - 1 != 86) return 0;
  memcpy(e->m.key_id, id, e->key_id_len);
  e->m.key_id[e->key_id_len] = 0;
  return decode_signature(colon + 1, e->signature);
}

/* `"key":`, the key's escapes decoded; a key that is not printable ASCII or does not fit is no key of the contract. */
static int read_key(cursor *c, char *key, size_t cap) {
  size_t len;
  skip_space(c);
  if (!read_ascii(c, key, cap, &len)) return 0;
  skip_space(c);
  if (!at(c, ':')) return 0;
  c->p++;
  skip_space(c);
  return 1;
}

static int read_artifact(cursor *c, envelope *e) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    char key[16];
    size_t len;
    int64_t n;
    if (!read_key(c, key, sizeof key)) return 0;
    if (strcmp(key, "sha256") == 0) {
      size_t i;
      ONCE(1u);
      if (!read_ascii(c, e->sha_hex, sizeof e->sha_hex, &len) || len != 64) return 0;
      for (i = 0; i < 64; i++) {
        char ch = e->sha_hex[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return 0;
      }
    } else if (strcmp(key, "size") == 0) {
      ONCE(2u);
      if (!read_int53(c, &n) || n < 1 || n > 4294967295LL) return 0;
      e->m.size = (uint32_t)n;
    } else if (strcmp(key, "format") == 0) {
      ONCE(4u);
      if (!read_ascii(c, e->m.format, sizeof e->m.format, &len)) return 0;
      if (strcmp(e->m.format, "esp-app") != 0 && strcmp(e->m.format, "rauc-bundle") != 0) return 0;
    } else {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 7u;
}

static int read_manifest(cursor *c, envelope *e) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    char key[24];
    size_t len;
    int64_t n;
    if (!read_key(c, key, sizeof key)) return 0;
    if (strcmp(key, "family") == 0) {
      ONCE(1u);
      if (!read_ascii(c, e->m.family, sizeof e->m.family, &len)) return 0;
      if (strcmp(e->m.family, "gosterge") != 0 && strcmp(e->m.family, "hub") != 0) return 0;
    } else if (strcmp(key, "model") == 0) {
      ONCE(2u);
      if (!read_ascii(c, e->m.model, sizeof e->m.model, &len) || !id_grammar(e->m.model, len, 2, 32)) return 0;
    } else if (strcmp(key, "version") == 0) {
      ONCE(4u);
      if (!read_ascii(c, e->m.version, sizeof e->m.version, &len) || !version_ok(e->m.version)) return 0;
    } else if (strcmp(key, "counter") == 0) {
      ONCE(8u);
      if (!read_int53(c, &n) || n < 1) return 0;
      e->m.counter = n;
    } else if (strcmp(key, "minSourceCounter") == 0) {
      ONCE(16u);
      if (!read_int53(c, &n) || n < 0) return 0;
      e->m.min_source_counter = n;
    } else if (strcmp(key, "securityFix") == 0) {
      uint8_t b;
      ONCE(32u);
      if (!read_bool(c, &b)) return 0;
      e->m.security_fix = b;
    } else if (strcmp(key, "chipSecurityVersion") == 0) {
      ONCE(64u);
      if (take(c, "null")) {
        e->chip_null = 1;
        e->m.chip_security_version = -1;
      } else {
        if (!read_int53(c, &n) || n < 0 || n > 15) return 0;
        e->m.chip_security_version = (int)n;
      }
    } else if (strcmp(key, "artifact") == 0) {
      ONCE(128u);
      if (!read_artifact(c, e)) return 0;
    } else if (strcmp(key, "publishedAt") == 0) {
      ONCE(256u);
      if (!read_ascii(c, e->m.published_at, sizeof e->m.published_at, &len)) return 0;
      if (!published_at_ok(e->m.published_at, len)) return 0;
    } else {
      return 0;
    }
    more = object_next(c);
  }
  if (more != 0 || seen != 511u) return 0;
  /* The rules across fields, once the whole object is read. */
  if (e->m.min_source_counter >= e->m.counter) return 0;
  return (strcmp(e->m.family, "gosterge") == 0 && strcmp(e->m.format, "esp-app") == 0) == !e->chip_null;
}

static int read_envelope(const uint8_t *bytes, size_t len, envelope *e) {
  cursor c;
  unsigned seen = 0;
  int more;
  if (len > SG_RELEASE_ENVELOPE_MAX) return 0;
  if (len >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf) return 0;
  if (!is_utf8((const char *)bytes, len)) return 0;
  c.p = (const char *)bytes;
  c.end = c.p + len;
  more = object_open(&c);
  while (more == 1) {
    char key[16];
    if (!read_key(&c, key, sizeof key)) return 0;
    if (strcmp(key, "manifest") == 0) {
      ONCE(1u);
      if (!read_manifest(&c, e)) return 0;
    } else if (strcmp(key, "signature") == 0) {
      ONCE(2u);
      if (!read_signature(&c, e)) return 0;
    } else {
      return 0;
    }
    more = object_next(&c);
  }
  return more == 0 && seen == 3u && at_end(&c);
}

/* ==== the signed message ==== */

static void put(crypto_sha512_ctx *ctx, const char *s) { crypto_sha512_update(ctx, (const uint8_t *)s, strlen(s)); }

/* A non-negative integer in decimal. */
static void put_int(crypto_sha512_ctx *ctx, int64_t v) {
  char text[21];
  int n = (int)sizeof text;
  uint64_t u = (uint64_t)v;
  text[--n] = 0;
  do {
    text[--n] = (char)('0' + (int)(u % 10));
    u /= 10;
  } while (u);
  put(ctx, text + n);
}

static void put_text(crypto_sha512_ctx *ctx, const char *key, const char *value) {
  put(ctx, "\"");
  put(ctx, key);
  put(ctx, "\":\"");
  put(ctx, value);
  put(ctx, "\"");
}

/* "spacegoat-release/v1\n" and the canonical JSON of the manifest (protocol.md section 2): keys sorted, no
 * whitespace. Every value a manifest may hold is ASCII with nothing to escape, so each is written as it was read. */
static void put_message(crypto_sha512_ctx *ctx, const envelope *e) {
  const sg_release_manifest *m = &e->m;
  put(ctx, PREFIX);
  put(ctx, "{\"artifact\":{");
  put_text(ctx, "format", m->format);
  put(ctx, ",");
  put_text(ctx, "sha256", e->sha_hex);
  put(ctx, ",\"size\":");
  put_int(ctx, m->size);
  put(ctx, "},\"chipSecurityVersion\":");
  if (e->chip_null) put(ctx, "null");
  else put_int(ctx, m->chip_security_version);
  put(ctx, ",\"counter\":");
  put_int(ctx, m->counter);
  put(ctx, ",");
  put_text(ctx, "family", m->family);
  put(ctx, ",\"minSourceCounter\":");
  put_int(ctx, m->min_source_counter);
  put(ctx, ",");
  put_text(ctx, "model", m->model);
  put(ctx, ",");
  put_text(ctx, "publishedAt", m->published_at);
  put(ctx, ",\"securityFix\":");
  put(ctx, m->security_fix ? "true" : "false");
  put(ctx, ",");
  put_text(ctx, "version", m->version);
  put(ctx, "}");
}

/* Whether [8]P is the neutral point. */
static int small_order(const point *P, const curve *k) {
  static const uint8_t NEUTRAL[32] = {1};
  point q;
  uint8_t enc[32];
  point_add(&q, P, P, k);
  point_add(&q, &q, &q, k);
  point_add(&q, &q, &q, k);
  point_encode(enc, &q);
  return memcmp(enc, NEUTRAL, 32) == 0;
}

/*
 * export.md section 5, steps 1 to 5, with the two rules update.md section 3 adds:
 *   1. A decodes (RFC 8032 section 5.1.3), its y below p;
 *   +. A is not of small order: [8]A is not the neutral point;
 *   2. S is below L;
 *   +. R is not the encoding of a point of small order. R is read here only for this; a spelling that does not
 *      decode, or decodes from a y not below p, is no point's encoding and fails at step 5 instead;
 *   3. k = SHA-512(R || A || message) mod L;
 *   4-5. the encoding of [S]B - [k]A equals R byte for byte.
 */
static int signature_ok(const envelope *e, const uint8_t public_key[32]) {
  const uint8_t *R = e->signature, *S = e->signature + 32;
  curve k;
  point A, q, sb, ka, r;
  uint8_t enc[32], hash[64], h[32];
  crypto_sha512_ctx ctx;
  curve_init(&k);
  if (!point_decode(&A, public_key, &k)) return 0;
  if (small_order(&A, &k)) return 0;
  if (!below_l(S)) return 0;
  if (point_decode(&r, R, &k) && small_order(&r, &k)) return 0;
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, R, 32);
  crypto_sha512_update(&ctx, public_key, 32);
  put_message(&ctx, e);
  crypto_sha512_final(&ctx, hash);
  crypto_eddsa_reduce(h, hash);
  fe_neg(A.x, A.x); /* -A */
  fe_neg(A.t, A.t);
  point_mul(&sb, &k.base, S, &k);
  point_mul(&ka, &A, h, &k);
  point_add(&q, &sb, &ka, &k);
  point_encode(enc, &q);
  return memcmp(enc, R, 32) == 0;
}

/* The embedded key whose id is, in full, the one named; NULL when none is. An id that does not end within its
 * buffer names nothing. */
static const sg_release_key *find_key(const envelope *e, const sg_release_key *keys, size_t key_count) {
  size_t i;
  for (i = 0; i < key_count; i++) {
    size_t n = 0;
    while (n < sizeof keys[i].key_id && keys[i].key_id[n]) n++;
    if (n == sizeof keys[i].key_id) continue;
    if (n == e->key_id_len && memcmp(keys[i].key_id, e->m.key_id, n) == 0) return &keys[i];
  }
  return NULL;
}

int sg_release_key_set(sg_release_key *out, const char *key_id, const char *text) {
  size_t n;
  uint8_t bytes[32];
  if (!key_id) return 0;
  n = strlen(key_id);
  if (n == 0 || n >= sizeof out->key_id) return 0;
  memset(out, 0, sizeof *out);
  memcpy(out->key_id, key_id, n);
  if (text && strlen(text) == 8 + 43 && memcmp(text, "ed25519:", 8) == 0 && decode_b64url(text + 8, 43, bytes, 32)) {
    memcpy(out->public_key, bytes, 32);
  } else {
    out->bad_text = 1;
  }
  return 1;
}

static int same(const char *a, const char *b) { return a && b && strcmp(a, b) == 0; }

static unsigned hex_digit(char ch) { return (unsigned)(ch <= '9' ? ch - '0' : ch - 'a' + 10); }

sg_release_result sg_release_check(const uint8_t *bytes, size_t len, const sg_release_device *dev,
                                   const sg_release_key *keys, size_t key_count, sg_release_manifest *out) {
  envelope e;
  const sg_release_key *key;
  int i;
  memset(&e, 0, sizeof e);
  if (!bytes || !read_envelope(bytes, len, &e)) return SG_REL_MALFORMED;
  if (dev->trying != -1) return SG_REL_BUSY;
  key = keys ? find_key(&e, keys, key_count) : NULL;
  if (!key) return SG_REL_UNKNOWN_KEY;
  if (key->bad_text || !signature_ok(&e, key->public_key)) return SG_REL_BAD_SIGNATURE;
  if (!same(e.m.family, dev->family)) return SG_REL_WRONG_FAMILY;
  if (!same(e.m.model, dev->model) || !same(e.m.format, dev->format)) return SG_REL_WRONG_MODEL;
  if (e.m.counter <= dev->confirmed) return SG_REL_NOT_NEWER;
  if (dev->last_failed != -1 && e.m.counter <= dev->last_failed) return SG_REL_FAILED_BEFORE;
  if (dev->confirmed < e.m.min_source_counter) return SG_REL_NEEDS_INTERMEDIATE;
  for (i = 0; i < 32; i++) e.m.sha256[i] = (uint8_t)(hex_digit(e.sha_hex[2 * i]) << 4 | hex_digit(e.sha_hex[2 * i + 1]));
  *out = e.m;
  return SG_REL_OK;
}

int sg_release_artifact_ok(const sg_release_manifest *m, uint64_t size, const uint8_t sha256[32]) {
  if (size != m->size) return 0;
  return memcmp(sha256, m->sha256, 32) == 0;
}
