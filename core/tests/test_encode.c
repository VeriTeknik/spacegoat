/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdlib.h>

#include "sg/core.h"
#include "t.h"

static void sha_hex(const void *data, size_t len, char out[65]) {
  uint8_t digest[32];
  sg_sha256((const uint8_t *)data, len, digest);
  sg_hex(out, digest, 32);
}

static void b64(const char *in, const char *want) {
  char out[32];
  size_t n = sg_b64url(out, (const uint8_t *)in, strlen(in));
  CHECK_STR(out, want);
  CHECK_INT(n, strlen(want));
}

void test_encode(void) {
  char hex[65];
  /* FIPS 180-4 examples and the padding boundaries (55, 56, 64 bytes). */
  sha_hex("", 0, hex);
  CHECK_STR(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  sha_hex("abc", 3, hex);
  CHECK_STR(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  sha_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, hex);
  CHECK_STR(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  {
    char a[64];
    memset(a, 'a', sizeof a);
    sha_hex(a, 55, hex);
    CHECK_STR(hex, "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    sha_hex(a, 64, hex);
    CHECK_STR(hex, "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
  }
  {
    size_t n = 1000000;
    char *a = malloc(n);
    CHECK(a != NULL);
    if (a) {
      memset(a, 'a', n);
      sha_hex(a, n, hex);
      CHECK_STR(hex, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
      free(a);
    }
  }

  /* RFC 4648 section 10, without padding. */
  b64("", "");
  b64("f", "Zg");
  b64("fo", "Zm8");
  b64("foo", "Zm9v");
  b64("foob", "Zm9vYg");
  b64("fooba", "Zm9vYmE");
  b64("foobar", "Zm9vYmFy");
  {
    /* The two characters that differ from plain base64. */
    const uint8_t in[3] = {0xfb, 0xff, 0xfe};
    char out[8];
    sg_b64url(out, in, 3);
    CHECK_STR(out, "-__-");
  }

  {
    const uint8_t in[4] = {0x00, 0x0f, 0xa5, 0xff};
    char out[9];
    sg_hex(out, in, 4);
    CHECK_STR(out, "000fa5ff");
  }

  {
    uint8_t secret[16];
    size_t i;
    int clean = 1;
    memset(secret, 0x5a, sizeof secret);
    sg_wipe(secret, sizeof secret);
    for (i = 0; i < sizeof secret; i++) clean &= secret[i] == 0;
    CHECK(clean);
  }
}
