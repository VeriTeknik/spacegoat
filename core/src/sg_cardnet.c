/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Cards sent over a network (spec/device.md, "Cards over a network"): how a request is signed, how its head is read,
 * and when it is believed. Pure: bytes and clocks come from the caller. What is read here comes from anyone on the
 * network, before anything is known about them: nothing is copied without its length checked, nothing is believed
 * before the signature is, and a request that is refused leaves nothing behind.
 */
#include <string.h>

#include "sg/core.h"

#define BLOCK 64
/* "sg-card/v1\n" + method + " " + path + "\n" + timestamp + "\n" + 64 hex digits. */
#define MESSAGE_MAX 160

int sg_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *message, size_t message_len, uint8_t out[32]) {
  /* The two hashes are made over one buffer each; the messages here are short. A longer one is refused. */
  uint8_t block[BLOCK], inner[BLOCK + SG_HMAC_MESSAGE_MAX], outer[BLOCK + 32];
  size_t i;
  if (message_len > SG_HMAC_MESSAGE_MAX) {
    memset(out, 0, 32);
    return -1;
  }
  memset(block, 0, sizeof block);
  if (key_len > BLOCK) sg_sha256(key, key_len, block);
  else memcpy(block, key, key_len);
  for (i = 0; i < BLOCK; i++) {
    inner[i] = (uint8_t)(block[i] ^ 0x36);
    outer[i] = (uint8_t)(block[i] ^ 0x5c);
  }
  memcpy(inner + BLOCK, message, message_len);
  sg_sha256(inner, BLOCK + message_len, outer + BLOCK);
  sg_sha256(outer, sizeof outer, out);
  sg_wipe(block, sizeof block);
  sg_wipe(inner, sizeof inner);
  sg_wipe(outer, sizeof outer);
  return 0;
}

int sg_cardnet_sender_ok(const char *sender) {
  size_t i;
  if (!sender) return 0;
  for (i = 0; i < SG_CARDNET_SENDER_LEN; i++) {
    if (!((sender[i] >= 'a' && sender[i] <= 'z') || (sender[i] >= '0' && sender[i] <= '9'))) return 0;
  }
  return sender[SG_CARDNET_SENDER_LEN] == 0;
}

static int is_digits(const char *s, size_t min, size_t max) {
  size_t n = 0;
  for (; s[n]; n++) if (s[n] < '0' || s[n] > '9' || n >= max) return 0;
  return n >= min && !(n > 1 && s[0] == '0');
}

/* Printable ASCII without a space: nothing that could start a line of its own in the signed text. */
static int is_token(const char *s) {
  if (!s || !*s) return 0;
  for (; *s; s++) if (*s <= ' ' || *s > '~') return 0;
  return 1;
}

int sg_cardnet_sign(const uint8_t secret[SG_CARDNET_SECRET_LEN], const char *method, const char *path, const char *timestamp,
                    const uint8_t *body, size_t body_len, char signature[65]) {
  char message[MESSAGE_MAX], body_hex[65];
  uint8_t digest[32], mac[32];
  size_t n = 0, len;
  const char *parts[6];
  size_t i;
  signature[0] = 0;
  if (!is_token(method) || !is_token(path) || !timestamp || !is_digits(timestamp, 1, 13) || (body_len && !body)) return -1;
  sg_sha256(body ? body : (const uint8_t *)"", body_len, digest);
  sg_hex(body_hex, digest, 32);
  parts[0] = "sg-card/v1\n";
  parts[1] = method;
  parts[2] = " ";
  parts[3] = path;
  parts[4] = "\n";
  parts[5] = timestamp;
  for (i = 0; i < 6; i++) {
    len = strlen(parts[i]);
    if (n + len + 1 + 64 >= sizeof message) return -1;
    memcpy(message + n, parts[i], len);
    n += len;
  }
  message[n++] = '\n';
  memcpy(message + n, body_hex, 64);
  n += 64;
  if (sg_hmac_sha256(secret, SG_CARDNET_SECRET_LEN, (const uint8_t *)message, n, mac) != 0) {
    sg_wipe(message, sizeof message);
    return -1;
  }
  sg_hex(signature, mac, 32);
  sg_wipe(mac, sizeof mac);
  sg_wipe(message, sizeof message);
  return 0;
}

/* ---- the head of a request ---- */

static int same_name(const char *line, size_t len, const char *name) {
  size_t i, n = strlen(name);
  if (len != n) return 0;
  for (i = 0; i < n; i++) {
    char a = line[i], b = name[i];
    if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
    if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
    if (a != b) return 0;
  }
  return 1;
}

/* A header's value without the spaces around it, if it fits `cap` - 1 bytes. */
static int value_of(const char *v, size_t len, char *out, size_t cap) {
  while (len && (*v == ' ' || *v == '\t')) { v++; len--; }
  while (len && (v[len - 1] == ' ' || v[len - 1] == '\t')) len--;
  if (len == 0 || len >= cap) return 0;
  memcpy(out, v, len);
  out[len] = 0;
  return 1;
}

static int read_head(const char *buf, size_t head_len, sg_card_request *out) {
  enum { H_SENDER = 1, H_TIME = 2, H_SIG = 4, H_LEN = 8 };
  const char *p = buf, *end = buf + head_len - 2; /* up to the empty line */
  const char *line_end;
  unsigned seen = 0;
  size_t i, id_len;
  char number[8];
  /* The request line. */
  line_end = memchr(p, '\r', (size_t)(end - p));
  if (!line_end) return 0;
  if ((size_t)(line_end - p) > 4 && memcmp(p, "PUT ", 4) == 0) p += 4;
  else if ((size_t)(line_end - p) > 7 && memcmp(p, "DELETE ", 7) == 0) { out->is_delete = 1; p += 7; }
  else return 0;
  if ((size_t)(line_end - p) < 7 + 1 + 9 || memcmp(p, "/cards/", 7) != 0) return 0;
  p += 7;
  id_len = (size_t)(line_end - p) - 9;
  if (id_len < 1 || id_len > SG_CARD_ID_MAX || memcmp(p + id_len, " HTTP/1.1", 9) != 0) return 0;
  memcpy(out->id, p, id_len);
  out->id[id_len] = 0;
  if (!sg_card_id_ok(out->id)) return 0; /* also: no query, no second slash, no space */
  if (line_end[1] != '\n') return 0; /* CR LF, as every line */
  p = line_end + 2;
  /* The header lines. */
  while (p < end) {
    const char *colon, *name = p;
    size_t name_len, value_len;
    line_end = p;
    while (line_end < end && *line_end != '\r') line_end++;
    if (*name == ' ' || *name == '\t') return 0; /* a folded line */
    colon = memchr(name, ':', (size_t)(line_end - name));
    if (!colon || colon == name) return 0;
    name_len = (size_t)(colon - name);
    for (i = 0; i < name_len; i++) if (name[i] <= ' ' || name[i] > '~') return 0;
    value_len = (size_t)(line_end - colon - 1);
    for (i = 0; i < value_len; i++) if ((unsigned char)colon[1 + i] < 0x20 && colon[1 + i] != '\t') return 0;
    if (same_name(name, name_len, "X-SG-Sender")) {
      if ((seen & H_SENDER) || !value_of(colon + 1, value_len, out->sender, sizeof out->sender) || !sg_cardnet_sender_ok(out->sender)) return 0;
      seen |= H_SENDER;
    } else if (same_name(name, name_len, "X-SG-Timestamp")) {
      if ((seen & H_TIME) || !value_of(colon + 1, value_len, out->timestamp, sizeof out->timestamp) || !is_digits(out->timestamp, 1, 13)) return 0;
      seen |= H_TIME;
    } else if (same_name(name, name_len, "X-SG-Signature")) {
      if ((seen & H_SIG) || !value_of(colon + 1, value_len, out->signature, sizeof out->signature) || strlen(out->signature) != 64) return 0;
      for (i = 0; i < 64; i++) {
        char c = out->signature[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
      }
      seen |= H_SIG;
    } else if (same_name(name, name_len, "Content-Length")) {
      size_t n = 0;
      if ((seen & H_LEN) || !value_of(colon + 1, value_len, number, sizeof number) || !is_digits(number, 1, 4)) return 0;
      for (i = 0; number[i]; i++) n = n * 10u + (size_t)(number[i] - '0');
      out->body_len = n;
      seen |= H_LEN;
    } else if (same_name(name, name_len, "Transfer-Encoding")) {
      return 0; /* a body of unknown length is not read */
    }
    /* A line ends in CR LF and nothing else. */
    if (line_end + 1 >= buf + head_len || line_end[1] != '\n') return 0;
    p = line_end + 2;
  }
  if ((seen & (H_SENDER | H_TIME | H_SIG)) != (H_SENDER | H_TIME | H_SIG)) return 0;
  if (out->is_delete) return out->body_len == 0;
  return (seen & H_LEN) && out->body_len >= 1 && out->body_len <= SG_CARD_BODY_MAX;
}

sg_req_state sg_cardnet_parse_head(const char *buf, size_t len, sg_card_request *out) {
  size_t i, head_len = 0;
  memset(out, 0, sizeof *out);
  if (len > SG_CARDNET_HEAD_MAX) len = SG_CARDNET_HEAD_MAX;
  for (i = 0; i < len; i++) {
    /* Text only: a zero byte or a line feed without its carriage return is not HTTP as it is spoken here. */
    if (buf[i] == 0 || (buf[i] == '\n' && (i == 0 || buf[i - 1] != '\r'))) return SG_REQ_BAD;
    if (i >= 3 && buf[i] == '\n' && buf[i - 1] == '\r' && buf[i - 2] == '\n' && buf[i - 3] == '\r') {
      head_len = i + 1;
      break;
    }
  }
  if (!head_len) return len >= SG_CARDNET_HEAD_MAX ? SG_REQ_BAD : SG_REQ_MORE;
  if (read_head(buf, head_len, out)) {
    out->head_len = head_len;
    return SG_REQ_OK;
  }
  sg_wipe(out, sizeof *out);
  return SG_REQ_BAD;
}

int sg_cardnet_verify(const sg_card_request *request, const uint8_t secret[SG_CARDNET_SECRET_LEN], const uint8_t *body,
                      uint64_t now_ms, uint64_t *last_ms) {
  char path[8 + SG_CARD_ID_MAX + 1], expected[65];
  uint64_t at = 0;
  unsigned diff = 0;
  size_t i;
  if (!request || !last_ms || !sg_card_id_ok(request->id) || !is_digits(request->timestamp, 1, 13) || strlen(request->signature) != 64 ||
      request->body_len > SG_CARD_BODY_MAX) return -1;
  memcpy(path, "/cards/", 7);
  memcpy(path + 7, request->id, strlen(request->id) + 1);
  if (sg_cardnet_sign(secret, request->is_delete ? "DELETE" : "PUT", path, request->timestamp, body, request->body_len, expected) != 0) return -1;
  /* Every digit is looked at, whatever the first ones were: how long this takes says nothing about them. */
  for (i = 0; i < 64; i++) diff |= (unsigned)(expected[i] ^ request->signature[i]);
  sg_wipe(expected, sizeof expected);
  if (diff) return -1;
  /* Only now, with the signature right, does its time mean anything. */
  for (i = 0; request->timestamp[i]; i++) at = at * 10u + (uint64_t)(request->timestamp[i] - '0');
  if (at > now_ms + SG_CARDNET_WINDOW_MS || at + SG_CARDNET_WINDOW_MS < now_ms || at <= *last_ms) return -1;
  *last_ms = at;
  return 0;
}
