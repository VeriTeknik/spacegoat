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

/* Holds the private key: keep one, for as long as it is needed, and call sg_identity_wipe before it goes away. */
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
void sg_identity_wipe(sg_identity *id);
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

/* The id of a paired device as the hub writes it: 36 characters, lower-case hex, hyphens at 8, 13, 18 and 23. */
int sg_is_device_id(const char *s);
#define SG_DEVICE_PRINCIPAL_LEN 43
/* "device:<id>", the principal a paired device signs with. Returns 0, or -1 and an empty string when `device_id`
 * is not a device id. */
int sg_device_principal(const char *device_id, char out[SG_DEVICE_PRINCIPAL_LEN + 1]);
/* The path a paired device reads its company's status from: no query string, no body. */
#define SG_STATUS_PATH "/api/ops/devices/status"
/* GET this path with the device's language after it ("tr" or "en"), signed as the status request is. */
#define SG_HUBVIEWS_PATH "/api/ops/devices/views/"

/* ---- pairing code and key fingerprint ---- */

#define SG_CODE_LEN 8
/* No look-alikes: no I/1, O/0, S/5, B/8, Z/2. */
#define SG_CODE_ALPHABET "ACDEFGHJKLMNPQRTUVWXY34679"
#define SG_FINGERPRINT_LEN 19
/* How many random bytes a code may throw away before the source is taken to be broken. */
#define SG_CODE_MAX_DISCARDS 64

/*
 * A pairing code from the board's random source. `next_byte` must return uniformly random bytes (a hardware
 * generator with its entropy source running). Bytes 234..255 are discarded so that every character is equally
 * likely; the rest pick `byte mod 26`. The code is a secret until it is claimed: do not log it.
 * Returns 0, or -1 with an empty code when the source keeps returning discarded values (a dead generator). A source
 * stuck on an accepted value cannot be told from a random one here: the board checks its generator's health.
 */
int sg_pairing_code(uint8_t (*next_byte)(void *ctx), void *ctx, char out[SG_CODE_LEN + 1]);
/* Exactly SG_CODE_LEN characters of the alphabet. */
int sg_is_pairing_code(const char *s);
/*
 * "XXXX XXXX XXXX XXXX": the first 16 hex digits (64 bits) of SHA-256 over the 32 key bytes, upper case.
 * Show all of it, always: the person pairing the device compares it with what the panel shows.
 */
void sg_fingerprint(const uint8_t public_key[32], char out[SG_FINGERPRINT_LEN + 1]);

/* ---- enrollment: asking to be paired ---- */

/* The longest answer body the core reads. A longer one is an unexpected answer. */
#define SG_ENROLL_BODY_MAX 512
#define SG_ENROLL_POLL_S 10u
#define SG_ENROLL_BACKOFF_MAX_S 300u

typedef enum { SG_TRANSPORT_OK = 0, SG_TRANSPORT_NETWORK, SG_TRANSPORT_TLS } sg_transport;

/* What the board does next. */
typedef enum {
  SG_ENROLL_NEED_CODE,  /* make a code (sg_pairing_code), store it, call sg_enroll_set_code */
  SG_ENROLL_NEED_CLOCK, /* (re)synchronise the clock, then call sg_enroll_clock_synced. The core does not pace this:
                           a board whose time service does not answer backs off its own retries */
  SG_ENROLL_WAIT,       /* nothing yet */
  SG_ENROLL_POLL,       /* send the request, then call sg_enroll_on_reply */
  SG_ENROLL_DONE        /* paired: device_id is set */
} sg_enroll_action;

/* What the screen says. */
typedef enum {
  SG_VIEW_STARTING,
  SG_VIEW_PAIRING,     /* code and fingerprint; the hub holds the request */
  SG_VIEW_PAIRED,
  SG_VIEW_NO_CLOCK,    /* the clock is not known yet */
  SG_VIEW_NOT_OPEN,    /* 404: the hub does not offer this yet */
  SG_VIEW_BUSY,        /* 429, 503 */
  SG_VIEW_UNREACHABLE, /* no network path to the hub */
  SG_VIEW_TLS,         /* the hub's certificate did not verify */
  SG_VIEW_REFUSED,     /* 401 twice: the hub does not say why */
  SG_VIEW_UNEXPECTED   /* any other answer */
} sg_enroll_view;

/* What sg_enroll_on_reply asks the board to store. */
typedef enum {
  SG_ENROLL_KEEP,     /* nothing to store */
  SG_ENROLL_PAIRED,   /* store device_id, erase the stored code */
  SG_ENROLL_NEW_CODE  /* erase the stored code: the next action is SG_ENROLL_NEED_CODE */
} sg_enroll_change;

typedef struct {
  char code[SG_CODE_LEN + 1]; /* empty: none */
  char device_id[37];         /* empty: not paired */
  sg_enroll_view view;
  uint64_t expires_unix;      /* when the hub drops the pending request; 0: unknown */
  /* internal */
  uint64_t next_at;
  uint32_t backoff_s;
  uint8_t unauthorized; /* 401s since the hub last accepted a request */
  uint8_t conflicts;    /* 409s since the hub last accepted a request */
  uint8_t resync;
} sg_enroll;

typedef struct {
  sg_transport transport;
  int http_status;
  const char *body; /* may be NULL when body_len is 0; need not be NUL-terminated */
  size_t body_len;  /* the length received; more than SG_ENROLL_BODY_MAX is never parsed */
} sg_enroll_reply;

/* `stored_code` and `stored_device_id` are what storage holds, or NULL. Anything malformed is ignored. */
void sg_enroll_init(sg_enroll *e, const char *stored_code, const char *stored_device_id);
/* `now_s` is a monotonic clock in seconds (uptime), not the wall clock. `clock_known`: the wall clock is set. */
sg_enroll_action sg_enroll_next(sg_enroll *e, uint64_t now_s, int clock_known);
/* 0, or -1 when `code` is not a pairing code. */
int sg_enroll_set_code(sg_enroll *e, const char *code);
/* Call only after the clock was really set again: it lets the next request go out. */
void sg_enroll_clock_synced(sg_enroll *e);
/* `jitter` is a random number; it only ever lengthens a back-off, by at most a quarter. */
sg_enroll_change sg_enroll_on_reply(sg_enroll *e, const sg_enroll_reply *reply, uint64_t now_s, uint32_t jitter);
/* The request body: {"code":"...","publicKey":"..."}. Returns its length, or 0 when an input is malformed or it
 * does not fit. */
size_t sg_enroll_body(const char *public_key, const char *code, char *out, size_t cap);
/* "YYYY-MM-DDTHH:MM:SS[.fff]Z" to Unix seconds; 0 for anything else. */
uint64_t sg_parse_utc(const char *iso);

/* ---- status: what a paired device reads (spec/device.md, "Status") ---- */

/* The longest answer body the hub sends, by contract. A longer one is not parsed. */
#define SG_STATUS_BODY_MAX 2048
#define SG_STATUS_ITEMS_MAX 5
/* Code points, as the hub counts them; a code point is at most four bytes. */
#define SG_COMPANY_NAME_POINTS 64
#define SG_ITEM_NAME_POINTS 48

typedef enum { SG_LEVEL_CALM, SG_LEVEL_DECISION_PENDING, SG_LEVEL_CRITICAL, SG_LEVEL_UNKNOWN } sg_level;
typedef enum {
  SG_LABEL_ALL_CALM,
  SG_LABEL_DECISIONS_PENDING,
  SG_LABEL_UNREACHABLE,
  SG_LABEL_NO_MONITORING,
  SG_LABEL_MONITORING_PAUSED,
  SG_LABEL_MONITORING_STALE
} sg_label;
/* SG_KIND_SERVICE: a kind this software does not know; the list may grow without a new version. */
typedef enum { SG_KIND_SERVICE, SG_KIND_VPS, SG_KIND_SERVER, SG_KIND_DOMAIN, SG_KIND_CONTRACT_ITEM } sg_kind;

typedef struct {
  sg_kind kind;
  char name[SG_ITEM_NAME_POINTS * 4 + 1]; /* empty: no name to show */
  uint64_t since_unix;
} sg_status_item;

/* The device's settings from the hub service (spec/device.md 7.8). All zero is the defaults, which an answer without
 * the field means: `normal`, not quiet, 0 (a calm screen never darkens by itself). */
typedef enum { SG_LOUDNESS_NORMAL = 0, SG_LOUDNESS_OFF, SG_LOUDNESS_LOW, SG_LOUDNESS_HIGH } sg_loudness;
typedef struct {
  sg_loudness sound;
  uint8_t quiet;         /* the device's quiet time is on: no sound, and a calm screen darkens 30 s after an input */
  uint32_t screen_off_s; /* 300, 600 or 1800 seconds a calm screen stays lit outside the quiet time; 0: never dark */
} sg_device_settings;

typedef struct {
  char company[SG_COMPANY_NAME_POINTS * 4 + 1];
  sg_level level;
  sg_label label;
  uint32_t count;
  char revision[17]; /* compared for equality only */
  uint8_t item_count; /* 0 unless the level is critical */
  sg_status_item items[SG_STATUS_ITEMS_MAX];
  uint32_t total, reachable, not_live;
  uint8_t fresh, show_names;
  uint32_t next_poll_s; /* as sent; sg_status paces by it within bounds */
  /* The update hint (spec/update.md section 6), `"update":{"counter":<n>}`: its counter, 0 when the field is absent,
   * not of that form, or there twice. A malformed hint never makes the body not a status: it is skipped. */
  int64_t update_counter;
  /* 1 when an `update` field was there and was skipped (not of that form, or there twice): a hint the device already
   * holds stays as it is, since a malformed field says nothing; 0 when the field was absent or read. */
  uint8_t update_malformed;
  /* The settings field (spec/device.md 7.8): the defaults (all zero) when it is absent, and when it is not of its
   * shape (a field missing, repeated or extra, a value of another type or outside its table, `settings` there twice):
   * such a field is skipped whole and the body is still a status. They live and go with the body (sg_status). */
  sg_device_settings settings;
} sg_status_body;

typedef enum {
  SG_PARSE_OK = 0,
  SG_PARSE_MALFORMED, /* not a body of this contract: nothing of it is used */
  SG_PARSE_VERSION    /* well-formed, of a version this software does not know */
} sg_parse_result;

/*
 * Reads a version 1 status body. Strict where a mistake could show something false: every field of the contract
 * must be present once and of its type, a level or label outside the vocabulary is refused, and so is a calm
 * headline over stale data. Lenient where the contract allows growth: unknown fields are skipped and an unknown
 * item kind is a service. Names are valid UTF-8 without control characters; only \" and \\ are unescaped.
 * `out` is all zero unless the result is SG_PARSE_OK. No memory is allocated and nothing past `len` is read.
 */
sg_parse_result sg_status_parse(const char *body, size_t len, sg_status_body *out);

#define SG_STATUS_POLL_MIN_S 5u
/* Half of SG_STATUS_STALE_S: a hub that answers is asked twice before what it said would go stale. */
#define SG_STATUS_POLL_MAX_S 30u
#define SG_STATUS_BACKOFF_MIN_S 10u
#define SG_STATUS_BACKOFF_MAX_S 300u
/* Without an answer for this long, what the device knew is no longer shown. */
#define SG_STATUS_STALE_S 60u
/* How often a refused device, or one that needs newer software, asks again. */
#define SG_STATUS_REFUSED_POLL_S 300u
/* How often a critical headline that goes on is recalled by a sound. */
#define SG_STATUS_REMINDER_S 600u

typedef enum {
  SG_STATUS_NEED_CLOCK, /* (re)synchronise the clock, then call sg_status_clock_synced */
  SG_STATUS_WAIT,
  SG_STATUS_POLL        /* send the request, then call sg_status_on_reply */
} sg_status_action;

/* What the screen says. Only SG_SVIEW_CONFIRM and SG_SVIEW_STATUS show anything of the company. */
typedef enum {
  SG_SVIEW_CONNECTING,
  SG_SVIEW_CONFIRM,      /* body.company only: the person has not confirmed the company on the device yet */
  SG_SVIEW_STATUS,       /* body */
  SG_SVIEW_NO_CLOCK,
  SG_SVIEW_NOT_OPEN,     /* 404 */
  SG_SVIEW_BUSY,         /* 429, 503 */
  SG_SVIEW_UNREACHABLE,
  SG_SVIEW_TLS,
  SG_SVIEW_REFUSED,      /* 401 twice: revoked, or a clock that cannot be set right. The hub does not say */
  SG_SVIEW_UNEXPECTED,
  SG_SVIEW_UPDATE_NEEDED /* the hub answers in a version this software does not know */
} sg_status_view;

/* What sg_status_on_reply returns: sounds to make, each at most once per change. */
#define SG_EV_ALERT_CRITICAL 1u  /* became critical, or more services are down than before */
#define SG_EV_ALERT_RECOVERED 2u /* was critical; the hub now says calm or decision pending */

typedef struct {
  sg_transport transport;
  int http_status;
  const char *body;       /* may be NULL when body_len is 0; need not be NUL-terminated */
  size_t body_len;        /* the length received; more than SG_STATUS_BODY_MAX is never parsed */
  uint32_t retry_after_s; /* the Retry-After header in seconds; 0: none */
} sg_status_reply;

typedef struct {
  sg_status_body body; /* all zero unless `have`; before confirmation only `company` is ever set */
  uint8_t have;
  uint8_t confirmed;
  sg_status_view view;
  /* internal */
  uint64_t next_at, last_ok_at, reminder_at;
  uint32_t backoff_s, alert_count;
  uint32_t reads; /* status bodies read from the hub; only ever counts up (wraps) */
  sg_status_view fault; /* what the last failure looked like; SG_SVIEW_CONNECTING: none */
  uint8_t unauthorized, resync, alert_critical, muted;
} sg_status;

/* `confirmed`: storage says the person confirmed the company for the stored device id. */
void sg_status_init(sg_status *s, int confirmed);
/* `now_s` is a monotonic clock in seconds, not the wall clock. Also ages the data: call it at least once a second
 * and draw `view` after it. */
sg_status_action sg_status_next(sg_status *s, uint64_t now_s, int clock_known);
void sg_status_clock_synced(sg_status *s);
/* Returns SG_EV_* bits. `jitter` is a random number; it only ever lengthens a wait, by at most a quarter. */
unsigned sg_status_on_reply(sg_status *s, const sg_status_reply *reply, uint64_t now_s, uint32_t jitter);
/* The person confirmed the company on the device (store that first). Nothing is shown from the answers read
 * before: the status is asked for again at once. Does nothing unless a name is held to be confirmed. */
void sg_status_confirm(sg_status *s);
/* Until when, on the monotonic clock, what is held may stand on a screen; 0 when nothing is held. For a board
 * whose loop can be held up by a slow request: it takes the status off the screen at that moment by other means. */
uint64_t sg_status_shown_until(const sg_status *s);
/* 1 when a reminder sound is due; asking counts as making it. */
int sg_status_reminder_due(sg_status *s, uint64_t now_s);
/* A touch: no more reminders until the headline stops being critical. */
void sg_status_mute(sg_status *s);

/* ---- screen flow: which screen, what a button means, what the board stores (spec/device.md, "Screen flow") ---- */

/* A critical headline shows its items in turn; the frame of a fresh alert flashes for a while. */
#define SG_FLOW_ITEM_TURN_MS 4000u
#define SG_FLOW_FLASH_S 10u
#define SG_FLOW_FLASH_HALF_MS 400u
/* The board's clock retries while its time service is silent. */
#define SG_FLOW_CLOCK_RETRY_MIN_S 15u
#define SG_FLOW_CLOCK_RETRY_MAX_S 300u

typedef enum {
  SG_SCREEN_STARTING,
  SG_SCREEN_NO_NETWORK,    /* not paired, and no network to pair over */
  SG_SCREEN_PAIRING,       /* code, fingerprint, time left, `reason` as its status line */
  SG_SCREEN_CONNECTING,    /* paired, nothing read yet */
  SG_SCREEN_CONFIRM,       /* `company`, to be confirmed: primary "not my company", secondary "correct" */
  SG_SCREEN_STATUS,        /* `status` */
  SG_SCREEN_OFFLINE,       /* the hub cannot be read; `reason` says why */
  SG_SCREEN_REFUSED,       /* primary: pair again */
  SG_SCREEN_UPDATE_NEEDED,
  SG_SCREEN_RESET_CONFIRM, /* primary: cancel, secondary: erase */
  SG_SCREEN_HALT           /* the device stopped; `reason` says why. Nothing leaves this screen */
} sg_screen;

typedef enum {
  SG_REASON_NONE,
  SG_REASON_NO_NETWORK,
  SG_REASON_NO_CLOCK,
  SG_REASON_NOT_OPEN,
  SG_REASON_BUSY,
  SG_REASON_UNREACHABLE,
  SG_REASON_TLS,
  SG_REASON_UNEXPECTED,
  SG_REASON_REFUSED,
  SG_REASON_PAIR_WAITING, /* the first pairing request is on its way */
  SG_REASON_STORAGE,
  SG_REASON_RNG
} sg_reason;

/* One input model for a touch panel, a keyboard and a single button. PRIMARY is always the safe choice of a
 * screen and where the focus starts; nothing is erased by PRIMARY, TAP or HOLD. */
typedef enum { SG_IN_NONE, SG_IN_PRIMARY, SG_IN_SECONDARY, SG_IN_TAP, SG_IN_HOLD } sg_input;

/* What the board is asked to do. One at a time: until sg_flow_done is called for it, no other job is given. */
typedef enum {
  SG_JOB_NONE,
  SG_JOB_CLOCK,           /* make the wall clock known (again); ok: it is */
  SG_JOB_ENROLL,          /* send the enrollment request with sg_flow_code; result.enroll */
  SG_JOB_STATUS,          /* send the status request for sg_flow_device_id; result.status */
  SG_JOB_STORE_CODE,      /* store sg_flow_code */
  SG_JOB_STORE_DEVICE_ID, /* store sg_flow_device_id */
  SG_JOB_ERASE_CONFIRMED, /* erase the stored confirmation: given before a new device id is stored */
  SG_JOB_ERASE_CODE,      /* erase the stored code; a failure is not fatal */
  SG_JOB_STORE_CONFIRMED, /* store sg_flow_device_id as the device id whose company was confirmed */
  SG_JOB_ERASE_PAIRING,   /* erase the stored code (spent; an earlier erase may have failed), then the stored
                             confirmation, then the stored device id, in that order; the key stays */
  SG_JOB_WIPE_ALL,        /* erase everything, the key FIRST, and start over; ok: erased. A wipe cut short then leaves
                             no key, and the next start erases every pairing value before it makes a new key; other
                             values may survive it */
  SG_JOB_VIEWS            /* send the views request for sg_flow_device_id on sg_flow_views_path, and give up on it after
                             SG_HUBVIEWS_TIMEOUT_S for the whole exchange; result.views. Only on a board that called
                             sg_flow_views, and the last in line: see there */
} sg_job;

#define SG_FLOW_TONE_READY 1u
#define SG_FLOW_TONE_PAIRED 2u
#define SG_FLOW_TONE_CRITICAL 4u
#define SG_FLOW_TONE_RECOVERED 8u
#define SG_FLOW_TONE_REMINDER 16u
#define SG_FLOW_TONE_ERROR 32u

typedef struct {
  uint64_t now_s;     /* monotonic seconds */
  uint64_t mono_ms;   /* monotonic milliseconds, for what blinks and turns */
  uint64_t wall_unix; /* the wall clock; read only when clock_known */
  int clock_known;
  int net_up;
  sg_input input;     /* what the person did since the last step, on the screen the last step left */
  uint32_t jitter;    /* a random number */
  /* When the press that made `input` began, on the clock of mono_ms (a key: when it went down; a touch: when the
   * finger came down). 0: not known, and the step's own mono_ms is taken, which is never earlier. */
  uint64_t input_down_ms;
  /* 1: the press that made `input` was not seen to end (the board lost track of it: a touch controller silent under
   * the finger). It may answer a button that commits nothing, never one that commits (spec/device.md 8.1). */
  int input_unconfirmed;
} sg_flow_tick;

/* A button that commits something (stores a confirmation, erases, pairs again) does not take a press that began
 * within this many milliseconds of its question being put on the glass (spec/device.md 8.1): a second tap meant for
 * the screen that went, at the same spot, commits nothing. A button that commits nothing (cancel, "not my company?",
 * close) is not held back. The flow applies it to its own questions; a board applies it to its own menus with
 * sg_commit_too_soon. */
#define SG_FLOW_COMMIT_GUARD_MS 700u
/* 1 when a press that began at `down_ms` is too soon for a committing button on a screen put on the glass at
 * `shown_ms` (both on one monotonic millisecond clock). */
int sg_commit_too_soon(uint64_t shown_ms, uint64_t down_ms);

/* Declared in full below, with the views and the hub views. */
struct sg_view;
struct sg_hubviews;

/* The answer to the views request. */
typedef struct {
  int http_status;  /* 0: no answer within SG_HUBVIEWS_TIMEOUT_S, a lost connection, a certificate that did not verify */
  const char *body; /* a 200's body, as received; may be NULL when body_len is 0; need not be NUL-terminated */
  size_t body_len;
} sg_hubviews_reply;

typedef struct {
  int ok;
  const sg_enroll_reply *enroll;   /* for SG_JOB_ENROLL; NULL: the request did not get through */
  const sg_status_reply *status;   /* for SG_JOB_STATUS; NULL: the request did not get through */
  const sg_hubviews_reply *views;  /* for SG_JOB_VIEWS; NULL: the request did not get through */
} sg_flow_result;

typedef struct {
  sg_screen screen;
  sg_reason reason;
  const char *code;             /* SG_SCREEN_PAIRING only, else NULL */
  int32_t remaining_s;          /* SG_SCREEN_PAIRING: seconds until the code is dropped; -1: unknown */
  const char *company;          /* SG_SCREEN_CONFIRM only, else NULL */
  const sg_status_body *status; /* SG_SCREEN_STATUS only, else NULL */
  unsigned item_index;          /* which item of a critical headline is shown; always below its item count, 0 when none */
  int flash_on;
  uint32_t alerts;              /* one more with every critical alert, new or grown; for sg_rotation_alerts */
  int has_primary, has_secondary;
  /* SG_SCREEN_STATUS only: the hub views the device holds, in the order the hub service sent them, else NULL and 0.
   * They live in the memory the board gave sg_flow_views. */
  const struct sg_view *hub_views;
  unsigned hub_count;
} sg_flow_view;

typedef struct {
  /* internal: a board reads sg_flow_view, never these */
  sg_enroll enroll;
  sg_status status;
  char confirmed_id[37];
  char fresh_code[SG_CODE_LEN + 1];
  char shown_company[SG_COMPANY_NAME_POINTS * 4 + 1];
  char pressed_company[SG_COMPANY_NAME_POINTS * 4 + 1]; /* the name "correct" was pressed on, while it waits */
  uint8_t (*random_byte)(void *ctx);
  void *random_ctx;
  uint32_t alerts; /* critical alerts so far: new, or with a larger count */
  uint64_t flash_until_s, clock_retry_at, shown_until_s, hub_shown_until_s;
  uint32_t clock_backoff_s;
  unsigned tones;
  sg_job out;
  sg_screen shown;
  sg_reason halt_reason;
  uint8_t hold_resets, status_ready, asking_reset, halted, finished;
  uint8_t want_erase_confirmed, want_store_id, want_erase_code, want_store_confirmed, want_erase_pairing, want_wipe;
  /* Hub views: the board's memory for them (NULL: none are read) and the path in the device's language; whether the
   * memory holds views, when the last answer was taken, when the next request may start, the back-off, whether the
   * wait is the pace of an answer taken (the one wait a new language ends), whether the request out is to be
   * discarded when it comes back, and whether a status allowed service names while the views held were taken or since. */
  struct sg_hubviews *views;
  char views_path[sizeof SG_HUBVIEWS_PATH + 2];
  uint64_t views_taken_at, views_next_at;
  uint32_t views_backoff_s;
  uint8_t views_held, views_paced, views_void, views_named;
  uint8_t covered; /* the board covers the status screen with something of its own (sg_flow_cover) */
  uint8_t anew;    /* the next screen handed out is new to the person, whatever was handed out before */
  uint8_t presenting; /* the screen handed out last is new and not yet on the glass (sg_flow_presented) */
  uint64_t shown_at_ms; /* when the screen handed out last was new on the glass (mono_ms) */
  /* The status screen handed out last, while it was the status screen: whether its level was critical, and its count.
   * And the same as it stood when the reset question was opened: a critical alert beyond it closes the question. */
  uint8_t shown_critical, reset_from_critical;
  uint32_t shown_count, reset_from_count;
  /* What the frame handed out last shows, made shown_* once the board says it is on the glass. */
  uint8_t drawn_critical, drawn_pending;
  uint32_t drawn_count;
} sg_flow;

/*
 * How a board uses the flow:
 * - Every call is made from one thread. A board that sends its requests from a worker hands the result to its
 *   loop, and the loop calls sg_flow_done. The reply and its body must stay valid until sg_flow_done returns; the
 *   flow keeps no pointer to them, and the board wipes its buffers afterwards.
 * - The tick given to sg_flow_done carries the time the job finished, not the time it was handed out: waits and
 *   back-offs are counted from it.
 * - Every job ends, and sg_flow_done is called once for it (a board that restarts on a successful SG_JOB_WIPE_ALL
 *   need not): the flow has no time limit of its own, and a job that never ends stops it. A board bounds what it waits on (a request gives up and is told as failed); what it shows
 *   ages without the flow (sg_flow_shown_until).
 * - After SG_JOB_WIPE_ALL succeeded the board restarts; the flow gives nothing more.
 * - sg_flow_code and sg_flow_device_id do not change while a job is out: a worker may read what it was given.
 * - A step takes one input. A board that can see two between steps hands them over one step each, and a hold
 *   before a tap.
 */
/* `code`, `device_id`, `confirmed_id`: what storage holds, or NULL. `hold_resets`: SG_IN_HOLD asks "reset this
 * device?" (a board that opens a setup network on a hold passes 0 and handles the hold itself). */
void sg_flow_init(sg_flow *f, const char *code, const char *device_id, const char *confirmed_id,
                  uint8_t (*random_byte)(void *ctx), void *random_ctx, int hold_resets);
/* Call often (several times a second), with the input since the last call. Returns at most one job. */
sg_job sg_flow_step(sg_flow *f, const sg_flow_tick *t);
/* The job is finished. A result for a job that is not out is ignored; `r` NULL is a job that failed. */
void sg_flow_done(sg_flow *f, sg_job job, const sg_flow_result *r, const sg_flow_tick *t);
/* Everything a board may draw; the board draws it. Ages what it shows by itself: it never shows a status that is
 * too old, even when sg_flow_step was not called in between. An input is taken as an answer to the screen this
 * call last returned. Pointers are valid until the next call into the flow. */
void sg_flow_view_get(sg_flow *f, const sg_flow_tick *t, sg_flow_view *out);
/* Until when, on the monotonic clock, the screen last returned may stand; 0 when nothing on it ages. For a board
 * whose loop waits inside a job: it takes the screen down at that moment by other means. */
uint64_t sg_flow_shown_until(const sg_flow *f);
/* Asks "reset this device?", as a hold does on a board that passes hold_resets: for a board that has a menu of its
 * own behind the hold. The answer is still the person's, on that screen. Nothing on a device that has stopped. */
void sg_flow_ask_reset(sg_flow *f);
/* The board's setup network took the screen: a reset question that stood before it is over, and an "erase" chosen on
 * it that waits behind a request is not done. Leaving setup goes back to the device's own screen, never to the erase
 * question; only the person asks it again (the setup screen's "Reset", or the board's own way). */
void sg_flow_drop_reset(sg_flow *f);
/* 1 when an input that went down at `down_ms` (0: not known) began on the flow's screen as it stands on the glass:
 * not on a screen before it, nor while that screen is not on the glass yet (spec/device.md 8.1). A board that routes
 * an input past the flow (a hold that opens its own menu or setup) asks this first and drops the input on 0. */
int sg_flow_input_began_on_shown(const sg_flow *f, uint64_t down_ms);
/* The board put the flow's screen back on the glass after something of its own stood in front of it, or after the
 * glass was dark: the next screen handed out is new to the person. From this call on a committing button takes no
 * press, in a step before the next sg_flow_view_get as well, until that screen is presented (sg_flow_presented) and
 * SG_FLOW_COMMIT_GUARD_MS has passed, as for any new question. sg_flow_cover(f, 0) does this too. An "erase", a
 * "correct" or a "pair again" still waiting behind a job is dropped: it must be chosen again. */
void sg_flow_shown_anew(sg_flow *f);
/* The status screen stands again in place of a view, in the very frame being drawn: called after sg_flow_view_get, in
 * the same turn. New from `mono_ms`, and presented with this frame, not with the next as after sg_flow_shown_anew: a
 * press that began on the view answers nothing, and one that begins once the frame is on the glass is taken. */
void sg_flow_status_returned(sg_flow *f, uint64_t mono_ms);
/* The frame of the screen sg_flow_view_get handed out last has reached the glass, at `now_ms` (the clock of mono_ms,
 * read after the frame was sent to the display, not before it was drawn). A board calls it after every frame it
 * presents. The guard of a committing button counts from the moment the new question is on the glass: from a screen
 * being handed out new (a new screen, a new name on the company question, sg_flow_shown_anew, sg_flow_cover(f, 0))
 * until this call, and SG_FLOW_COMMIT_GUARD_MS after it, a committing button takes no press at all. A board that
 * never calls it gets no committing press: the guard fails closed. Nothing when no screen waits to be presented. */
void sg_flow_presented(sg_flow *f, uint64_t now_ms);
/* SG_FLOW_TONE_* bits to play; reading clears them. None while sound is off (sg_flow_sound): a sound held back then is
 * dropped, never made later (spec/device.md 7.8). */
unsigned sg_flow_take_tones(sg_flow *f);
/* The settings in force at `now_s` (spec/device.md 7.8): those of the status the device holds, read within its 60
 * seconds, of a confirmed company; the defaults (all zero) otherwise: before confirmation, once the status is too old,
 * after a refusal, a newer version, "pair again", a reset or a restart. */
sg_device_settings sg_flow_settings(const sg_flow *f, uint64_t now_s);
/* The loudness of every sound the board makes at `now_s`: SG_LOUDNESS_OFF while sound is off (`quiet`, or `sound` off),
 * else the level of the settings in force (SG_LOUDNESS_NORMAL: the board's own sound). */
sg_loudness sg_flow_sound(const sg_flow *f, uint64_t now_s);
const char *sg_flow_code(const sg_flow *f);
const char *sg_flow_device_id(const sg_flow *f);
/*
 * Hub views (spec/device.md, "Views from the hub service"). A board that reads them gives the flow the memory to
 * hold them in and the device's language, "tr" or "en"; until it does, SG_JOB_VIEWS is never handed out. The memory
 * is the board's: sizeof (sg_hubviews), about 5.4 KB, in static storage that outlives the flow, never on a stack. It
 * is written by the flow only: the flow parses an answer straight into it, wipes it (zeroes, never frees) when the
 * views are dropped, and says through sg_flow_view when it may be drawn. Call again when the language changes: the
 * views held are dropped, a request that is out is discarded when it comes back, and the pace of the last answer,
 * which was for the old path, is over (a back-off and the wait after a newer version run on). NULL, or a language
 * that is neither: no views are read, and what was held is dropped. 0, or -1 for a language that is neither.
 *
 * Threads and lifetimes: every sg_flow_* call is made from one thread; a worker that sends the request only fills
 * its own buffers. The reply and its body handed to sg_flow_done need only live during that call: the flow keeps no
 * pointer to them. The hub views a board gets from sg_flow_view_get are valid until its next call into the flow; a
 * later call may wipe them.
 *
 * SG_JOB_VIEWS is the last in line: it is handed out only while the status screen stands (of a confirmed company,
 * with a status read within its time), when no stored write and no status read is due, the next status read is at
 * least SG_HUBVIEWS_GAP_S away and the views' own wait is over: the pace of the last answer taken, a back-off, or the
 * five minutes after a newer version. The conditions ending never shortens that wait; a new language (above) is the
 * one event that ends the pace. A status read that falls due while it is out waits
 * for it: the board keeps the exchange within SG_HUBVIEWS_TIMEOUT_S. No answer to it changes the status, its pace, its
 * back-off or its 401 count.
 */
int sg_flow_views(sg_flow *f, struct sg_hubviews *store, const char *lang);
/* SG_HUBVIEWS_PATH and the language: read it when SG_JOB_VIEWS is handed out. "" when no views are read. */
const char *sg_flow_views_path(const sg_flow *f);
/*
 * The board covers the status screen with something the flow cannot see (its setup network, a menu of its own): 1
 * when that starts, 0 when it ends. It is the reset question's rule, from one place: while covered no request
 * starts, the answer to a request that is out is discarded whole, and the views held are kept but not handed out
 * (their hold time runs on and drops them by itself). No wait is shortened by it: uncovered, a request starts at once
 * only if no pace, back-off or newer-version wait is running, and otherwise when it ends.
 * The status is read and judged exactly as before, covered or not; whether the flow is stepped meanwhile is the
 * board's. Covering ends a reset question that stood, and an erase chosen on it that waits (sg_flow_drop_reset):
 * uncovered, the device's own screen comes back, never "erase" (spec/device.md 8.2). It drops a "correct" and a "pair
 * again" that wait behind a request the same way: they are not done after the cover, a storage job already handed
 * out is. Uncovering makes the next
 * screen handed out new to the person (sg_flow_shown_anew).
 */
void sg_flow_cover(sg_flow *f, int covered);
/* Until when, on the monotonic clock, a hub view of those the last sg_flow_view_get handed out may stand: the earlier
 * of the status's own time (sg_flow_shown_until) and the hold end of the views; 0 when none were handed out. A board
 * that shows a hub view uses this, not sg_flow_shown_until, which is the status's own time: one whose loop waits
 * inside a job takes the hub view down at this moment. */
uint64_t sg_flow_hub_shown_until(const sg_flow *f);

/* ---- the screen going dark (spec/device.md 8.5) ---- */

/* In the quiet time a calm screen darkens this long after the last input. */
#define SG_DARK_QUIET_MS 30000u

/* What the rule is judged on; all times on one clock that only runs forward, in milliseconds. */
typedef struct {
  int calm;               /* the screen is calm (8.5): the status screen, a fresh calm status, nothing in front of it */
  int quiet;              /* the settings' `quiet` */
  uint32_t screen_off_s;  /* the settings' `screenOff`; 0: never, not "at once" */
  int had_input;          /* an input since the device started; 0: none, and last_input_ms is not read */
  uint64_t last_input_ms; /* when the last input began; the one that lit a dark screen counts */
  uint64_t calm_since_ms; /* when the screen last became calm; a new calm answer does not move it */
  uint64_t now_ms;
} sg_dark_facts;

/* 1 when the screen is dark (spec/device.md 8.5): calm, and either quiet and more than SG_DARK_QUIET_MS since the last
 * input (or no input since the start), or not quiet, screen_off_s not 0, and more than screen_off_s seconds since the
 * later of the last input and calm_since_ms. Strictly more: at exactly the limit the screen is still lit. A time
 * after now_ms (a clock that went back) counts as no time passed. Pure: the settings can change between two calls
 * and no count starts again. */
int sg_dark_due(const sg_dark_facts *f);

/* The same rule with the bookkeeping a board would otherwise keep: when the screen became calm, and the last input.
 * calm_since moves only when the screen goes from not calm to calm, so views turning, a new calm answer or a change
 * of settings start no count again. */
typedef struct {
  uint8_t calm, had_input;
  uint64_t calm_since_ms, last_input_ms;
} sg_dark;
void sg_dark_init(sg_dark *d);
/* An input that began at `began_ms`: any touch, key or press the board reads, the one that lights a dark screen
 * included. An earlier time than one already given does not move the last input back. */
void sg_dark_input(sg_dark *d, uint64_t began_ms);
/* Judged again: whether the screen is dark now, for `calm` and the settings in force (sg_flow_settings). */
int sg_dark_step(sg_dark *d, int calm, const sg_device_settings *settings, uint64_t now_ms);

/* ---- views: what stands on the status screen (spec/device.md, "Views") ---- */

/* Code points; a code point is at most four bytes. */
#define SG_VIEW_ID_MAX 24
#define SG_VIEW_STATUS_ID "status"
#define SG_VIEW_EYEBROW_POINTS 32
#define SG_VIEW_LINE_POINTS 48 /* the emphasis marks not counted */
#define SG_VIEW_MORE_POINTS 96
#define SG_VIEW_FIGURES_MAX 3
#define SG_VIEW_FIGURE_VALUE_POINTS 8
#define SG_VIEW_FIGURE_LABEL_POINTS 12
#define SG_VIEW_BODIES_MAX 6
#define SG_VIEW_BODY_NAME_POINTS 16
#define SG_VIEW_BODY_SIZE_MAX 3
#define SG_VIEW_NODES_MIN 2
#define SG_VIEW_NODES_MAX 7
#define SG_VIEW_NODE_NAME_POINTS 12
#define SG_VIEW_NODE_COUNT_MAX 999
#define SG_VIEW_STEPS_MAX 9
/* A fill from this much on draws the filled part of a service view's shape in the attention, then the problem
 * colour, unless the view is calm (spec/device.md, "Colour"). */
#define SG_VIEW_FILL_ATTENTION 75u
#define SG_VIEW_FILL_CRITICAL 90u

/* Where a view's data comes from. The status view is the service's; every card is local. */
typedef enum { SG_VIEW_SERVICE, SG_VIEW_LOCAL } sg_view_source;
/* The colour a view, or a part of it, is drawn in. NONE: no level is known (grey). LOCAL: the owner's blue, which is
 * no level. A service view has NONE, CALM, ATTENTION or CRITICAL; a local view has LOCAL and nothing else. */
typedef enum { SG_TONE_NONE, SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL, SG_TONE_LOCAL } sg_tone;
/* The closed list of shapes. A sphere is the status view's and no card's. */
typedef enum {
  SG_SHAPE_SPHERE,
  SG_SHAPE_BODIES,
  SG_SHAPE_STREAM,
  SG_SHAPE_RING,
  SG_SHAPE_CONSTELLATION,
  SG_SHAPE_HORIZON,
  SG_SHAPE_ROW
} sg_shape_kind;

typedef struct {
  char name[SG_VIEW_BODY_NAME_POINTS * 4 + 1];
  uint8_t fill; /* 0..100, the used part */
  uint8_t size; /* 1..3, 1 the smallest */
} sg_shape_body;

typedef struct {
  char name[SG_VIEW_NODE_NAME_POINTS * 4 + 1];
  uint16_t count; /* 0..999 */
  sg_tone tone;   /* a service view: CALM, ATTENTION or CRITICAL; a local view: NONE */
} sg_shape_node;

/* A shape and its numbers. Only the members of its kind mean anything; the others are zero. */
typedef struct {
  sg_shape_kind kind;
  uint8_t count;      /* bodies: 1..6; constellation: nodes, 2..7; row: steps, 1..9; otherwise 0 */
  uint8_t fill, peak; /* stream: both; ring: fill; 0..100 */
  sg_shape_body bodies[SG_VIEW_BODIES_MAX];
  sg_shape_node nodes[SG_VIEW_NODES_MAX];
  uint8_t steps[SG_VIEW_STEPS_MAX]; /* 1: ok, 0: not */
} sg_shape;

typedef struct {
  char value[SG_VIEW_FIGURE_VALUE_POINTS * 4 + 1];
  char label[SG_VIEW_FIGURE_LABEL_POINTS * 4 + 1];
} sg_figure;

/* A view, laid out the same whichever it is. Texts are valid UTF-8 with no control character. */
typedef struct sg_view {
  char id[SG_VIEW_ID_MAX + 1];
  sg_view_source source;
  char eyebrow[SG_VIEW_EYEBROW_POINTS * 4 + 1];
  /* The line as it is drawn: without the emphasis marks. */
  char line[SG_VIEW_LINE_POINTS * 4 + 1];
  /* The emphasised part of `line`, in code points of `line` as it is drawn (not bytes): it starts at code point
   * `mark_start` and is `mark_len` code points long. `mark_len` 0: nothing is emphasised, and `mark_start` is 0. */
  uint8_t mark_start, mark_len;
  char more[SG_VIEW_MORE_POINTS * 4 + 1]; /* empty: none */
  sg_figure figures[SG_VIEW_FIGURES_MAX];
  uint8_t figure_count;
  sg_shape shape;
  sg_tone tone;
} sg_view;

/*
 * Reads a card body of either format into the local view it is drawn as (spec/device.md, "A card" and "Cards as
 * views"), under `id`. Strict, as sg_card_parse is; an id that is not a card's (sg_card_id_ok) is refused. 0, or -1
 * with `out` all zero.
 */
int sg_view_from_card(const char *body, size_t len, const char *id, sg_view *out);
/* 1 when every part of `v` is in its range, as a view must be to take its turn: one that did not come through
 * sg_view_from_card is checked all the same. */
int sg_view_ok(const sg_view *v);
/* The colour of the filled part of `v`'s shape at `fill`: in a local view always LOCAL, whatever the fill; in a calm
 * service view always CALM; in any other service view the problem colour from SG_VIEW_FILL_CRITICAL, the attention
 * colour from SG_VIEW_FILL_ATTENTION, and the view's own tone below. NONE for no view. */
sg_tone sg_view_fill_tone(const sg_view *v, unsigned fill);

/* ---- hub views: views of the company's services, made by the hub service (spec/device.md, "Views from the hub
 * service") ---- */

/* The longest body, by contract. A longer one is not parsed. The path is SG_HUBVIEWS_PATH. */
#define SG_HUBVIEWS_BODY_MAX 4096
#define SG_HUBVIEWS_MAX 3
/* Every hub view's id starts so, and no card's may. */
#define SG_HUBVIEW_ID_PREFIX "hub-"
/* The pace the device keeps, whatever nextPollSeconds says. */
#define SG_HUBVIEWS_POLL_MIN_S 30u
#define SG_HUBVIEWS_POLL_MAX_S 300u
/* The whole exchange: connecting, the secure channel and the answer. */
#define SG_HUBVIEWS_TIMEOUT_S 5u
/* A views request starts only when the next status read is at least this far away. */
#define SG_HUBVIEWS_GAP_S 6u
/* Held views are dropped 2 * pace + this after the last answer that was taken, whatever happened since. */
#define SG_HUBVIEWS_HOLD_EXTRA_S 30u
#define SG_HUBVIEWS_BACKOFF_MIN_S 60u
#define SG_HUBVIEWS_BACKOFF_MAX_S 600u
/* How often a device asks again after an answer of a newer version. */
#define SG_HUBVIEWS_NEWER_POLL_S 300u

/* The hub views a device holds: service views, each with its tone, in the order they were sent. */
typedef struct sg_hubviews {
  sg_view view[SG_HUBVIEWS_MAX]; /* those past `n` are all zero */
  unsigned n;
  char revision[17];    /* compared for equality only */
  unsigned next_poll_s; /* within SG_HUBVIEWS_POLL_MIN_S..SG_HUBVIEWS_POLL_MAX_S */
} sg_hubviews;

typedef enum {
  SG_HUBVIEWS_OK,    /* a version 1 body: its views are held, those that are not views left out */
  SG_HUBVIEWS_NEWER, /* well-formed, of a version this software does not know */
  SG_HUBVIEWS_BAD    /* not a body of this contract */
} sg_hubviews_result;

/* "hub-" and then 1 to 20 characters of a-z, 0-9 and '-'. */
int sg_hubview_id_ok(const char *id);
/*
 * Reads a views body. BAD, the body refused whole: more than SG_HUBVIEWS_BODY_MAX bytes, not UTF-8, not well-formed
 * JSON, nested too deep, `v` missing or twice, a field of the top level missing, twice or out of its form, more
 * than three elements in `views`, or two elements with the same id. NEWER: any `v` but the integer 1. A view out of
 * its bounds, with a sphere, an id without the prefix, a tone outside the three or a text with an escape but \" and
 * \\, and an element that is not an object, are left out and the others kept; a field this version does not know
 * is skipped wherever it is. On anything but OK, `*out` is left exactly as it was. No memory is allocated and
 * nothing past `len` is read.
 */
sg_hubviews_result sg_hubviews_parse(const char *body, size_t len, sg_hubviews *out);

/* ---- shapes: where a cloud of particles stands for a view (spec/device.md, "Shapes") ---- */

/*
 * The unit space a shape is drawn in: x across, y down (as pixels run), z towards the back. Every point and label is
 * within these bounds; how the space maps to pixels is the board's.
 */
#define SG_SHAPE_X_MAX 1.8f
#define SG_SHAPE_Y_MAX 1.1f
#define SG_SHAPE_Z_MAX 1.1f
/* Every movement of a shape repeats within this many seconds, so a board that runs for months draws the same shape. */
#define SG_SHAPE_PERIOD_S 60
#define SG_SHAPE_LABELS_MAX 7

/* Where particle i of n wants to be. A board eases each particle towards its point, so a new view morphs. */
typedef struct {
  float x, y, z;
  float size;   /* relative: 1 an ordinary particle, from 0.5 to 2.5 */
  sg_tone tone; /* never ATTENTION or CRITICAL in a local view */
  uint8_t lit;  /* 1: the bright part (a fill, a step that is ok); 0: the dim part */
} sg_point;

/* A name drawn beside a shape: a body's or a node's. */
typedef struct {
  float x, y, z; /* where the name is centred; the value goes under it */
  /* Where the body or node itself stands, in the same unit space as x and y, and how far its own particles reach from
   * there: the half-extent, the larger of the two across and down. A board that puts the name elsewhere keeps it off
   * the shape with these. */
  float cx, cy, reach;
  char name[SG_VIEW_BODY_NAME_POINTS * 4 + 1];
  uint16_t value; /* a body's fill or a node's count */
  uint8_t fill;   /* 1: `value` is a fill, a percentage; 0: a count */
} sg_shape_label;

/*
 * Particle `i` of `n` of `v`'s shape at `t` seconds. Pure: the same input gives the same point. A lit part takes
 * sg_view_fill_tone at its fill, a dim part sg_view_fill_tone at 0. A body's particles stand around it and its label
 * straight above it; the ring is lit clockwise from the top. No view or no particle: a dim point at the centre in NONE.
 */
void sg_shape_point(const sg_view *v, unsigned i, unsigned n, float t, sg_point *out);
/* The names of `v`'s bodies or nodes at `t`, in their order, written into `out`; their number, 0 for any other shape.
 * Never more than the view holds. */
unsigned sg_shape_labels(const sg_view *v, float t, sg_shape_label out[SG_SHAPE_LABELS_MAX]);

/* ---- the face: a small board's two eyes (spec/device.md, "The face") ---- */

#define SG_FACE_W 16
#define SG_FACE_H 12
/* The face's movements repeat within this many seconds: a blink every 4.6 seconds, a slow look, a tremble. */
#define SG_FACE_PERIOD_S 92

typedef struct {
  /* Eye 0 is the left one on the screen. Dot x (0 the leftmost) of row y (0 the top) is lit when bit x of
   * rows[eye][y] is set. */
  uint16_t rows[2][SG_FACE_H];
  sg_tone tone; /* NONE: grey */
  /* Where both eyes stand off their place, in thousandths of an eye's width (dx) and height (dy): a slow look from
   * side to side, and a tremble. */
  int16_t dx, dy;
} sg_face;

/*
 * The face at `t` seconds. `reachable` 0: the status is stale, its level unknown, or the hub cannot be read. The
 * expression follows from `source` and `tone` only: a service view CALM is half-lidded, blinks and looks about;
 * ATTENTION has its lids slanted inward; CRITICAL the same, trembling; NONE, or not reachable, nearly closed in NONE.
 * A local view is round and open in LOCAL, whatever `tone` and `reachable` say.
 */
void sg_face_dots(sg_view_source source, sg_tone tone, int reachable, float t, sg_face *out);

/* ---- cards: small things of the device's owner shown beside the status (spec/device.md, "Cards") ---- */

/* The longest body of a card. A longer one is not parsed. */
#define SG_CARD_BODY_MAX 1024
#define SG_CARD_ID_MAX SG_VIEW_ID_MAX
/* The first format's bounds, in code points. */
#define SG_CARD_TITLE_POINTS 32
#define SG_CARD_VALUE_POINTS 24
#define SG_CARD_NOTE_POINTS 48
#define SG_CARD_TTL_MIN_S 60u
#define SG_CARD_TTL_MAX_S 86400u
#define SG_CARDS_MAX 8
/* The status stands this long, then one card this long, then the status again. */
#define SG_CARDS_STATUS_MS 20000u
#define SG_CARDS_CARD_MS 8000u

/* A card is kept as the view it is drawn as. `title`, `value`, `note` and `bar` say the same in the first format's
 * names, for the screens that draw a card that way: a card of either format fills them. */
typedef struct {
  char id[SG_CARD_ID_MAX + 1];
  sg_view view; /* its id is the card's once it is in a table */
  char title[SG_VIEW_EYEBROW_POINTS * 4 + 1]; /* the eyebrow */
  char value[SG_VIEW_LINE_POINTS * 4 + 1];    /* the line as drawn */
  char note[SG_VIEW_MORE_POINTS * 4 + 1];     /* `more`; empty: none */
  int16_t bar;                                /* a ring's fill, 0..100, or -1: any other shape */
  uint32_t ttl_s;
  uint64_t expires_s; /* set by sg_cards_set, on its clock */
} sg_card;

/* 1 to SG_CARD_ID_MAX characters of a-z, 0-9 and '-'; not "status", which is the status view's, and not starting
 * with SG_HUBVIEW_ID_PREFIX, which is the hub service's. */
int sg_card_id_ok(const char *id);
/*
 * Reads a card body in either format. The first: {"title":..,"value":..,"note":..,"bar":..,"ttl_s":..}. The second:
 * {"eyebrow":..,"line":..,"more":..,"figures":[..],"shape":{..},"ttl_s":..}. Strict: fields of both formats or of
 * neither, a field twice, a field of no format, "tone" or "source" at any depth, or anything out of its range, and
 * the body is refused whole. Texts are valid UTF-8 without control characters; only \" and \\ are unescaped. 0, or
 * -1 with `out` all zero. `id`, the view's id and `expires_s` are not set here.
 */
int sg_card_parse(const char *body, size_t len, sg_card *out);

typedef struct {
  sg_card cards[SG_CARDS_MAX];
  uint8_t count;
  /* internal */
  uint8_t showing, counting;
  uint64_t since_ms;
  char shown_id[SG_CARD_ID_MAX + 1]; /* the card on the screen, or the one that last was: turns go by id */
} sg_cards;

typedef enum { SG_CARDS_OK, SG_CARDS_FULL, SG_CARDS_BAD } sg_cards_result;

void sg_cards_init(sg_cards *t);
/* Puts a parsed card under `id`, in place of one with the same id. A card whose first-format names do not say what
 * its view says is refused (SG_CARDS_BAD). It lives until now_s + ttl_s. Cards that have
 * had their time are forgotten first, so a table is full only of cards that are alive. */
sg_cards_result sg_cards_set(sg_cards *t, const char *id, const sg_card *card, uint64_t now_s);
/* The same for a card handed on by someone who has held it for a while: it lives for `left_s` more seconds, at
 * least 1 and at most its own ttl_s. */
sg_cards_result sg_cards_set_left(sg_cards *t, const char *id, const sg_card *card, uint64_t now_s, uint32_t left_s);
/* 1 when there was such a card. */
int sg_cards_clear(sg_cards *t, const char *id);
void sg_cards_expire(sg_cards *t, uint64_t now_s);
/*
 * Which card stands on the screen now, or NULL: the status does. `may_show`: the screen is the status screen, of a
 * confirmed company, read within its time, and calm; asked on every frame, and the moment it is 0 there is no card.
 * `input`: the person did something since the last call; it brings the status back and is nothing else.
 * `now_s` is the clock cards expire on, `mono_ms` the one the turns are counted on.
 */
const sg_card *sg_cards_showing(sg_cards *t, uint64_t now_s, uint64_t mono_ms, int may_show, int input);

/* ---- rotation: which view is on the status screen (spec/device.md, "Rotation") ---- */

#define SG_ROTATION_IDS_MAX 12
#define SG_ROTATION_LINE_MAX 512 /* bytes; a longer line is refused */
#define SG_ROTATION_SECONDS_MIN 5
#define SG_ROTATION_SECONDS_MAX 60
#define SG_ROTATION_SECONDS_DEFAULT 9
/* Under a critical level: how long a view a person turned to stands before the status comes back. */
#define SG_ROTATION_CRITICAL_BACK_S 15

/*
 * The views that can be drawn now: an array of `count` local view ids, in any order, the caller's. An entry that is
 * NULL, that is not a card's id (sg_card_id_ok, so never "status" and never a hub view's), or that is there twice is
 * passed over. The status view is always live and is not listed. `hub_ids`: the `hub_count` hub views held, in the
 * order the hub service sent them (sg_flow_view's hub_views), which is the order they take their turns in; an entry
 * that is NULL, not a hub view's id (sg_hubview_id_ok) or there twice is passed over. NULL and 0: none. Read during
 * the call only.
 */
typedef struct {
  const char *const *ids;
  size_t count;
  const char *const *hub_ids;
  size_t hub_count;
} sg_rotation_live;

typedef struct {
  /* The rotation as set: `count` ids in order, the status among them; 0 when no rotation is set. */
  char ids[SG_ROTATION_IDS_MAX][SG_VIEW_ID_MAX + 1];
  uint8_t count;
  uint8_t seconds; /* how long each view stands, the status's included */
  /* internal */
  uint8_t mode, interlude;
  char at[SG_VIEW_ID_MAX + 1]; /* the view on the screen, or the view the status stands after */
  uint64_t since_ms;
  unsigned index, total;
  uint32_t alerts; /* as last told by sg_rotation_alerts */
  uint8_t hub_place; /* where the hub view in `at` last stood among the hub views: the turn goes on from there if it goes */
} sg_rotation;

/* No rotation set: the status, the hub views in their order, then every live local view in the byte order of the ids,
 * 9 seconds each. */
void sg_rotation_init(sg_rotation *r);
/*
 * Reads a rotation line: ids separated by spaces or tabs, each 1 to SG_VIEW_ID_MAX characters of a-z, 0-9 and '-'.
 * An id may carry ":seconds", 5 to 60 in one or two digits. The rotation has one time for every view (the spec's
 * rule): a line that names two different times is refused, and one time named on any id is the time of all.
 * `status` is always in the rotation, first when the line does not name it; an id named twice counts at its first
 * place; at most SG_ROTATION_IDS_MAX ids with the status, and at most SG_ROTATION_LINE_MAX bytes. A line orders local
 * views only: one that names an id starting with SG_HUBVIEW_ID_PREFIX is refused.
 * 0, or -1 with `out` as sg_rotation_init leaves it: a malformed line is refused whole and is no line.
 * Either way the turn starts again from the status.
 */
int sg_rotation_parse(const char *line, sg_rotation *out);
/*
 * The id of the view to draw now: SG_VIEW_STATUS_ID or one of `live`'s, as a string held in `r`. Asked on every
 * frame. The turn is the status, the hub views right after it in their order (wherever the line puts the status),
 * then the local views. Hub views are shown whether or not a line is set. Views turn by themselves only while the level is calm or
 * decision_pending, and by hand under critical too, `fresh` is 1 (the status was read within its time) and a hub view
 * or a local view of the rotation is live; otherwise the status is returned in this very call and nothing turns. Under decision_pending the
 * status is every second view. A hub or local view that stops being live on the screen gives way to the status at
 * once, for its whole time. Under a critical level nothing turns by itself: the status stands, an `input` shows the
 * next or previous view (the order of a calm turn), and SG_ROTATION_CRITICAL_BACK_S after the last input the status is
 * back. `input`: 1 the next view, -1 the previous one, wrapping; the
 * view chosen stands for its whole time; anything else, and any input while nothing turns or in the call in which
 * the turn starts, is no input. `mono_ms` is a clock that only runs forward. `live` may be NULL: nothing is live.
 */
const char *sg_rotation_showing(sg_rotation *r, sg_level level, int fresh, uint64_t mono_ms, int input, const sg_rotation_live *live);
/*
 * How many critical alerts there have been (sg_flow_view.alerts), told before sg_rotation_showing on every frame. One
 * more than at the last call brings the status back in the next sg_rotation_showing call, which takes no input: a new
 * alert is seen whatever a person had turned to.
 */
void sg_rotation_alerts(sg_rotation *r, uint32_t alerts);
/*
 * How far the view of the last sg_rotation_showing call is through its time, in thousandths (0 to 1000), and its
 * place in the turn: `*index` of `*count`. Under decision_pending the count holds every showing of the status. When
 * nothing turns, and on the status under a critical level, 0 with `*index` and `*count` 0: there is no bar to draw.
 */
unsigned sg_rotation_progress(const sg_rotation *r, uint64_t mono_ms, unsigned *index, unsigned *count);

/* ---- cards over a network (spec/device.md, "Cards over a network") ---- */

/* HMAC-SHA256 of a short message. 0, or -1 with `out` all zero when the message is longer than it takes: a message
 * is never signed short. */
#define SG_HMAC_MESSAGE_MAX 512
int sg_hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *message, size_t message_len, uint8_t out[32]);

/* A sender's secret: 128 random bits, short enough to be typed once from the device's screen (32 hex digits). */
#define SG_CARDNET_SECRET_LEN 16
#define SG_CARDNET_SENDER_LEN 8
/* The longest request head that is read. A longer one is not a request. */
#define SG_CARDNET_HEAD_MAX 2048
/* How far a request's time may be from the device's, either way. */
#define SG_CARDNET_WINDOW_MS 300000u

/* SG_CARDNET_SENDER_LEN characters of a-z and 0-9. */
int sg_cardnet_sender_ok(const char *sender);
/*
 * The signature of a request, as 64 lower-case hex digits:
 *   HMAC-SHA256(secret, "sg-card/v1\n" METHOD " " path "\n" timestamp "\n" sha256hex(body))
 * `timestamp` is Unix time in milliseconds, in digits. 0, or -1 when a part is malformed.
 */
int sg_cardnet_sign(const uint8_t secret[SG_CARDNET_SECRET_LEN], const char *method, const char *path, const char *timestamp,
                    const uint8_t *body, size_t body_len, char signature[65]);

typedef enum { SG_REQ_MORE, SG_REQ_OK, SG_REQ_BAD } sg_req_state;

typedef struct {
  int is_delete;
  char id[SG_CARD_ID_MAX + 1];
  char sender[SG_CARDNET_SENDER_LEN + 1];
  char timestamp[14]; /* up to 13 digits */
  char signature[65];
  size_t head_len; /* the head, its empty line included: the body starts here */
  size_t body_len; /* 1 to SG_CARD_BODY_MAX for a PUT, 0 for a DELETE */
} sg_card_request;

/*
 * Reads the head of a request: "PUT /cards/<id> HTTP/1.1" or "DELETE /cards/<id> HTTP/1.1", then header lines, each
 * ended by CR LF, then an empty line. Strict: no other verb, no query, the three X-SG-* headers once each and of
 * their exact shape, a Content-Length that says 1 to SG_CARD_BODY_MAX for a PUT and nothing but 0 for a DELETE, no
 * Transfer-Encoding, no folded line. Other headers are skipped.
 * SG_REQ_MORE: the head has not ended yet and still may. SG_REQ_BAD: this is not a request; `out` is all zero.
 */
sg_req_state sg_cardnet_parse_head(const char *buf, size_t len, sg_card_request *out);
/*
 * 0 when the request was signed with `secret` over exactly `body` (request->body_len bytes), its time is within
 * SG_CARDNET_WINDOW_MS of `now_ms`, and later than `*last_ms`; then `*last_ms` becomes its time. Anything else is
 * -1 and changes nothing. The signature is compared in constant time.
 */
int sg_cardnet_verify(const sg_card_request *request, const uint8_t secret[SG_CARDNET_SECRET_LEN], const uint8_t *body,
                      uint64_t now_ms, uint64_t *last_ms);

#ifdef __cplusplus
}
#endif
#endif
