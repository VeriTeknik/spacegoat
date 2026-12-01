/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The portable core of a SpaceGoat display device. Plain C99: no platform headers, no dynamic memory, no I/O.
 * The network, the clock, randomness, storage and the screen are the board's; the core decides.
 * The contract it implements is spec/device.md.
 */
#ifndef SG_CORE_H
#define SG_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- hashing and encoding ---- */

void sg_sha256(const uint8_t *data, size_t len, uint8_t out[32]);
/* Lower case; writes 2 * len + 1 bytes. */
void sg_hex(char *out, const uint8_t *in, size_t len);
/* RFC 4648 base64url without padding, NUL-terminated; returns the length without the NUL. */
size_t sg_b64url(char *out, const uint8_t *in, size_t len);
/* Zeroes memory in a way the compiler may not remove. */
void sg_wipe(void *p, size_t len);

/* ---- identity and request signature ---- */

typedef struct {
  uint8_t secret_key[64];
  uint8_t public_key[32];
} sg_identity;

/* The key id header value. A label: the hub service stores it and decides nothing by it. */
#define SG_KEY_ID "device-key-1"
/* The longest request message the core builds or signs, in bytes. */
#define SG_REQUEST_MESSAGE_MAX 512

/* The Ed25519 key of a 32-byte seed. The seed is wiped by the call: keep it in storage, not in memory. */
void sg_identity_from_seed(sg_identity *id, uint8_t seed[32]);
/* "ed25519:<base64url(32 bytes)>", 51 characters and a NUL. */
void sg_public_key_string(const sg_identity *id, char out[52]);

/*
 * The message a request signature covers (spec/device.md, "Request signature"):
 *   "vt-machine/v1\n" principal "\n" METHOD " " path "\n" timestamp "\n" sha256hex(body)
 * `path` is the path with its query string. `timestamp` is ten decimal digits (Unix seconds).
 * Returns the length written, or 0 when it does not fit in `cap` or a field could break the line structure
 * (a control character or space where none belongs). Nothing is truncated.
 */
size_t sg_request_message(const char *principal, const char *method, const char *path, const char *timestamp,
                          const uint8_t *body, size_t body_len, char *out, size_t cap);
/* The signature header value: base64url of the 64-byte signature, 86 characters and a NUL. Returns 0, or -1 (and an
 * empty string) when the message cannot be built. */
int sg_sign_request(const sg_identity *id, const char *principal, const char *method, const char *path,
                    const char *timestamp, const uint8_t *body, size_t body_len, char sig_out[87]);

/* ---- pairing code and key fingerprint ---- */

#define SG_CODE_LEN 8
/* No look-alikes: no I/1, O/0, S/5, B/8, Z/2. */
#define SG_CODE_ALPHABET "ACDEFGHJKLMNPQRTUVWXY34679"
#define SG_FINGERPRINT_LEN 19

/*
 * A pairing code from the board's random source. `next_byte` must return uniformly random bytes (a hardware
 * generator with its entropy source running). Bytes 234..255 are discarded so that every character is equally
 * likely; the rest pick `byte mod 26`. The code is a secret until it is claimed: do not log it.
 */
void sg_pairing_code(uint8_t (*next_byte)(void *ctx), void *ctx, char out[SG_CODE_LEN + 1]);
/* Exactly SG_CODE_LEN characters of the alphabet. */
int sg_is_pairing_code(const char *s);
/*
 * "XXXX XXXX XXXX XXXX": the first 16 hex digits (64 bits) of SHA-256 over the 32 key bytes, upper case.
 * Show all of it, always: the person pairing the device compares it with what the panel shows.
 */
void sg_fingerprint(const uint8_t public_key[32], char out[SG_FINGERPRINT_LEN + 1]);

#ifdef __cplusplus
}
#endif
#endif
