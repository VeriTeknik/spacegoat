/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The release check of spec/update.md: a device judges a release envelope (sections 2 to 4) and, after `ok`, the file
 * it downloads. Plain C99, no dynamic memory, no I/O; the same check for every board.
 */
#ifndef SG_RELEASE_H
#define SG_RELEASE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The longest envelope a device takes, in bytes (update.md section 4). */
#define SG_RELEASE_ENVELOPE_MAX 2048

/* The results of update.md section 4, steps 1 to 10, in its order. The eleventh code, `bad_artifact`, is the file
 * checks' result: sg_release_artifact_ok returning 0. */
typedef enum {
  SG_REL_OK,
  SG_REL_MALFORMED,
  SG_REL_BUSY,
  SG_REL_UNKNOWN_KEY,
  SG_REL_BAD_SIGNATURE,
  SG_REL_WRONG_FAMILY,
  SG_REL_WRONG_MODEL,
  SG_REL_NOT_NEWER,
  SG_REL_FAILED_BEFORE,
  SG_REL_NEEDS_INTERMEDIATE
} sg_release_result;

/* The code a device reports for a result (update.md section 9, `lastResult`): "ok", "malformed", ... */
const char *sg_release_result_code(sg_release_result result);

/* What a device knows of itself, from its own image and storage (update.md sections 5 and 10). `format` is the one
 * artifact format its model installs. A counter that is empty is -1. */
typedef struct {
  const char *family, *model, *format;
  int64_t confirmed, trying, last_failed; /* -1 = empty */
} sg_release_device;

/* An embedded release key: its id (NUL-terminated) and its 32 public key bytes. sg_release_key_set builds one from the
 * text form of update.md section 3 ("ed25519:" and canonical base64url). A key text that does not decode keeps its id
 * and sets `bad_text`: an envelope naming that id is bad_signature, as update.md section 3 says, not unknown_key.
 * An entry filled by hand with `bad_text` 0 is taken as its bytes.
 * `key_id` holds at most 31 characters. The key id grammar allows 63, but the four ids of update.md section 11 fit;
 * whoever builds the key table refuses an id that does not fit rather than cut it short. An entry whose buffer holds
 * no NUL matches nothing, and an envelope naming a longer id is unknown_key. */
typedef struct {
  char key_id[32];
  uint8_t public_key[32];
  uint8_t bad_text; /* 1: the configured key text did not decode; the key verifies nothing */
} sg_release_key;

/* Fills `out` with the key `key_id` whose text is `text`. Returns 0, leaving `out` as it was, when `key_id` is NULL,
 * empty or longer than 31 characters: the table is then to be refused. Otherwise returns 1; a `text` that is NULL or
 * not "ed25519:" and 43 characters of canonical base64url sets `bad_text`. `out` is not NULL. */
int sg_release_key_set(sg_release_key *out, const char *key_id, const char *text);

/* A manifest that passed, its fields copied (update.md section 2). */
typedef struct {
  char family[9];         /* "gosterge" or "hub" */
  char model[33];         /* ^[a-z0-9][a-z0-9-]{1,31}$ */
  char version[15];       /* ^[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}$ */
  int64_t counter;        /* 1 .. 2^53 - 1 */
  int64_t min_source_counter;
  int security_fix;       /* 0 or 1 */
  int chip_security_version; /* 0 .. 15, or -1 for null */
  uint8_t sha256[32];     /* artifact.sha256 as bytes */
  uint32_t size;          /* artifact.size */
  char format[12];        /* artifact.format: "esp-app" or "rauc-bundle" */
  char published_at[25];  /* YYYY-MM-DDTHH:MM:SS.fffZ */
  char key_id[64];        /* the key id the signature named */
} sg_release_manifest;

/*
 * Judges an envelope as update.md section 4 says: the first rule that applies gives the result. `keys` are the
 * `key_count` release keys the device embeds (two). `out` is written only when the result is SG_REL_OK; on any other
 * result it is left as it was.
 * Preconditions: `dev`, its three strings and `out` are not NULL, and `keys` is not NULL when `key_count` is not 0.
 * A NULL `envelope` is malformed.
 */
sg_release_result sg_release_check(const uint8_t *envelope, size_t len, const sg_release_device *dev,
                                   const sg_release_key *keys, size_t key_count, sg_release_manifest *out);

/* The file checks of update.md section 4, in their order. `size` is the number of bytes received and `sha256` the
 * SHA-256 of those bytes. Returns 1 when `size` equals `m->size` and `sha256` equals `m->sha256`, 0 (`bad_artifact`)
 * otherwise. The digest is read only when the size matches. Preconditions: `m` is not NULL, and `sha256` points to 32
 * readable bytes whenever `size` equals `m->size`. */
int sg_release_artifact_ok(const sg_release_manifest *m, uint64_t size, const uint8_t sha256[32]);

#ifdef __cplusplus
}
#endif
#endif
