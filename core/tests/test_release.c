/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>

#include "monocypher-ed25519.h"
#include "monocypher.h"
#include "sg/core.h"
#include "sg/release.h"
#include "t.h"
#include "../src/sg_release_internal.h"
#include "update.h"

#define N_ENVELOPES (sizeof SG_UPDATE_ENVELOPES / sizeof SG_UPDATE_ENVELOPES[0])
#define N_CASES (sizeof SG_UPDATE_CASES / sizeof SG_UPDATE_CASES[0])
#define N_ARTIFACTS (sizeof SG_UPDATE_ARTIFACTS / sizeof SG_UPDATE_ARTIFACTS[0])

static const char PREFIX[] = "spacegoat-release/v1\n";

static int64_t counter(long long v) { return (int64_t)v; }

/* The key table built from the vectors' key texts, as a device's build does; each decodes to the bytes given. */
static void set_keys(sg_release_key keys[2], const sg_update_key from[2]) {
  int i;
  memset(keys, 0, 2 * sizeof keys[0]);
  for (i = 0; i < 2; i++) {
    CHECK(sg_release_key_set(&keys[i], from[i].id, from[i].text));
    CHECK(!keys[i].bad_text);
    CHECK(memcmp(keys[i].public_key, from[i].key, 32) == 0);
  }
}

static sg_release_result judge(unsigned envelope, const sg_update_case *c, sg_release_manifest *out) {
  sg_release_device dev;
  sg_release_key keys[2];
  dev.family = c->family;
  dev.model = c->model;
  dev.format = c->format;
  dev.confirmed = counter(c->confirmed);
  dev.trying = counter(c->trying);
  dev.last_failed = counter(c->last_failed);
  set_keys(keys, c->keys);
  return sg_release_check((const uint8_t *)SG_UPDATE_ENVELOPES[envelope].bytes, SG_UPDATE_ENVELOPES[envelope].len,
                          &dev, keys, 2, out);
}

/* Every case of update.json gives the code it expects; `out` is written on ok and left alone otherwise. */
static void test_cases(void) {
  unsigned i, ok = 0;
  for (i = 0; i < N_CASES; i++) {
    const sg_update_case *c = &SG_UPDATE_CASES[i];
    sg_release_manifest out;
    sg_release_result r;
    memset(&out, 0xa5, sizeof out);
    r = judge(c->envelope, c, &out);
    t_checked++;
    if (strcmp(sg_release_result_code(r), c->expect) != 0) {
      t_failed++;
      printf("FAIL release case %s: got %s want %s\n", c->name, sg_release_result_code(r), c->expect);
    }
    if (r == SG_REL_OK) {
      ok++;
      CHECK(out.counter >= 1);
      CHECK(out.counter > counter(c->confirmed));
      CHECK_STR(out.family, c->family);
      CHECK_STR(out.model, c->model);
      CHECK_STR(out.format, c->format);
    } else {
      unsigned k;
      int untouched = 1;
      for (k = 0; k < sizeof out; k++) if (((const unsigned char *)&out)[k] != 0xa5) untouched = 0;
      CHECK(untouched);
    }
  }
  CHECK(N_CASES >= 74);
  CHECK(ok >= 10);
}

/* A case of the vectors that a device of the release's own family and model takes. */
static const sg_update_case *taking_case(unsigned envelope) {
  unsigned i;
  for (i = 0; i < N_CASES; i++) {
    if (SG_UPDATE_CASES[i].envelope == envelope && strcmp(SG_UPDATE_CASES[i].expect, "ok") == 0) return &SG_UPDATE_CASES[i];
  }
  return NULL;
}

static void test_artifacts(void) {
  unsigned i;
  for (i = 0; i < N_ARTIFACTS; i++) {
    const sg_update_artifact *a = &SG_UPDATE_ARTIFACTS[i];
    const sg_update_case *c = taking_case(a->envelope);
    sg_release_manifest m;
    uint8_t digest[32];
    CHECK(c != NULL);
    if (!c) continue;
    CHECK_INT(judge(a->envelope, c, &m), SG_REL_OK);
    sg_sha256((const uint8_t *)a->bytes, a->len, digest);
    t_checked++;
    if (sg_release_artifact_ok(&m, a->len, digest) != a->ok) {
      t_failed++;
      printf("FAIL release artifact %s: want %s\n", a->name, a->ok ? "ok" : "bad_artifact");
    }
  }
  CHECK(N_ARTIFACTS >= 4);
}

/* ---- envelopes signed here, with the published test key of spec/README.md (private bytes 0, 1, ... 31) ---- */

static char envelope[SG_RELEASE_ENVELOPE_MAX + 1];

static size_t make_envelope(const char *manifest, const char *key_id, const uint8_t signature[64]) {
  char sig[87];
  int n;
  sg_b64url(sig, signature, 64);
  n = snprintf(envelope, sizeof envelope, "{\"manifest\":%s,\"signature\":\"ed25519:%s:%s\"}", manifest, key_id, sig);
  return n > 0 ? (size_t)n : 0;
}

/* The message a release signature covers, for the manifest given in canonical form. */
static size_t message_of(const char *canonical, uint8_t *out, size_t cap) {
  size_t a = strlen(PREFIX), b = strlen(canonical);
  if (a + b > cap) return 0;
  memcpy(out, PREFIX, a);
  memcpy(out + a, canonical, b);
  return a + b;
}

static void primary_key(uint8_t secret[64], uint8_t public_key[32]) {
  uint8_t seed[32];
  int i;
  for (i = 0; i < 32; i++) seed[i] = (uint8_t)i;
  crypto_ed25519_key_pair(secret, public_key, seed);
}

static sg_release_result check_with(const uint8_t *bytes, size_t len, const uint8_t primary[32], sg_release_manifest *m) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  sg_release_device dev;
  sg_release_key keys[2];
  memset(keys, 0, sizeof keys);
  strcpy(keys[0].key_id, "test-release-primary");
  memcpy(keys[0].public_key, primary, 32);
  strcpy(keys[1].key_id, "test-release-backup");
  memcpy(keys[1].public_key, SG_UPDATE_CASES[0].keys[1].key, 32);
  dev.family = man->family;
  dev.model = man->model;
  dev.format = man->format;
  dev.confirmed = man->min_source;
  dev.trying = -1;
  dev.last_failed = -1;
  return sg_release_check(bytes, len, &dev, keys, 2, m);
}

/* A signature made here over the canonical manifest verifies, and every field of the manifest is copied. */
static void test_fresh_signature(void) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  uint8_t secret[64], public_key[32], signature[64], message[1024], digest[32];
  sg_release_manifest m;
  char hex[65];
  size_t n = message_of(man->canonical, message, sizeof message), len;
  primary_key(secret, public_key);
  crypto_ed25519_sign(signature, secret, message, n);
  len = make_envelope(man->canonical, "test-release-primary", signature);
  CHECK_INT(check_with((const uint8_t *)envelope, len, public_key, &m), SG_REL_OK);
  CHECK_INT(m.counter, man->counter);
  CHECK_INT(m.min_source_counter, man->min_source);
  CHECK_INT(m.size, man->size);
  sg_hex(hex, m.sha256, 32);
  CHECK_STR(hex, man->sha256);
  CHECK_STR(m.version, "1.4.0");
  CHECK_STR(m.published_at, "2026-12-01T09:00:00.000Z");
  CHECK_STR(m.key_id, "test-release-primary");
  CHECK_INT(m.security_fix, 0);
  CHECK_INT(m.chip_security_version, 0);
  /* The file checks: the size is read first, then the digest. */
  memset(digest, 0, sizeof digest);
  CHECK(!sg_release_artifact_ok(&m, m.size, digest));
  CHECK(sg_release_artifact_ok(&m, m.size, m.sha256));
  CHECK(!sg_release_artifact_ok(&m, (uint64_t)m.size + 1, m.sha256));
  CHECK(!sg_release_artifact_ok(&m, (uint64_t)m.size - 1, m.sha256));
  CHECK(!sg_release_artifact_ok(&m, (uint64_t)m.size + 0x100000000ull, m.sha256));
  /* Each bit of the signature, flipped, makes it bad_signature: 64 bytes always have a canonical spelling, and an S
   * that is no longer below L is bad_signature too. */
  {
    unsigned bit;
    int all = 1;
    for (bit = 0; bit < 512; bit++) {
      uint8_t bad[64];
      sg_release_result r;
      memcpy(bad, signature, 64);
      bad[bit / 8] = (uint8_t)(bad[bit / 8] ^ (1u << (bit % 8)));
      len = make_envelope(man->canonical, "test-release-primary", bad);
      r = check_with((const uint8_t *)envelope, len, public_key, &m);
      if (r != SG_REL_BAD_SIGNATURE) all = 0;
    }
    CHECK(all);
  }
}

/*
 * The two places where the cofactorless equation of update.md section 3 (export.md section 5) and the cofactored
 * one of Monocypher's own check disagree. In both, R' = [S]B - [k]A is the neutral point: S = k * a with A = [a]B.
 * R is not its encoding but a point R' differs from by a point of small order, or another spelling of R' itself.
 * Monocypher's check takes both; the contract refuses both, since R must equal the encoding of R' byte for byte.
 * R spelled as the neutral point's own encoding satisfies the equation, and is refused by the rule update.md
 * section 3 adds: R is not the encoding of a point of small order; the point of order 2 is refused by that rule as
 * well. update.json carries these four cases, and forged-r-order-2l, which only the equation refuses.
 */
static void forged_neutral(const uint8_t R[32], sg_release_result want, int monocypher_takes) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  uint8_t secret[64], public_key[32], a[32], hash[64], k[32], signature[64], message[1024], zero[32];
  crypto_sha512_ctx ctx;
  sg_release_manifest m;
  size_t n = message_of(man->canonical, message, sizeof message), len;
  primary_key(secret, public_key);
  crypto_sha512(hash, secret, 32);
  crypto_eddsa_trim_scalar(a, hash);
  crypto_sha512_init(&ctx);
  crypto_sha512_update(&ctx, R, 32);
  crypto_sha512_update(&ctx, public_key, 32);
  crypto_sha512_update(&ctx, message, n);
  crypto_sha512_final(&ctx, hash);
  crypto_eddsa_reduce(k, hash);
  memset(zero, 0, sizeof zero);
  memcpy(signature, R, 32);
  crypto_eddsa_mul_add(signature + 32, k, a, zero);
  CHECK_INT(crypto_ed25519_check(signature, public_key, message, n) == 0, monocypher_takes);
  len = make_envelope(man->canonical, "test-release-primary", signature);
  CHECK_INT(check_with((const uint8_t *)envelope, len, public_key, &m), want);
}

static void test_cofactorless(void) {
  uint8_t R[32];
  /* The neutral point's own encoding: the equation holds byte for byte, but R is of small order. */
  memset(R, 0, 32);
  R[0] = 1;
  forged_neutral(R, SG_REL_BAD_SIGNATURE, 1);
  /* The point of order 2 (y = -1): R' - R is of small order. */
  memset(R, 0xff, 32);
  R[0] = 0xec;
  R[31] = 0x7f;
  forged_neutral(R, SG_REL_BAD_SIGNATURE, 1);
  /* The neutral point spelled with y = 1 + p, not below p. */
  memset(R, 0xff, 32);
  R[0] = 0xee;
  R[31] = 0x7f;
  forged_neutral(R, SG_REL_BAD_SIGNATURE, 1);
  /* The neutral point with the sign bit of x = 0 set: not canonical either. */
  memset(R, 0, 32);
  R[0] = 1;
  R[31] = 0x80;
  forged_neutral(R, SG_REL_BAD_SIGNATURE, 1);
}

/* The eight points of small order, as their canonical encodings; and spellings of public keys that are refused. */
static const char *const SMALL_ORDER[] = {
    "0100000000000000000000000000000000000000000000000000000000000000",
    "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "0000000000000000000000000000000000000000000000000000000000000000",
    "0000000000000000000000000000000000000000000000000000000000000080",
    "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc05",
    "26e8958fc2b227b045c3f489f2ef98f0d5dfac05d3c63339b13802886d53fc85",
    "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac037a",
    "c7176a703d4dd84fba3c0b760d10670f2a2053fa2c39ccc64ec7fd7792ac03fa",
};
static const char *const NOT_A_KEY[] = {
    /* y = p, y = p + 1, y = 2^255 - 1: not below p. */
    "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
    "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
    /* y = 1 and y = -1 with the sign bit set while x = 0. */
    "0100000000000000000000000000000000000000000000000000000000000080",
    "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
    /* y = 2: no point. */
    "0200000000000000000000000000000000000000000000000000000000000000",
};

static void from_hex(uint8_t *out, const char *hex, size_t len) {
  size_t i;
  for (i = 0; i < len; i++) {
    unsigned v;
    sscanf(hex + 2 * i, "%2x", &v);
    out[i] = (uint8_t)v;
  }
}

/* A key of small order fails whatever the signature: S = 0 and R the neutral point verify under the neutral key. */
static void test_refused_keys(void) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  uint8_t key[32], signature[64];
  sg_release_manifest m;
  size_t i, len;
  for (i = 0; i < sizeof SMALL_ORDER / sizeof SMALL_ORDER[0]; i++) {
    from_hex(key, SMALL_ORDER[i], 32);
    memset(signature, 0, 64);
    signature[0] = 1;
    len = make_envelope(man->canonical, "test-release-primary", signature);
    CHECK_INT(check_with((const uint8_t *)envelope, len, key, &m), SG_REL_BAD_SIGNATURE);
    /* R set to the key itself, S = 0: [0]B - [k]A is again a point of small order. */
    memcpy(signature, key, 32);
    len = make_envelope(man->canonical, "test-release-primary", signature);
    CHECK_INT(check_with((const uint8_t *)envelope, len, key, &m), SG_REL_BAD_SIGNATURE);
  }
  for (i = 0; i < sizeof NOT_A_KEY / sizeof NOT_A_KEY[0]; i++) {
    from_hex(key, NOT_A_KEY[i], 32);
    memset(signature, 0, 64);
    signature[0] = 1;
    len = make_envelope(man->canonical, "test-release-primary", signature);
    CHECK_INT(check_with((const uint8_t *)envelope, len, key, &m), SG_REL_BAD_SIGNATURE);
  }
}

/* The check agrees with Monocypher's on honest signatures over many messages: those of other counters. */
static void test_many_manifests(void) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  uint8_t secret[64], public_key[32], signature[64], message[1024];
  char manifest[600];
  sg_release_manifest m;
  int i, all = 1;
  primary_key(secret, public_key);
  for (i = 0; i < 64; i++) {
    const char *at = strstr(man->canonical, "\"counter\":12");
    size_t head, n, len;
    long long c = 12 + i * 7919LL;
    if (!at) { all = 0; break; }
    head = (size_t)(at - man->canonical);
    memcpy(manifest, man->canonical, head);
    snprintf(manifest + head, sizeof manifest - head, "\"counter\":%lld%s", c, at + strlen("\"counter\":12"));
    n = message_of(manifest, message, sizeof message);
    crypto_ed25519_sign(signature, secret, message, n);
    len = make_envelope(manifest, "test-release-primary", signature);
    if (check_with((const uint8_t *)envelope, len, public_key, &m) != SG_REL_OK || m.counter != c) all = 0;
  }
  CHECK(all);
}

static void test_codes(void) {
  CHECK_STR(sg_release_result_code(SG_REL_OK), "ok");
  CHECK_STR(sg_release_result_code(SG_REL_MALFORMED), "malformed");
  CHECK_STR(sg_release_result_code(SG_REL_BUSY), "busy");
  CHECK_STR(sg_release_result_code(SG_REL_UNKNOWN_KEY), "unknown_key");
  CHECK_STR(sg_release_result_code(SG_REL_BAD_SIGNATURE), "bad_signature");
  CHECK_STR(sg_release_result_code(SG_REL_WRONG_FAMILY), "wrong_family");
  CHECK_STR(sg_release_result_code(SG_REL_WRONG_MODEL), "wrong_model");
  CHECK_STR(sg_release_result_code(SG_REL_NOT_NEWER), "not_newer");
  CHECK_STR(sg_release_result_code(SG_REL_FAILED_BEFORE), "failed_before");
  CHECK_STR(sg_release_result_code(SG_REL_NEEDS_INTERMEDIATE), "needs_intermediate");
}

/* The curve constants sg_release.c holds as bytes are those of RFC 8032 section 5.1: d = -121665 / 121666, 2d,
 * sqrt(-1) = 2^((p - 1) / 4) (whose square is -1), and B with y = 4/5 and x even, each derived again. A wrong
 * constant fails the self-test: B's y replaced by -y (the point (x, -y) is on the curve too, with the same x), and
 * each other constant with one bit flipped. */
static void test_constants(void) {
  static const uint8_t P[32] = {0xed, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f};
  uint8_t base[32], one[32];
  sg_release_curve_bytes b, bad;
  int i, borrow = 0;
  CHECK(sg_release_curve_selftest());
  sg_release_curve_written(&b);
  CHECK(sg_release_curve_check(&b));
  bad = b;
  for (i = 0; i < 32; i++) {
    int v = P[i] - b.base[i] - borrow;
    borrow = v < 0;
    bad.base[i] = (uint8_t)(borrow ? v + 256 : v);
  }
  CHECK(borrow == 0 && (bad.base[31] & 0x80) == 0);
  CHECK(!sg_release_curve_check(&bad));
  bad = b;
  bad.base_x[0] ^= 1;
  CHECK(!sg_release_curve_check(&bad));
  bad = b;
  bad.d[0] ^= 1;
  CHECK(!sg_release_curve_check(&bad));
  bad = b;
  bad.d2[0] ^= 1;
  CHECK(!sg_release_curve_check(&bad));
  bad = b;
  bad.sqrt_m1[0] ^= 1;
  CHECK(!sg_release_curve_check(&bad));
  /* B's encoding is 0x58 and 31 bytes 0x66 (RFC 8032 section 5.1), as Monocypher's [1]B says too. */
  memset(one, 0, sizeof one);
  one[0] = 1;
  crypto_eddsa_scalarbase(base, one);
  CHECK(base[0] == 0x58 && base[1] == 0x66 && base[31] == 0x66);
}

/* The embedded keys are compared with the envelope's id in full: an id longer than an entry's buffer, an entry
 * holding only its first 31 characters, and an entry whose buffer has no NUL all match nothing. */
static void test_key_ids(void) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  uint8_t secret[64], public_key[32], signature[64], message[1024];
  sg_release_device dev;
  sg_release_key keys[2];
  sg_release_manifest m;
  size_t n = message_of(man->canonical, message, sizeof message), len;
  primary_key(secret, public_key);
  crypto_ed25519_sign(signature, secret, message, n);
  len = make_envelope(man->canonical, "test-release-primary", signature);
  dev.family = man->family;
  dev.model = man->model;
  dev.format = man->format;
  dev.confirmed = 0;
  dev.trying = -1;
  dev.last_failed = -1;
  memset(keys, 0, sizeof keys);
  memset(keys[0].key_id, 'a', sizeof keys[0].key_id);
  memcpy(keys[1].key_id, "test-release-primary", 20);
  memcpy(keys[1].public_key, public_key, 32);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_OK);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 1, &m), SG_REL_UNKNOWN_KEY);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 0, &m), SG_REL_UNKNOWN_KEY);
  /* An envelope naming a 40-character id (the signature does not cover the id, so it still verifies under its key):
   * an entry holding its first 31 characters, and one holding its first 32 with no NUL, are not that key. */
  {
    static const char LONG_ID[] = "test-release-primary-with-a-longer-name1";
    sg_release_key long_keys[2];
    CHECK_INT(strlen(LONG_ID), 40);
    len = make_envelope(man->canonical, LONG_ID, signature);
    memset(long_keys, 0, sizeof long_keys);
    memcpy(long_keys[0].key_id, LONG_ID, 31);
    memcpy(long_keys[0].public_key, public_key, 32);
    memcpy(long_keys[1].key_id, LONG_ID, 32);
    memcpy(long_keys[1].public_key, public_key, 32);
    CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, long_keys, 2, &m), SG_REL_UNKNOWN_KEY);
  }
  (void)N_ENVELOPES;
}

/* The manifest of SG_UPDATE_MANIFESTS[0] with "counter":12 spelled `counter`, signed with the primary test key. */
static size_t signed_with_counter(const char *counter_text) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  const char *at = strstr(man->canonical, "\"counter\":12");
  uint8_t secret[64], public_key[32], signature[64], message[1024];
  char manifest[600];
  size_t head, n;
  CHECK(at != NULL);
  if (!at) return 0;
  head = (size_t)(at - man->canonical);
  memcpy(manifest, man->canonical, head);
  snprintf(manifest + head, sizeof manifest - head, "\"counter\":%s%s", counter_text, at + strlen("\"counter\":12"));
  primary_key(secret, public_key);
  n = message_of(manifest, message, sizeof message);
  crypto_ed25519_sign(signature, secret, message, n);
  return make_envelope(manifest, "test-release-primary", signature);
}

/* An integer beyond 2^53 - 1 is malformed however many digits it has; 2^53 - 1 itself is taken. */
static void test_large_integers(void) {
  static const char *const REFUSED[] = {"9007199254740992", "18446744073709551617", "9223372036854775808",
                                        "1234567890123456789012345678901234567890"};
  uint8_t secret[64], public_key[32];
  sg_release_manifest m;
  size_t i, len;
  primary_key(secret, public_key);
  len = signed_with_counter("9007199254740991");
  CHECK_INT(check_with((const uint8_t *)envelope, len, public_key, &m), SG_REL_OK);
  CHECK_INT(m.counter, 9007199254740991LL);
  for (i = 0; i < sizeof REFUSED / sizeof REFUSED[0]; i++) {
    len = signed_with_counter(REFUSED[i]);
    CHECK_INT(check_with((const uint8_t *)envelope, len, public_key, &m), SG_REL_MALFORMED);
  }
}

/* An embedded key whose text does not decode keeps its id: an envelope naming it is bad_signature (update.md section 3),
 * after busy, and an id that is not embedded is still unknown_key. */
static void test_key_text(void) {
  const sg_update_manifest *man = &SG_UPDATE_MANIFESTS[0];
  const sg_update_key *vec = SG_UPDATE_CASES[0].keys;
  static const char *const BAD_TEXT[] = {
      "ed25519:AA",
      "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbh",  /* the low bits of the last character set */
      "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg=", /* padded */
      "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMb+",  /* not base64url */
      "A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg",          /* no prefix */
      "",
  };
  uint8_t secret[64], public_key[32], signature[64], message[1024];
  sg_release_device dev;
  sg_release_key keys[2], kept;
  sg_release_manifest m;
  size_t i, n = message_of(man->canonical, message, sizeof message), len;
  primary_key(secret, public_key);
  crypto_ed25519_sign(signature, secret, message, n);
  len = make_envelope(man->canonical, "test-release-primary", signature);
  dev.family = man->family;
  dev.model = man->model;
  dev.format = man->format;
  dev.confirmed = man->min_source;
  dev.trying = -1;
  dev.last_failed = -1;
  /* The vectors' primary key text decodes to the key the envelope is signed with. */
  memset(keys, 0, sizeof keys);
  CHECK(strcmp(vec[0].id, "test-release-primary") == 0);
  CHECK(sg_release_key_set(&keys[0], vec[0].id, vec[0].text));
  CHECK(sg_release_key_set(&keys[1], vec[1].id, vec[1].text));
  CHECK(memcmp(keys[0].public_key, public_key, 32) == 0);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_OK);
  /* The flag alone refuses the key, whatever bytes stand beside it. */
  keys[0].bad_text = 1;
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_BAD_SIGNATURE);
  dev.trying = 13;
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_BUSY);
  dev.trying = -1;
  for (i = 0; i < sizeof BAD_TEXT / sizeof BAD_TEXT[0]; i++) {
    CHECK(sg_release_key_set(&keys[0], "test-release-primary", BAD_TEXT[i]));
    CHECK_INT(keys[0].bad_text, 1);
    CHECK_STR(keys[0].key_id, "test-release-primary");
    CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_BAD_SIGNATURE);
  }
  CHECK(sg_release_key_set(&keys[0], "test-release-primary", NULL));
  CHECK_INT(keys[0].bad_text, 1);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_BAD_SIGNATURE);
  /* An id that is not embedded at all is unknown_key, a bad key text beside it or not. */
  len = make_envelope(man->canonical, "test-release-other", signature);
  CHECK_INT(sg_release_check((const uint8_t *)envelope, len, &dev, keys, 2, &m), SG_REL_UNKNOWN_KEY);
  /* An id that does not fit, or none, is refused and leaves the entry as it was. */
  memset(&kept, 0x5a, sizeof kept);
  CHECK(!sg_release_key_set(&kept, "test-release-primary-0123456789a", vec[0].text));
  CHECK(!sg_release_key_set(&kept, "", vec[0].text));
  CHECK(!sg_release_key_set(&kept, NULL, vec[0].text));
  CHECK_INT(kept.bad_text, 0x5a);
  CHECK(sg_release_key_set(&kept, "test-release-primary-0123456789", vec[0].text));
  CHECK_INT(kept.bad_text, 0);
}

void test_release(void) {
  test_codes();
  test_constants();
  test_cases();
  test_artifacts();
  test_fresh_signature();
  test_cofactorless();
  test_refused_keys();
  test_many_manifests();
  test_key_ids();
  test_large_integers();
  test_key_text();
}
