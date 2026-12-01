/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "sg/core.h"

static const char alphabet[] = SG_CODE_ALPHABET;
#define ALPHABET_LEN ((unsigned)(sizeof alphabet - 1))
/* The largest multiple of the alphabet length that fits in a byte: bytes from here up are discarded. */
#define UNBIASED_LIMIT (256u - 256u % ALPHABET_LEN)

int sg_pairing_code(uint8_t (*next_byte)(void *ctx), void *ctx, char out[SG_CODE_LEN + 1]) {
  size_t i = 0, discarded = 0;
  while (i < SG_CODE_LEN) {
    unsigned b = next_byte(ctx);
    if (b >= UNBIASED_LIMIT) {
      /* About one byte in twelve is discarded by a working generator; this many in one code is a broken one. */
      if (++discarded > SG_CODE_MAX_DISCARDS) {
        sg_wipe(out, SG_CODE_LEN + 1);
        return -1;
      }
      continue;
    }
    out[i++] = alphabet[b % ALPHABET_LEN];
  }
  out[SG_CODE_LEN] = 0;
  return 0;
}

int sg_is_pairing_code(const char *s) {
  size_t i;
  for (i = 0; i < SG_CODE_LEN; i++) {
    if (s[i] == 0 || !strchr(alphabet, s[i])) return 0;
  }
  return s[SG_CODE_LEN] == 0;
}

void sg_fingerprint(const uint8_t public_key[32], char out[SG_FINGERPRINT_LEN + 1]) {
  static const char digits[] = "0123456789ABCDEF";
  uint8_t digest[32];
  size_t i, o = 0;
  sg_sha256(public_key, 32, digest);
  for (i = 0; i < 8; i++) {
    if (i && i % 2 == 0) out[o++] = ' ';
    out[o++] = digits[digest[i] >> 4];
    out[o++] = digits[digest[i] & 15];
  }
  out[o] = 0;
}
