/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Cards (spec/device.md, "Cards"): a few small things of the device's owner that take turns with the status on the
 * screen. A card is kept as the local view it is drawn as (sg_view.c reads its body), lives for a time it names, and
 * is never on the screen unless the status is calm, fresh and of a confirmed company. Pure: the clocks come from the
 * caller.
 */
#include <string.h>

#include "sg/core.h"
#include "sg_view_card.h"

int sg_card_id_ok(const char *id) {
  size_t i;
  if (!id || !id[0]) return 0;
  for (i = 0; id[i]; i++) {
    if (i >= SG_CARD_ID_MAX) return 0;
    if (!((id[i] >= 'a' && id[i] <= 'z') || (id[i] >= '0' && id[i] <= '9') || id[i] == '-')) return 0;
  }
  /* The status view's id names no card, and neither does an id of the hub service's. */
  return strcmp(id, SG_VIEW_STATUS_ID) != 0 && strncmp(id, SG_HUBVIEW_ID_PREFIX, strlen(SG_HUBVIEW_ID_PREFIX)) != 0;
}

int sg_card_parse(const char *body, size_t len, sg_card *out) {
  memset(out, 0, sizeof *out);
  if (sg_view_read_card(body, len, &out->view, &out->ttl_s)) {
    /* The same card in the first format's names, for the screens that draw it so. */
    memcpy(out->title, out->view.eyebrow, sizeof out->title);
    memcpy(out->value, out->view.line, sizeof out->value);
    memcpy(out->note, out->view.more, sizeof out->note);
    out->bar = (int16_t)(out->view.shape.kind == SG_SHAPE_RING ? out->view.shape.fill : -1);
    return 0;
  }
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
  sg_card held;
  if (!sg_card_id_ok(id) || !card || !card->title[0] || !card->value[0] || card->bar < -1 || card->bar > 100 ||
      card->ttl_s < SG_CARD_TTL_MIN_S || card->ttl_s > SG_CARD_TTL_MAX_S || left_s < 1 || left_s > card->ttl_s) return SG_CARDS_BAD;
  /* The card as it would be held, under its id: a card is a local view, whole, or it is not taken. */
  held = *card;
  memset(held.id, 0, sizeof held.id);
  memcpy(held.id, id, strlen(id));
  memcpy(held.view.id, held.id, sizeof held.view.id);
  /* The first format's names say what the view says (sg_card_parse fills them so): a card whose two halves disagree
   * would be one card on a screen that draws the view and another on a screen that draws the names. */
  if (held.view.source != SG_VIEW_LOCAL || !sg_view_ok(&held.view) ||
      strncmp(held.title, held.view.eyebrow, sizeof held.title) != 0 || strncmp(held.value, held.view.line, sizeof held.value) != 0 ||
      strncmp(held.note, held.view.more, sizeof held.note) != 0 ||
      held.bar != (held.view.shape.kind == SG_SHAPE_RING ? (int16_t)held.view.shape.fill : -1)) {
    sg_wipe(&held, sizeof held);
    return SG_CARDS_BAD;
  }
  /* A place held by a card that has had its time is free. The id is looked up as it was copied: `id` may be a held
   * card's own field, which a card that goes here moves or wipes. */
  sg_cards_expire(t, now_s);
  i = find(t, held.id);
  if (i < 0) {
    if (t->count >= SG_CARDS_MAX) {
      sg_wipe(&held, sizeof held);
      return SG_CARDS_FULL;
    }
    i = t->count++;
  }
  held.expires_s = now_s + left_s;
  t->cards[i] = held;
  sg_wipe(&held, sizeof held);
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
