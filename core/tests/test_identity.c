/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"
#include "vectors.h"

static size_t unhex(const char *hex, uint8_t *out, size_t cap) {
  size_t n = strlen(hex) / 2, i;
  if (n > cap) return 0;
  for (i = 0; i < n; i++) {
    unsigned v = 0;
    sscanf(hex + 2 * i, "%2x", &v);
    out[i] = (uint8_t)v;
  }
  return n;
}

/* The published test key: private bytes 0, 1, 2, ... 31. */
static void test_key(sg_identity *id) {
  uint8_t seed[32];
  size_t i;
  for (i = 0; i < 32; i++) seed[i] = (uint8_t)i;
  sg_identity_from_seed(id, seed);
  {
    int wiped = 1;
    for (i = 0; i < 32; i++) wiped &= seed[i] == 0;
    CHECK(wiped); /* the seed does not outlive the call */
  }
}

void test_identity(void) {
  sg_identity id;
  char key[52];
  size_t v;

  test_key(&id);
  sg_public_key_string(&id, key);
  CHECK_STR(key, SG_VECTOR_PUBLIC_KEY);
  CHECK_STR(SG_KEY_ID, SG_VECTOR_KEY_ID);

  for (v = 0; v < sizeof SG_REQUEST_VECTORS / sizeof SG_REQUEST_VECTORS[0]; v++) {
    const sg_request_vector *vec = &SG_REQUEST_VECTORS[v];
    uint8_t body[512], want[512];
    char message[SG_REQUEST_MESSAGE_MAX], signature[87], message_hex[2 * SG_REQUEST_MESSAGE_MAX + 1];
    size_t body_len = unhex(vec->body_hex, body, sizeof body);
    size_t want_len = unhex(vec->message_hex, want, sizeof want);
    size_t got_len = sg_request_message(vec->principal, vec->method, vec->path, vec->timestamp, body, body_len, message, sizeof message);
    CHECK_INT(got_len, want_len);
    sg_hex(message_hex, (const uint8_t *)message, got_len);
    CHECK_STR(message_hex, vec->message_hex);
    CHECK_INT(sg_sign_request(&id, vec->principal, vec->method, vec->path, vec->timestamp, body, body_len, signature), 0);
    CHECK_STR(signature, vec->signature);
  }

  {
    /* The principal of a paired device: the id exactly as the hub wrote it, or nothing. */
    char principal[SG_DEVICE_PRINCIPAL_LEN + 1];
    CHECK_INT(sg_device_principal("00000000-0000-4000-8000-000000000001", principal), 0);
    CHECK_STR(principal, SG_REQUEST_VECTORS[2].principal);
    CHECK_STR(SG_STATUS_PATH, SG_REQUEST_VECTORS[2].path);
    CHECK_INT(sg_device_principal("00000000-0000-4000-8000-00000000000A", principal), -1);
    CHECK_INT(principal[0], 0);
    CHECK_INT(sg_device_principal("00000000-0000-4000-8000-00000000001", principal), -1);
    CHECK_INT(sg_device_principal("00000000-0000-4000-8000-0000000000011", principal), -1);
    CHECK_INT(sg_device_principal("00000000_0000-4000-8000-000000000001", principal), -1);
    CHECK_INT(sg_device_principal("", principal), -1);
  }
  {
    /* A message that does not fit is refused, not truncated. */
    char path[SG_REQUEST_MESSAGE_MAX + 8], message[SG_REQUEST_MESSAGE_MAX], signature[87];
    memset(path, 'a', sizeof path - 1);
    path[0] = '/';
    path[sizeof path - 1] = 0;
    CHECK_INT(sg_request_message("device-enroll", "POST", path, "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
    signature[0] = 'x';
    CHECK_INT(sg_sign_request(&id, "device-enroll", "POST", path, "1792749600", (const uint8_t *)"", 0, signature), -1);
    CHECK_INT(signature[0], 0); /* no stale signature is left to be sent */
  }
  {
    /* A message that fits exactly is built; one byte less of room and it is refused. */
    char message[SG_REQUEST_MESSAGE_MAX];
    const size_t need = 14 + 13 + 1 + 4 + 1 + 2 + 1 + 10 + 1 + 64;
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a", "1792749600", (const uint8_t *)"", 0, message, need + 1), need);
    CHECK_INT(message[need], 0);
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a", "1792749600", (const uint8_t *)"", 0, message, need), 0);
    /* Bytes outside printable ASCII do not belong in a field. */
    CHECK_INT(sg_request_message("device-enroll", "POST", "/\xc3\xa7", "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a\x7f", "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
  }
  {
    sg_identity gone;
    size_t i;
    int clean = 1;
    test_key(&gone);
    sg_identity_wipe(&gone);
    for (i = 0; i < sizeof gone.secret_key; i++) clean &= gone.secret_key[i] == 0;
    for (i = 0; i < sizeof gone.public_key; i++) clean &= gone.public_key[i] == 0;
    CHECK(clean);
  }
  {
    /* A line break in a field would forge the next line of the message. */
    char message[SG_REQUEST_MESSAGE_MAX];
    CHECK_INT(sg_request_message("device-enroll\nGET /x", "POST", "/a", "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a\n1", "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
    CHECK_INT(sg_request_message("device-enroll", "PO ST", "/a", "1792749600", (const uint8_t *)"", 0, message, sizeof message), 0);
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a", "17927496x0", (const uint8_t *)"", 0, message, sizeof message), 0);
    CHECK_INT(sg_request_message("device-enroll", "POST", "/a", "179274960", (const uint8_t *)"", 0, message, sizeof message), 0);
  }
}
