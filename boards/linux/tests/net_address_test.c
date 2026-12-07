/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

#include "net_address.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int rank4(const char *text) {
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  inet_pton(AF_INET, text, &a.sin_addr);
  return sg_net_address_rank((const struct sockaddr *)&a);
}

static int rank6(const char *text) {
  struct sockaddr_in6 a;
  memset(&a, 0, sizeof a);
  a.sin6_family = AF_INET6;
  inet_pton(AF_INET6, text, &a.sin6_addr);
  return sg_net_address_rank((const struct sockaddr *)&a);
}

int main(void) {
  char out[64];
  struct sockaddr_in6 v6;
  /* What the card service answers, and can be typed as shown: private IPv4 first, then unique local IPv6, then an
   * IPv4 address the machine gave itself. */
  CHECK(rank4("192.168.1.50") == 3);
  CHECK(rank4("10.0.0.7") == 3);
  CHECK(rank4("172.16.0.1") == 3 && rank4("172.31.255.1") == 3);
  CHECK(rank6("fd12:3456::1") == 2);
  CHECK(rank4("169.254.3.4") == 1);
  /* Not answered by the card service, or not usable as shown. */
  CHECK(rank4("8.8.8.8") == 0);
  CHECK(rank4("172.32.0.1") == 0);
  CHECK(rank4("127.0.0.1") == 0);
  CHECK(rank6("2001:db8::1") == 0);
  CHECK(rank6("fe80::1") == 0);
  CHECK(rank6("::1") == 0);
  CHECK(sg_net_address_rank(NULL) == 0);
  memset(&v6, 0, sizeof v6);
  v6.sin6_family = AF_INET6;
  inet_pton(AF_INET6, "fd12:3456::1", &v6.sin6_addr);
  sg_net_address_text((const struct sockaddr *)&v6, 8765, out, sizeof out);
  CHECK(strcmp(out, "[fd12:3456::1]:8765") == 0);
  sg_net_address_text((const struct sockaddr *)&v6, 8765, out, 8);
  CHECK(out[0] == 0);
  printf("%d checks, %d failed\n", checked, failed);
  return failed != 0;
}
