/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the saved network's one stored value (../esp-common/sg_esp/wifi_pair.c): what is packed reads back the same, at the
 * longest name and password and with no password; what does not fit the form is not packed; and a stored value that
 * is cut short, too long or holds a NUL is not read as a network.
 * Build: see the CI job, or
 *   cc -Wall -Wextra -Werror -I ../esp-common/sg_esp tests/wifi_pair_test.c ../esp-common/sg_esp/wifi_pair.c -o /tmp/wpt && /tmp/wpt
 */
#include <stdio.h>
#include <string.h>

#include "wifi_pair.h"

static int failures, checks;

#define CHECK(cond, ...)                              \
  do {                                                \
    checks++;                                         \
    if (!(cond)) {                                    \
      printf("FAIL %s:%d: ", __FILE__, __LINE__);     \
      printf(__VA_ARGS__);                            \
      printf("\n");                                   \
      failures++;                                     \
    }                                                 \
  } while (0)

static void round_trip(const char *ssid, const char *password) {
  uint8_t blob[SG_WIFI_PAIR_MAX];
  char s[SG_WIFI_SSID_MAX + 1], p[SG_WIFI_PASS_MAX + 1];
  size_t len = sg_wifi_pair_pack(ssid, password, blob, sizeof blob);
  CHECK(len == 1 + strlen(ssid) + strlen(password), "packed length %zu for '%s'", len, ssid);
  CHECK(sg_wifi_pair_unpack(blob, len, s, p), "unpack of '%s'", ssid);
  CHECK(strcmp(s, ssid) == 0, "name read back as '%s'", s);
  CHECK(strcmp(p, password) == 0, "password read back as '%s'", p);
}

int main(void) {
  static const char name32[] = "abcdefghijklmnopqrstuvwxyz012345";
  static const char name33[] = "abcdefghijklmnopqrstuvwxyz0123456";
  static const char pass64[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
  static const char pass65[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0";
  uint8_t blob[SG_WIFI_PAIR_MAX + 8];
  char s[SG_WIFI_SSID_MAX + 1], p[SG_WIFI_PASS_MAX + 1];
  size_t len;

  round_trip("Office", "correct horse");
  round_trip("Open cafe", "");
  round_trip(name32, pass64);

  /* What does not fit the form is not packed. */
  CHECK(sg_wifi_pair_pack("", "password", blob, sizeof blob) == 0, "an empty name was packed");
  CHECK(sg_wifi_pair_pack(name33, "password", blob, sizeof blob) == 0, "a 33-byte name was packed");
  CHECK(sg_wifi_pair_pack("Office", pass65, blob, sizeof blob) == 0, "a 65-byte password was packed");
  CHECK(sg_wifi_pair_pack("Office", "password", blob, 10) == 0, "packed into a buffer too small");

  /* A stored value that is not a pair is not read as a network, and leaves nothing behind. */
  len = sg_wifi_pair_pack("Office", "password", blob, sizeof blob);
  memset(s, 'x', sizeof s);
  memset(p, 'x', sizeof p);
  CHECK(!sg_wifi_pair_unpack(blob, 0, s, p), "an empty value was read");
  CHECK(s[0] == 0 && p[0] == 0, "a refused value left text behind");
  CHECK(!sg_wifi_pair_unpack(blob, 1 + 3, s, p), "a value cut inside the name was read");
  blob[0] = 0;
  CHECK(!sg_wifi_pair_unpack(blob, len, s, p), "a name of length 0 was read");
  blob[0] = 33;
  CHECK(!sg_wifi_pair_unpack(blob, len, s, p), "a name of length 33 was read");
  len = sg_wifi_pair_pack("Office", "password", blob, sizeof blob);
  blob[2] = 0;
  CHECK(!sg_wifi_pair_unpack(blob, len, s, p), "a NUL inside the name was read");
  len = sg_wifi_pair_pack("Office", "password", blob, sizeof blob);
  blob[len - 1] = 0;
  CHECK(!sg_wifi_pair_unpack(blob, len, s, p), "a NUL inside the password was read");
  len = sg_wifi_pair_pack("Office", "", blob, sizeof blob);
  memset(blob + len, 'a', SG_WIFI_PASS_MAX + 1);
  CHECK(!sg_wifi_pair_unpack(blob, len + SG_WIFI_PASS_MAX + 1, s, p), "a 65-byte password was read");

  /* The password the form and the join take: none, 8 to 63 printable characters, or 64 hexadecimal digits. */
  {
    static const char hex64[] = "0123456789abcdefABCDEF0123456789abcdef0123456789abcdef0123456789";
    static const char nothex64[] = "0123456789abcdefABCDEF0123456789abcdef0123456789abcdef012345678g";
    static const char pass63[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcde";
    CHECK(sg_wifi_password_ok("", 0), "an empty password (open network) refused");
    CHECK(!sg_wifi_password_ok("1234567", 7), "a 7-character password taken");
    CHECK(sg_wifi_password_ok("12345678", 8), "an 8-character password refused");
    CHECK(sg_wifi_password_ok("parola ~1234", 12), "printable punctuation refused");
    CHECK(sg_wifi_password_ok(pass63, 63), "a 63-character password refused");
    CHECK(sg_wifi_password_ok(hex64, 64), "a 64-digit hexadecimal key refused");
    CHECK(!sg_wifi_password_ok(nothex64, 64), "64 characters that are not all hexadecimal taken");
    CHECK(!sg_wifi_password_ok(pass65, 65), "a 65-character password taken");
    CHECK(!sg_wifi_password_ok("parola\n1234", 11), "a control character taken");
    CHECK(!sg_wifi_password_ok("parola\x7f" "1234", 11), "DEL taken");
    CHECK(!sg_wifi_password_ok("parola\xc3\xa7" "12", 10), "a non-ASCII byte taken");
  }

  printf("%d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
