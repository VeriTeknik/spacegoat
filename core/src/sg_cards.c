/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Cards (spec/device.md, "Cards"): a few small things of the device's owner that take turns with the status on the
 * screen. A card is of one fixed shape, lives for a time it names, and is never on the screen unless the status is
 * calm, fresh and of a confirmed company. Pure: the clocks come from the caller.
 */
#include <string.h>

#include "sg/core.h"
#include "sg_json.h"

int sg_card_id_ok(const char *id) {
  size_t i;
  if (!id || !id[0]) return 0;
  for (i = 0; id[i]; i++) {
    if (i >= SG_CARD_ID_MAX) return 0;
    if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9') || id[i] == '-')) return 0;
  }
  return 1;
}

enum { F_TITLE = 1, F_VALUE = 2, F_NOTE = 4, F_BAR = 8, F_TTL = 16 };

static int read_card(const char *body, size_t len, sg_card *out) {
  cursor c;
  unsigned seen = 0;
  int more;
  if (!body || len > SG_CARD_BODY_MAX || !is_utf8(body, len)) return 0;
  c.p = body;
  c.end = body + len;
  out->bar = -1;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    unsigned field;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "title")) field = F_TITLE;
    else if (is_word(key, key_len, "value")) field = F_VALUE;
    else if (is_word(key, key_len, "note")) field = F_NOTE;
    else if (is_word(key, key_len, "bar")) field = F_BAR;
    else if (is_word(key, key_len, "ttl_s")) field = F_TTL;
    else return 0; /* a card says nothing this software does not show */
    if (seen & field) return 0;
    seen |= field;
    switch (field) {
      case F_TITLE:
        if (!read_text(&c, out->title, sizeof out->title, SG_CARD_TITLE_POINTS)) return 0;
        break;
      case F_VALUE:
        if (!read_text(&c, out->value, sizeof out->value, SG_CARD_VALUE_POINTS)) return 0;
        break;
      case F_NOTE:
        /* A note may be empty; the other texts may not. */
        if (take(&c, "\"\"")) out->note[0] = 0;
        else if (!read_text(&c, out->note, sizeof out->note, SG_CARD_NOTE_POINTS)) return 0;
        break;
      case F_BAR: {
        uint32_t bar;
        if (take(&c, "null")) break;
        if (!read_uint(&c, &bar) || bar > 100u) return 0;
        out->bar = (int16_t)bar;
        break;
      }
      default: {
        uint32_t ttl;
        if (!read_uint(&c, &ttl) || ttl < SG_CARD_TTL_MIN_S || ttl > SG_CARD_TTL_MAX_S) return 0;
        out->ttl_s = ttl;
        break;
      }
    }
    more = object_next(&c);
  }
  if (more != 0 || !at_end(&c)) return 0;
  return (seen & (F_TITLE | F_VALUE | F_TTL)) == (F_TITLE | F_VALUE | F_TTL);
}

int sg_card_parse(const char *body, size_t len, sg_card *out) {
  memset(out, 0, sizeof *out);
  if (read_card(body, len, out)) return 0;
  sg_wipe(out, sizeof *out);
  return -1;
}

void sg_cards_init(sg_cards *t) { memset(t, 0, sizeof *t); }

static int find(const sg_cards *t, const char *id) {
  int i;
  for (i = 0; i < t->count; i++) if (strcmp(t->cards[i].id, id) == 0) return i;
  return -1;
}

static void remove_at(sg_cards *t, int at_index) {
  int i;
  for (i = at_index; i + 1 < t->count; i++) t->cards[i] = t->cards[i + 1];
  t->count--;
  /* Nothing of a card that is gone stays in memory. */
  sg_wipe(&t->cards[t->count], sizeof t->cards[0]);
}

sg_cards_result sg_cards_set(sg_cards *t, const char *id, const sg_card *card, uint64_t now_s) {
  return sg_cards_set_left(t, id, card, now_s, card ? card->ttl_s : 0);
}

sg_cards_result sg_cards_set_left(sg_cards *t, const char *id, const sg_card *card, uint64_t now_s, uint32_t left_s) {
  int i;
  if (!sg_card_id_ok(id) || !card || !card->title[0] || !card->value[0] || card->bar < -1 || card->bar > 100 ||
      card->ttl_s < SG_CARD_TTL_MIN_S || card->ttl_s > SG_CARD_TTL_MAX_S || left_s < 1 || left_s > card->ttl_s) return SG_CARDS_BAD;
  /* A place held by a card that has had its time is free. */
  sg_cards_expire(t, now_s);
  i = find(t, id);
  if (i < 0) {
    if (t->count >= SG_CARDS_MAX) return SG_CARDS_FULL;
    i = t->count++;
  }
  t->cards[i] = *card;
  memset(t->cards[i].id, 0, sizeof t->cards[i].id);
  memcpy(t->cards[i].id, id, strlen(id));
  t->cards[i].expires_s = now_s + left_s;
  return SG_CARDS_OK;
}

int sg_cards_clear(sg_cards *t, const char *id) {
  int i = id ? find(t, id) : -1;
  if (i < 0) return 0;
  remove_at(t, i);
  return 1;
}

void sg_cards_expire(sg_cards *t, uint64_t now_s) {
  int i = 0;
  while (i < t->count) {
    if (now_s >= t->cards[i].expires_s) remove_at(t, i);
    else i++;
  }
}

/* The status takes the screen. `shown_id` stays: it says whose turn comes after. */
static const sg_card *status(sg_cards *t, uint64_t mono_ms, int counting) {
  t->showing = 0;
  t->counting = (uint8_t)(counting ? 1 : 0);
  t->since_ms = mono_ms;
  return NULL;
}

/* Whose turn it is: the card whose id comes next after the one that was last on the screen, and round again.
 * By id and not by place in the table, so that a card taken off and put back keeps its turn, and so does every
 * other card. */
static int next_turn(const sg_cards *t) {
  int i, after = -1, first = -1;
  for (i = 0; i < t->count; i++) {
    if (first < 0 || strcmp(t->cards[i].id, t->cards[first].id) < 0) first = i;
    if (strcmp(t->cards[i].id, t->shown_id) > 0 && (after < 0 || strcmp(t->cards[i].id, t->cards[after].id) < 0)) after = i;
  }
  return after >= 0 ? after : first;
}

const sg_card *sg_cards_showing(sg_cards *t, uint64_t now_s, uint64_t mono_ms, int may_show, int input) {
  int i;
  sg_cards_expire(t, now_s);
  /* Not allowed, or nothing to show: the status, and its 20 seconds start when a card could be shown again. */
  if (!may_show || t->count == 0) return status(t, mono_ms, 0);
  /* The person did something, or the clock went backwards: the status, for its full time. */
  if (input || !t->counting || mono_ms < t->since_ms) return status(t, mono_ms, 1);
  if (t->showing) {
    i = find(t, t->shown_id);
    /* The card on the screen was cleared or replaced away, or has had its time. */
    if (i < 0) return status(t, mono_ms, 1);
    if (mono_ms - t->since_ms >= SG_CARDS_CARD_MS) return status(t, mono_ms, 1);
    return &t->cards[i];
  }
  if (mono_ms - t->since_ms < SG_CARDS_STATUS_MS) return NULL;
  i = next_turn(t);
  t->showing = 1;
  t->since_ms = mono_ms;
  memcpy(t->shown_id, t->cards[i].id, sizeof t->shown_id);
  return &t->cards[i];
}
