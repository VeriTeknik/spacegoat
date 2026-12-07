/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

/* spec/vectors/card-signing.json */
#define BODY "{\"title\":\"Claude\",\"value\":\"62%\",\"note\":\"resets 14:00\",\"bar\":62,\"ttl_s\":900}"
#define PUT_SIG "20f68e5b3b89e9617c187f6b09205183b047f37574cec619e42500d633abb0f8"
#define DEL_SIG "cc3500ab2dc57d3312db1dbc764edc310e144971665bf74f2aa8a368d99d91e5"
#define PUT_TS "1796300000000"
#define DEL_TS "1796300000001"

/* Computed apart from this code (Python, hmac + hashlib). */
#define HMAC_K64 "3b7a8d453e76edb519238a515105a57508d0f169f480ebeee120a9e7803289fa"
#define HMAC_K65 "c2d7d4c2256ddb097409ec0c67e1d58fa1a007fc6932cac0d892a525d08af7cc"
#define HMAC_M512 "3f26da44f7d4cd2baec4a42d992c014d6d9ed35b8009297bfa797e59f324a021"

static uint8_t secret[SG_CARDNET_SECRET_LEN];

static void test_hmac(void) {
  uint8_t mac[32];
  char hex[65];
  /* RFC 4231, test case 2. */
  sg_hmac_sha256((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, mac);
  sg_hex(hex, mac, 32);
  CHECK_STR(hex, "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
  /* A key longer than a block is hashed first (RFC 4231, test case 6). */
  {
    uint8_t key[131];
    memset(key, 0xaa, sizeof key);
    sg_hmac_sha256(key, sizeof key, (const uint8_t *)"Test Using Larger Than Block-Size Key - Hash Key First", 54, mac);
    sg_hex(hex, mac, 32);
    CHECK_STR(hex, "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");
  }
  /* A key of exactly one block is used as it is; one byte more and it is hashed first. */
  {
    uint8_t key[65];
    memset(key, 'k', sizeof key);
    CHECK_INT(sg_hmac_sha256(key, 64, (const uint8_t *)"m", 1, mac), 0);
    sg_hex(hex, mac, 32);
    CHECK_STR(hex, HMAC_K64);
    CHECK_INT(sg_hmac_sha256(key, 65, (const uint8_t *)"m", 1, mac), 0);
    sg_hex(hex, mac, 32);
    CHECK_STR(hex, HMAC_K65);
  }
  /* The longest message it takes, and one byte more: refused, never signed short. */
  {
    uint8_t key[16], message[SG_HMAC_MESSAGE_MAX + 1];
    int i, zero = 1;
    memset(key, 'k', sizeof key);
    memset(message, 'm', sizeof message);
    CHECK_INT(sg_hmac_sha256(key, sizeof key, message, SG_HMAC_MESSAGE_MAX, mac), 0);
    sg_hex(hex, mac, 32);
    CHECK_STR(hex, HMAC_M512);
    memset(mac, 0xee, sizeof mac);
    CHECK(sg_hmac_sha256(key, sizeof key, message, SG_HMAC_MESSAGE_MAX + 1, mac) != 0);
    for (i = 0; i < 32; i++) zero &= mac[i] == 0;
    CHECK(zero);
  }
}

static void test_sign(void) {
  char sig[65];
  CHECK_INT(sg_cardnet_sign(secret, "PUT", "/cards/claude", PUT_TS, (const uint8_t *)BODY, strlen(BODY), sig), 0);
  CHECK_STR(sig, PUT_SIG);
  CHECK_INT(sg_cardnet_sign(secret, "DELETE", "/cards/claude", DEL_TS, (const uint8_t *)"", 0, sig), 0);
  CHECK_STR(sig, DEL_SIG);
  /* Nothing that could put a line of its own into the signed text. */
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a\nb", PUT_TS, NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT\n", "/cards/a", PUT_TS, NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a", "12\n3", NULL, 0, sig) != 0);
  /* The edges of each part. */
  {
    char path[200];
    memset(path, 'a', sizeof path - 1);
    path[sizeof path - 1] = 0;
    CHECK(sg_cardnet_sign(secret, "PUT", path, "1", NULL, 0, sig) != 0);
  }
  CHECK_INT(sg_cardnet_sign(secret, "PUT", "/cards/a", "5", NULL, 0, sig), 0);
  CHECK_INT(sg_cardnet_sign(secret, "PUT", "/cards/a", "1234567890123", NULL, 0, sig), 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a", "12345678901234", NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "", "/cards/a", "1", NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "", "1", NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a b", "1", NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a\x7f", "1", NULL, 0, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a", "1", NULL, 3, sig) != 0);
  CHECK(sg_cardnet_sign(secret, "PUT", "/cards/a", NULL, NULL, 0, sig) != 0);
}

#define EDGE(first, extra) first "\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1796300000000\r\nX-SG-Signature: " PUT_SIG "\r\n" extra "\r\n"
static sg_req_state head_of(const char *text) {
  sg_card_request r;
  return sg_cardnet_parse_head(text, strlen(text), &r);
}

static void test_head_edges(void) {
  char text[400], id[40];
  memset(id, 'a', sizeof id);
  id[SG_CARD_ID_MAX] = 0;
  snprintf(text, sizeof text, EDGE("PUT /cards/%s HTTP/1.1", "Content-Length: 5\r\n"), id);
  CHECK_INT(head_of(text), SG_REQ_OK);
  id[SG_CARD_ID_MAX] = 'a';
  id[SG_CARD_ID_MAX + 1] = 0;
  snprintf(text, sizeof text, EDGE("PUT /cards/%s HTTP/1.1", "Content-Length: 5\r\n"), id);
  CHECK_INT(head_of(text), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 1\r\n")), SG_REQ_OK);
  /* Ids no card can have: the status view's and the hub service's. */
  CHECK_INT(head_of(EDGE("PUT /cards/status HTTP/1.1", "Content-Length: 1\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/hub-a HTTP/1.1", "Content-Length: 1\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("DELETE /cards/hub-a HTTP/1.1", "Content-Length: 0\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 1024\r\n")), SG_REQ_OK);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 1025\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 10240\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("DELETE /cards/a HTTP/1.1", "Content-Length: 0\r\n")), SG_REQ_OK);
  /* Each of the three headers once. */
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Timestamp: 2\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: " PUT_SIG "\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  /* Header lines that are not header lines. */
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 5\r\n: x\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 5\r\n\tfold: x\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 5\r\nX-A: b\rc\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 5\r\nX-A: b\x01\r\n")), SG_REQ_BAD);
  CHECK_INT(head_of(EDGE("PUT /cards/a HTTP/1.1", "Content-Length: 5\r\nX\x7f: b\r\n")), SG_REQ_BAD);
  /* The request line ends in CR LF too: a byte after its CR that is not a line feed is not skipped over. */
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\rXX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  /* A signature is 64 hex digits to the last one. */
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: 20f68e5b3b89e9617c187f6b09205183b047f37574cec619e42500d633abb0g8\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: 20f68e5b3b89e9617c187f6b09205183b047f37574cec619e42500d633abb0f:\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender: testsend\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: 20f68e5b3b89e9617c187f6b09205183b047f37574cec619e42500d633abb0f`\r\nContent-Length: 5\r\n\r\n"), SG_REQ_BAD);
  /* What can never become a request is refused at once, not waited for. */
  CHECK_INT(head_of("\nPUT"), SG_REQ_BAD);
  CHECK_INT(head_of("PUT /cards/a HTTP/1.1\r\nX-SG-Sender:\ttestsend\t\r\nX-SG-Timestamp: 1\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 5\r\n\r\n"), SG_REQ_OK);
}

/* A request that did not come through the parser is checked as if it had not been. */
static void test_verify_handmade(void) {
  sg_card_request q;
  uint64_t last = 0;
  uint8_t body[1] = {0};
  memset(&q, 0, sizeof q);
  strcpy(q.id, "a");
  strcpy(q.sender, "testsend");
  strcpy(q.timestamp, PUT_TS);
  memset(q.signature, '0', 64);
  q.body_len = 2000;
  CHECK(sg_cardnet_verify(&q, secret, body, 1796300000000ull, &last) != 0);
  q.body_len = 1;
  strcpy(q.id, "A");
  CHECK(sg_cardnet_verify(&q, secret, body, 1796300000000ull, &last) != 0);
  CHECK(last == 0);
}

#define HEAD(method, path, extra) method " " path " HTTP/1.1\r\nHost: 192.168.1.5:8765\r\n" extra "\r\n"
#define AUTH(ts, sig) "X-SG-Sender: testsend\r\nX-SG-Timestamp: " ts "\r\nX-SG-Signature: " sig "\r\n"

static sg_req_state head(const char *text, sg_card_request *r) { return sg_cardnet_parse_head(text, strlen(text), r); }

static void test_parse(void) {
  sg_card_request r;
  const char *put = HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\nContent-Type: application/json\r\n");
  CHECK_INT(head(put, &r), SG_REQ_OK);
  CHECK_INT(r.is_delete, 0);
  CHECK_STR(r.id, "claude");
  CHECK_STR(r.sender, "testsend");
  CHECK_STR(r.timestamp, PUT_TS);
  CHECK_STR(r.signature, PUT_SIG);
  CHECK_INT(r.body_len, 75);
  CHECK_INT(r.head_len, strlen(put));
  /* Header names in any case, spaces around the value. */
  CHECK_INT(head("DELETE /cards/x HTTP/1.1\r\nx-sg-sender:testsend\r\nX-SG-TIMESTAMP:  " DEL_TS "  \r\nx-sg-signature: " DEL_SIG "\r\n\r\n", &r), SG_REQ_OK);
  CHECK_INT(r.is_delete, 1);
  CHECK_INT(r.body_len, 0);
  /* Not all of it has come yet. */
  CHECK_INT(sg_cardnet_parse_head(put, strlen(put) - 1, &r), SG_REQ_MORE);
  CHECK_INT(sg_cardnet_parse_head(put, 5, &r), SG_REQ_MORE);
  CHECK_INT(sg_cardnet_parse_head("", 0, &r), SG_REQ_MORE);
  {
    /* A head that does not end within its room is not waited for. */
    static char big[SG_CARDNET_HEAD_MAX + 64];
    memset(big, 'a', sizeof big - 1);
    memcpy(big, "PUT /cards/x HTTP/1.1\r\nX: ", 26);
    CHECK_INT(sg_cardnet_parse_head(big, SG_CARDNET_HEAD_MAX, &r), SG_REQ_BAD);
    CHECK_INT(sg_cardnet_parse_head(big, SG_CARDNET_HEAD_MAX - 1, &r), SG_REQ_MORE);
  }
}

static void test_refused_heads(void) {
  static const char *const bad[] = {
    HEAD("GET", "/cards/claude", AUTH(PUT_TS, PUT_SIG)),                                         /* nothing is read */
    HEAD("POST", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),
    HEAD("OPTIONS", "/cards/claude", ""),
    HEAD("PUT", "/cards/claude?x=1", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),          /* no query */
    HEAD("PUT", "/cards/Claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),              /* not an id */
    HEAD("PUT", "/cards/", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),
    HEAD("PUT", "/cards/a/b", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),
    HEAD("PUT", "/card/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),
    HEAD("PUT", "http://x/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),
    "PUT /cards/claude HTTP/1.0\r\n" AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n\r\n",
    "PUT  /cards/claude HTTP/1.1\r\n" AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n\r\n",
    "PUT /cards/claude HTTP/1.1\n" AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n\r\n",          /* a bare line feed */
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG)),                                         /* no length */
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 1025\r\n"),            /* too long */
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 0\r\n"),               /* a card has a body */
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: +76\r\n"),
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 076\r\n"),
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\nTransfer-Encoding: chunked\r\n"),
    HEAD("DELETE", "/cards/claude", AUTH(DEL_TS, DEL_SIG) "Content-Length: 5\r\n"),            /* a delete has none */
    HEAD("PUT", "/cards/claude", "X-SG-Timestamp: " PUT_TS "\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"), /* no sender */
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: " PUT_TS "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\n" AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n"),           /* twice */
    HEAD("PUT", "/cards/claude", "X-SG-Sender: TESTSEND\r\nX-SG-Timestamp: " PUT_TS "\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsen\r\nX-SG-Timestamp: " PUT_TS "\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: 01796300000000\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: 17963000000000\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"), /* 14 digits */
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: 1796300000.5\r\nX-SG-Signature: " PUT_SIG "\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: " PUT_TS "\r\nX-SG-Signature: 20F68E5B3B89E9617C187F6B09205183B047F37574CEC619E42500D633ABB0F8\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", "X-SG-Sender: testsend\r\nX-SG-Timestamp: " PUT_TS "\r\nX-SG-Signature: f08701\r\nContent-Length: 75\r\n"),
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\nBroken header line\r\n"),
    HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n folded: x\r\n"),
  };
  sg_card_request r;
  size_t i, k;
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    memset(&r, 0x55, sizeof r);
    CHECK_INT(head(bad[i], &r), SG_REQ_BAD);
    for (k = 0; k < sizeof r; k++) if (((const unsigned char *)&r)[k]) break;
    CHECK_INT(k, sizeof r); /* nothing of a refused request is left to be used */
  }
  /* A zero byte anywhere in the head. */
  {
    char z[] = HEAD("PUT", "/cards/claude", AUTH(PUT_TS, PUT_SIG) "Content-Length: 75\r\n");
    z[30] = 0;
    CHECK_INT(sg_cardnet_parse_head(z, sizeof z - 1, &r), SG_REQ_BAD);
  }
}

static sg_card_request request(int is_delete, const char *ts, const char *sig, size_t body_len) {
  sg_card_request r;
  memset(&r, 0, sizeof r);
  r.is_delete = is_delete;
  snprintf(r.id, sizeof r.id, "claude");
  snprintf(r.sender, sizeof r.sender, "testsend");
  snprintf(r.timestamp, sizeof r.timestamp, "%s", ts);
  snprintf(r.signature, sizeof r.signature, "%s", sig);
  r.body_len = body_len;
  return r;
}

static void test_verify(void) {
  const uint64_t at = 1796300000000ull;
  sg_card_request put = request(0, PUT_TS, PUT_SIG, strlen(BODY)), del = request(1, DEL_TS, DEL_SIG, 0), bad;
  uint64_t last = at - 1000;
  CHECK_INT(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at, &last), 0);
  CHECK(last == at);
  /* The same request again is a replay. */
  CHECK(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at, &last) != 0);
  CHECK(last == at);
  CHECK_INT(sg_cardnet_verify(&del, secret, (const uint8_t *)"", at + 1, &last), 0);
  CHECK(last == at + 1);

  /* The window: 300 seconds either way, and not a millisecond more. */
  last = 0;
  CHECK_INT(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at + SG_CARDNET_WINDOW_MS, &last), 0);
  last = 0;
  CHECK(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at + SG_CARDNET_WINDOW_MS + 1, &last) != 0);
  CHECK(last == 0);
  last = 0;
  CHECK_INT(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at - SG_CARDNET_WINDOW_MS, &last), 0);
  last = 0;
  CHECK(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at - SG_CARDNET_WINDOW_MS - 1, &last) != 0);
  /* Not after the last one taken, even when the signature is right: at the floor is refused, one below is taken. */
  last = at;
  CHECK(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at, &last) != 0);
  last = at - 1;
  CHECK_INT(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at, &last), 0);

  /* Anything changed: another body, another id, another verb, another time, another secret, one digit of the
   * signature. The floor does not move for a request that is refused. */
  last = 0;
  {
    char other[sizeof BODY];
    memcpy(other, BODY, sizeof other);
    other[10] ^= 1;
    CHECK(sg_cardnet_verify(&put, secret, (const uint8_t *)other, at, &last) != 0);
  }
  bad = put; bad.body_len--;
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  bad = put; snprintf(bad.id, sizeof bad.id, "claudf");
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  bad = put; bad.is_delete = 1;
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  bad = put; snprintf(bad.timestamp, sizeof bad.timestamp, "1796300000001");
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  bad = put; bad.signature[63] = bad.signature[63] == '1' ? '2' : '1';
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  bad = put; bad.signature[0] = 'e';
  CHECK(sg_cardnet_verify(&bad, secret, (const uint8_t *)BODY, at, &last) != 0);
  {
    uint8_t other[SG_CARDNET_SECRET_LEN];
    memcpy(other, secret, sizeof other);
    other[SG_CARDNET_SECRET_LEN - 1] ^= 1;
    CHECK(sg_cardnet_verify(&put, other, (const uint8_t *)BODY, at, &last) != 0);
  }
  CHECK(last == 0);
  CHECK_INT(sg_cardnet_verify(&put, secret, (const uint8_t *)BODY, at, &last), 0);
}

static void test_sender_id(void) {
  CHECK(sg_cardnet_sender_ok("testsend"));
  CHECK(sg_cardnet_sender_ok("a0z9a0z9"));
  CHECK(!sg_cardnet_sender_ok("testsen"));
  CHECK(!sg_cardnet_sender_ok("testsendx"));
  CHECK(!sg_cardnet_sender_ok("Testsend"));
  CHECK(!sg_cardnet_sender_ok("test-end"));
  CHECK(!sg_cardnet_sender_ok(""));
  CHECK(!sg_cardnet_sender_ok(NULL));
}

void test_cardnet(void) {
  int i;
  for (i = 0; i < SG_CARDNET_SECRET_LEN; i++) secret[i] = (uint8_t)i;
  test_hmac();
  test_sign();
  test_head_edges();
  test_verify_handmade();
  test_parse();
  test_refused_heads();
  test_verify();
  test_sender_id();
}
