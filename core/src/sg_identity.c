/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <string.h>

#include "monocypher-ed25519.h"
#include "sg/core.h"

void sg_identity_from_seed(sg_identity *id, uint8_t seed[32]) {
  /* Monocypher wipes the seed itself; the explicit wipe keeps that true if the library is ever replaced. */
  crypto_ed25519_key_pair(id->secret_key, id->public_key, seed);
  sg_wipe(seed, 32);
}

void sg_identity_wipe(sg_identity *id) { sg_wipe(id, sizeof *id); }

void sg_public_key_string(const sg_identity *id, char out[52]) {
  memcpy(out, "ed25519:", 8);
  sg_b64url(out + 8, id->public_key, 32);
}

/* Printable ASCII without space: what a principal, a method and a path are made of. */
static int is_token(const char *s) {
  if (!*s) return 0;
  for (; *s; s++) {
    if (*s <= 0x20 || *s >= 0x7f) return 0;
  }
  return 1;
}

static int is_timestamp(const char *s) {
  size_t i;
  for (i = 0; i < 10; i++) {
    if (s[i] < '0' || s[i] > '9') return 0;
  }
  return s[10] == 0;
}

size_t sg_request_message(const char *principal, const char *method, const char *path, const char *timestamp,
                          const uint8_t *body, size_t body_len, char *out, size_t cap) {
  static const char prefix[] = "vt-machine/v1\n";
  const size_t prefix_len = sizeof prefix - 1;
  uint8_t digest[32];
  size_t principal_len, method_len, path_len, need, n = 0;

  if (!is_token(principal) || !is_token(method) || !is_token(path) || !is_timestamp(timestamp)) return 0;
  principal_len = strlen(principal);
  method_len = strlen(method);
  path_len = strlen(path);
  /* Each length is checked on its own first, so the sum cannot wrap. */
  if (principal_len > cap || method_len > cap || path_len > cap) return 0;
  need = prefix_len + principal_len + 1 + method_len + 1 + path_len + 1 + 10 + 1 + 64;
  if (need + 1 > cap) return 0;

  memcpy(out + n, prefix, prefix_len); n += prefix_len;
  memcpy(out + n, principal, principal_len); n += principal_len;
  out[n++] = '\n';
  memcpy(out + n, method, method_len); n += method_len;
  out[n++] = ' ';
  memcpy(out + n, path, path_len); n += path_len;
  out[n++] = '\n';
  memcpy(out + n, timestamp, 10); n += 10;
  out[n++] = '\n';
  sg_sha256(body, body_len, digest);
  sg_hex(out + n, digest, 32); /* writes 64 characters and the NUL */
  n += 64;
  return n;
}

int sg_sign_request(const sg_identity *id, const char *principal, const char *method, const char *path,
                    const char *timestamp, const uint8_t *body, size_t body_len, char sig_out[87]) {
  char message[SG_REQUEST_MESSAGE_MAX];
  uint8_t signature[64];
  size_t n = sg_request_message(principal, method, path, timestamp, body, body_len, message, sizeof message);
  if (n == 0) {
    sig_out[0] = 0;
    return -1;
  }
  crypto_ed25519_sign(signature, id->secret_key, (const uint8_t *)message, n);
  sg_b64url(sig_out, signature, 64);
  return 0;
}

int sg_is_device_id(const char *s) {
  size_t i;
  for (i = 0; i < 36; i++) {
    char ch = s[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') return 0;
    } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
      return 0;
    }
  }
  return s[36] == 0;
}

int sg_device_principal(const char *device_id, char out[SG_DEVICE_PRINCIPAL_LEN + 1]) {
  out[0] = 0;
  if (!sg_is_device_id(device_id)) return -1;
  memcpy(out, "device:", 7);
  memcpy(out + 7, device_id, 37);
  return 0;
}
