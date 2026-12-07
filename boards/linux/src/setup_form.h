/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The setup network's one page and one form (spec/device.md section 5), and the lines the setup service and the
 * display say to each other. Nothing here touches a socket, a file or the network: it is all text in, text out,
 * so that it is tested without a device.
 */
#ifndef SG_SETUP_FORM_H
#define SG_SETUP_FORM_H
#include <stddef.h>

#define SG_SETUP_HEAD_MAX 2048
#define SG_SETUP_BODY_MAX 1024
#define SG_SETUP_TOKEN_LEN 32 /* hex digits */
#define SG_SETUP_SSID_MAX 32
#define SG_SETUP_PASS_MAX 64 /* 8 to 63 for a passphrase; 64 only as a raw key in hexadecimal */
#define SG_SETUP_AP_PASS_LEN 12
#define SG_SETUP_WINDOW_S (15 * 60)
#define SG_SETUP_NETWORKS 12
/* How long the setup service may take to open its network, at most, step by step: NetworkManager names its radio
 * (10 s), the networks nearby are looked for (15 s), the access point's unit is started (30 s) and says its rules
 * stand and the network is up (20 s). The display waits this long and a little more for "open" before it gives up:
 * an opening that is slow and succeeds is not told it failed. (An opening that first has to stop a unit an earlier
 * opening left up may take longer; it ends in "unavailable" either way.) */
#define SG_SETUP_FIND_S 10u
#define SG_SETUP_SCAN_S 15u
#define SG_SETUP_UNIT_S 30u
#define SG_SETUP_UP_S 20u
#define SG_SETUP_OPEN_MAX_S (SG_SETUP_FIND_S + SG_SETUP_SCAN_S + SG_SETUP_UNIT_S + SG_SETUP_UP_S)

/* ---- a request ---- */

typedef enum {
  SG_SETUP_REQ_MORE,     /* not whole yet */
  SG_SETUP_REQ_BAD,      /* not a request this page takes: answered 400 and closed */
  SG_SETUP_REQ_PAGE,     /* GET / on the setup network's own address */
  SG_SETUP_REQ_ELSEWHERE,/* a GET for any other name or path: sent to the page (a phone looking for the internet) */
  SG_SETUP_REQ_SAVE      /* POST /save, from this page; `body_len` bytes follow the head */
} sg_setup_req;

/* Reads the head of a request. `own` is the setup network's own address as a host name ("10.97.83.1").
 * `head_len` and `body_len` are set for SG_SETUP_REQ_SAVE (and head_len for the two GETs). */
sg_setup_req sg_setup_parse_head(const char *buf, size_t len, const char *own, size_t *head_len, size_t *body_len);

typedef struct {
  char ssid[SG_SETUP_SSID_MAX + 1];
  char pass[SG_SETUP_PASS_MAX + 1]; /* empty: an open network */
} sg_setup_entry;

/* Reads a submitted form. 0, or -1 when the token is not this session's, a field is malformed, the name is not 1
 * to 32 bytes without control characters, or the password is neither absent, nor 8 to 63 printable characters,
 * nor 64 hexadecimal digits (a raw WPA2 key, passed on as typed).
 * A password that cannot be read is never taken for "no password". `out` is wiped on failure. */
int sg_setup_parse_save(const char *body, size_t len, const char *token, sg_setup_entry *out);

/* ---- the answers; each returns the length written, 0 when it does not fit ---- */

/* The page. `failed`: the last network could not be joined. `networks`: names seen nearby, offered as suggestions. */
size_t sg_setup_page(char *out, size_t cap, const char *token, int failed, const char *const *networks, int count);
/* After a form was taken: "saved, the device is trying the network". */
size_t sg_setup_saved(char *out, size_t cap);
/* To the page, for a phone that asked for something else. */
size_t sg_setup_redirect(char *out, size_t cap, const char *own);
size_t sg_setup_refusal(char *out, size_t cap);

/* ---- what the setup service tells the display, one line each ---- */

typedef enum {
  SG_SETUP_CLOSED,
  SG_SETUP_WANTED,      /* the service would open by itself (no saved network, no cable); the display decides when */
  SG_SETUP_OPEN,        /* name, password and seconds left are set; `failed`: the last network could not be joined */
  SG_SETUP_TRYING,      /* a form was taken; the network it named is being joined */
  SG_SETUP_JOINED,
  SG_SETUP_UNAVAILABLE  /* the system could not open a network */
} sg_setup_phase;

typedef struct {
  sg_setup_phase phase;
  char name[SG_SETUP_SSID_MAX + 1];
  char password[SG_SETUP_AP_PASS_LEN + 1];
  unsigned left_s;
  int failed;
  char joined[SG_SETUP_SSID_MAX + 1]; /* SG_SETUP_JOINED: the name of the network that was joined */
} sg_setup_state;

/* "closed" | "want" | "open <name> <password> <seconds> <0|1>" | "trying" | "joined <name in hex>" | "unavailable".
 * 0, or -1 for anything else; then `out` says closed. */
int sg_setup_state_parse(const char *line, sg_setup_state *out);
/* The same line, written. Returns its length without the newline it ends with; 0 when it does not fit. */
size_t sg_setup_state_line(char *out, size_t cap, const sg_setup_state *state);
#endif
