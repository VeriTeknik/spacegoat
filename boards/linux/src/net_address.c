/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "net_address.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>

int sg_net_address_rank(const struct sockaddr *address) {
  if (!address) return 0;
  if (address->sa_family == AF_INET) {
    const uint8_t *b = (const uint8_t *)&((const struct sockaddr_in *)(const void *)address)->sin_addr;
    if (b[0] == 10 || (b[0] == 172 && (b[1] & 0xf0) == 16) || (b[0] == 192 && b[1] == 168)) return 3;
    if (b[0] == 169 && b[1] == 254) return 1;
    return 0;
  }
  if (address->sa_family == AF_INET6) {
    const uint8_t *b = ((const struct sockaddr_in6 *)(const void *)address)->sin6_addr.s6_addr;
    if ((b[0] & 0xfe) == 0xfc) return 2;
  }
  return 0;
}

void sg_net_address_text(const struct sockaddr *address, unsigned port, char *out, size_t cap) {
  char text[INET6_ADDRSTRLEN];
  int n = -1;
  if (cap) out[0] = 0;
  if (!address) return;
  if (address->sa_family == AF_INET && inet_ntop(AF_INET, &((const struct sockaddr_in *)(const void *)address)->sin_addr, text, sizeof text))
    n = snprintf(out, cap, "%s:%u", text, port);
  else if (address->sa_family == AF_INET6 && inet_ntop(AF_INET6, &((const struct sockaddr_in6 *)(const void *)address)->sin6_addr, text, sizeof text))
    n = snprintf(out, cap, "[%s]:%u", text, port);
  if (cap && (n < 0 || (size_t)n >= cap)) out[0] = 0;
}
