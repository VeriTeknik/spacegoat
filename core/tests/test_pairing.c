/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

typedef struct { const uint8_t *bytes; size_t len, at; } feed;

static uint8_t next_byte(void *ctx) {
  feed *f = (feed *)ctx;
  /* A feed that runs out repeats its last byte; a test that relies on that says so. */
  uint8_t b = f->bytes[f->at < f->len ? f->at : f->len - 1];
  f->at++;
  return b;
}

void test_pairing(void) {
  static const char alphabet[] = "ACDEFGHJKLMNPQRTUVWXY34679";
  char code[SG_CODE_LEN + 1];

  CHECK_INT(SG_CODE_LEN, 8);
  CHECK_INT(strlen(SG_CODE_ALPHABET), 26);
  CHECK_STR(SG_CODE_ALPHABET, alphabet);

  {
    /* byte mod 26 picks the character. */
    const uint8_t bytes[8] = {0, 1, 25, 26, 27, 51, 233, 130};
    feed f = {bytes, sizeof bytes, 0};
    CHECK_INT(sg_pairing_code(next_byte, &f, code), 0);
    CHECK_STR(code, "AC9AC99A");
    CHECK_INT(f.at, 8);
  }
  {
    /* 234..255 would make the first 22 characters more likely than the last 4: they are thrown away. */
    const uint8_t bytes[12] = {234, 255, 240, 2, 250, 3, 4, 5, 6, 7, 8, 9};
    feed f = {bytes, sizeof bytes, 0};
    sg_pairing_code(next_byte, &f, code);
    CHECK_STR(code, "DEFGHJKL");
    CHECK_INT(f.at, 12);
  }
  {
    /* Every character of the alphabet can come out, and nothing else does. */
    int seen[26] = {0}, all = 1, only = 1;
    unsigned b;
    size_t i;
    for (b = 0; b < 234; b++) {
      uint8_t one = (uint8_t)b;
      feed f = {&one, 1, 0};
      sg_pairing_code(next_byte, &f, code);
      for (i = 0; i < SG_CODE_LEN; i++) {
        const char *where = strchr(alphabet, code[i]);
        if (!where) only = 0; else seen[where - alphabet] = 1;
      }
      CHECK_INT(code[SG_CODE_LEN], 0);
    }
    for (i = 0; i < 26; i++) all &= seen[i];
    CHECK(all);
    CHECK(only);
  }

  {
    /* A random source stuck on a discarded value ends in a failure, not in a loop. */
    const uint8_t stuck = 255;
    feed f = {&stuck, 1, 0};
    memset(code, 'x', sizeof code);
    CHECK_INT(sg_pairing_code(next_byte, &f, code), -1);
    CHECK_STR(code, "");
    CHECK(f.at <= SG_CODE_LEN + SG_CODE_MAX_DISCARDS);
  }
  CHECK_INT(sg_is_pairing_code("ACDEFGHJ"), 1);
  CHECK_INT(sg_is_pairing_code("34679ACD"), 1);
  CHECK_INT(sg_is_pairing_code("ACDEFGH"), 0);    /* short */
  CHECK_INT(sg_is_pairing_code("ACDEFGHJK"), 0);  /* long */
  CHECK_INT(sg_is_pairing_code("acdefghj"), 0);   /* lower case */
  CHECK_INT(sg_is_pairing_code("ACDEFGH0"), 0);   /* 0 is not in the alphabet */
  CHECK_INT(sg_is_pairing_code("ACDEFGHI"), 0);   /* neither is I */
  CHECK_INT(sg_is_pairing_code("ACDE FGH"), 0);
  CHECK_INT(sg_is_pairing_code(""), 0);

  {
    /* The published test key; the hub service pins the same value for it. */
    sg_identity id;
    uint8_t seed[32];
    char fp[SG_FINGERPRINT_LEN + 1];
    size_t i;
    for (i = 0; i < 32; i++) seed[i] = (uint8_t)i;
    sg_identity_from_seed(&id, seed);
    sg_fingerprint(id.public_key, fp);
    CHECK_STR(fp, "5647 5AA7 5463 474C");
    CHECK_INT(SG_FINGERPRINT_LEN, 19);
  }
}
