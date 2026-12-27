/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The status body a paired device reads (spec/device.md, "Status"). One pass checks that the body is UTF-8, one
 * finds the version, one reads the fields. No memory is allocated and recursion is bounded.
 */
#include <string.h>

#include "sg/core.h"
#include "sg_json.h"

/* How deep the fields this version knows sit at most (headline, items, an item). The pass that only looks for the
 * version skips them too, and gives them that much more room, so that an unknown field is allowed the same depth
 * wherever it is. */
#define KNOWN_DEPTH 3

/* 1 and the version when the body is one well-formed object holding "v" exactly once, as a plain integer. */
static int find_version(const char *body, size_t len, uint32_t *version) {
  cursor c;
  unsigned seen = 0;
  int more;
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "v")) {
      ONCE(1u);
      if (!read_uint(&c, version)) return 0;
    } else if (!skip_value(&c, 1 - KNOWN_DEPTH)) {
      return 0;
    }
    more = object_next(&c);
  }
  return more == 0 && seen == 1u && at_end(&c);
}

/* ---- version 1 ---- */

static int read_company(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "name")) {
      ONCE(1u);
      if (!read_text(c, out->company, sizeof out->company, SG_COMPANY_NAME_POINTS)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 1u;
}

static int read_item(cursor *c, sg_status_item *item) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "kind")) {
      ONCE(1u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "vps")) item->kind = SG_KIND_VPS;
      else if (is_word(word, word_len, "server")) item->kind = SG_KIND_SERVER;
      else if (is_word(word, word_len, "domain")) item->kind = SG_KIND_DOMAIN;
      else if (is_word(word, word_len, "contract_item")) item->kind = SG_KIND_CONTRACT_ITEM;
      else item->kind = SG_KIND_SERVICE;
    } else if (is_word(key, key_len, "name")) {
      ONCE(2u);
      if (take(c, "null")) item->name[0] = 0;
      else if (!read_text(c, item->name, sizeof item->name, SG_ITEM_NAME_POINTS)) return 0;
    } else if (is_word(key, key_len, "since")) {
      ONCE(4u);
      if (!read_time(c, &item->since_unix)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 7u;
}

static int read_items(cursor *c, sg_status_body *out) {
  if (!at(c, '[')) return 0;
  c->p++;
  skip_space(c);
  if (at(c, ']')) { c->p++; return 1; }
  for (;;) {
    if (out->item_count >= SG_STATUS_ITEMS_MAX) return 0;
    if (!read_item(c, &out->items[out->item_count])) return 0;
    out->item_count++;
    skip_space(c);
    if (at(c, ']')) { c->p++; return 1; }
    if (!at(c, ',')) return 0;
    c->p++;
  }
}

static int read_headline(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len, i;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "level")) {
      ONCE(1u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "calm")) out->level = SG_LEVEL_CALM;
      else if (is_word(word, word_len, "decision_pending")) out->level = SG_LEVEL_DECISION_PENDING;
      else if (is_word(word, word_len, "critical")) out->level = SG_LEVEL_CRITICAL;
      else if (is_word(word, word_len, "unknown")) out->level = SG_LEVEL_UNKNOWN;
      else return 0;
    } else if (is_word(key, key_len, "label")) {
      ONCE(2u);
      if (!raw_string(c, &word, &word_len)) return 0;
      if (is_word(word, word_len, "all_calm")) out->label = SG_LABEL_ALL_CALM;
      else if (is_word(word, word_len, "decisions_pending")) out->label = SG_LABEL_DECISIONS_PENDING;
      else if (is_word(word, word_len, "unreachable")) out->label = SG_LABEL_UNREACHABLE;
      else if (is_word(word, word_len, "no_monitoring")) out->label = SG_LABEL_NO_MONITORING;
      else if (is_word(word, word_len, "monitoring_paused")) out->label = SG_LABEL_MONITORING_PAUSED;
      else if (is_word(word, word_len, "monitoring_stale")) out->label = SG_LABEL_MONITORING_STALE;
      else return 0;
    } else if (is_word(key, key_len, "count")) {
      ONCE(4u);
      if (!read_uint(c, &out->count)) return 0;
    } else if (is_word(key, key_len, "revision")) {
      ONCE(8u);
      if (!raw_string(c, &word, &word_len) || word_len != 16) return 0;
      for (i = 0; i < 16; i++) {
        if (!((word[i] >= '0' && word[i] <= '9') || (word[i] >= 'a' && word[i] <= 'f'))) return 0;
      }
      memcpy(out->revision, word, 16);
      out->revision[16] = 0;
    } else if (is_word(key, key_len, "items")) {
      ONCE(16u);
      if (!read_items(c, out)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 31u;
}

static int read_monitored(cursor *c, sg_status_body *out) {
  unsigned seen = 0;
  int more = object_open(c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "total")) {
      ONCE(1u);
      if (!read_uint(c, &out->total)) return 0;
    } else if (is_word(key, key_len, "reachable")) {
      ONCE(2u);
      if (!read_uint(c, &out->reachable)) return 0;
    } else if (is_word(key, key_len, "notLive")) {
      ONCE(4u);
      if (!read_uint(c, &out->not_live)) return 0;
    } else if (!skip_value(c, 1)) {
      return 0;
    }
    more = object_next(c);
  }
  return more == 0 && seen == 7u;
}

/* The pairs of the contract; any other is not a headline this software may draw. */
static int is_pair(sg_level level, sg_label label) {
  switch (label) {
    case SG_LABEL_ALL_CALM: return level == SG_LEVEL_CALM;
    case SG_LABEL_DECISIONS_PENDING: return level == SG_LEVEL_DECISION_PENDING;
    case SG_LABEL_UNREACHABLE: return level == SG_LEVEL_CRITICAL;
    case SG_LABEL_NO_MONITORING:
    case SG_LABEL_MONITORING_PAUSED:
    case SG_LABEL_MONITORING_STALE: return level == SG_LEVEL_UNKNOWN;
  }
  return 0;
}

/* The update hint: an object of exactly one field, `counter`, an integer from 1 to 2^53 - 1 in digits only. Whatever
 * the value is, it is skipped as any JSON value; `out` is the counter when it is of that form, else 0. 0 is returned
 * only when the value is not JSON at all. */
static int read_update_hint(cursor *c, int64_t *out) {
  cursor probe = *c;
  const char *key;
  size_t key_len;
  int64_t v = 0;
  int ok = object_open(&probe) == 1 && object_key(&probe, &key, &key_len) && is_word(key, key_len, "counter") && !at(&probe, '-') &&
           read_int53(&probe, &v) && v >= 1 && object_next(&probe) == 0;
  if (!skip_value(c, 1)) return 0;
  *out = ok ? v : 0;
  return 1;
}

/* The settings (spec/device.md 7.8): an object holding `sound`, `quiet` and `screenOff` once each and nothing else,
 * with the values of the table. 1 and `out` set when it is of that shape. Reads a copy of the cursor: whether the
 * body is a status is decided by skip_value alone, as for any field. */
static int settings_shape(cursor probe, sg_device_settings *out) {
  unsigned seen = 0;
  int more = object_open(&probe);
  sg_device_settings s;
  memset(&s, 0, sizeof s);
  while (more == 1) {
    const char *key, *word;
    size_t key_len, word_len;
    if (!object_key(&probe, &key, &key_len)) return 0;
    if (is_word(key, key_len, "sound")) {
      ONCE(1u);
      if (!raw_string(&probe, &word, &word_len)) return 0;
      if (is_word(word, word_len, "off")) s.sound = SG_LOUDNESS_OFF;
      else if (is_word(word, word_len, "low")) s.sound = SG_LOUDNESS_LOW;
      else if (is_word(word, word_len, "normal")) s.sound = SG_LOUDNESS_NORMAL;
      else if (is_word(word, word_len, "high")) s.sound = SG_LOUDNESS_HIGH;
      else return 0;
    } else if (is_word(key, key_len, "quiet")) {
      ONCE(2u);
      if (!read_bool(&probe, &s.quiet)) return 0;
    } else if (is_word(key, key_len, "screenOff")) {
      ONCE(4u);
      if (!read_uint(&probe, &s.screen_off_s)) return 0;
      if (s.screen_off_s != 0u && s.screen_off_s != 300u && s.screen_off_s != 600u && s.screen_off_s != 1800u) return 0;
    } else {
      return 0;
    }
    more = object_next(&probe);
  }
  if (more != 0 || seen != 7u) return 0;
  *out = s;
  return 1;
}

static int read_v1(const char *body, size_t len, sg_status_body *out) {
  cursor c;
  unsigned seen = 0, hints = 0, settings_seen = 0;
  sg_device_settings settings;
  uint32_t version;
  uint64_t generated;
  int64_t hint = 0;
  int more;
  memset(&settings, 0, sizeof settings);
  c.p = body;
  c.end = body + len;
  more = object_open(&c);
  while (more == 1) {
    const char *key;
    size_t key_len;
    if (!object_key(&c, &key, &key_len)) return 0;
    if (is_word(key, key_len, "v")) {
      if (!read_uint(&c, &version)) return 0;
    } else if (is_word(key, key_len, "company")) {
      ONCE(1u);
      if (!read_company(&c, out)) return 0;
    } else if (is_word(key, key_len, "headline")) {
      ONCE(2u);
      if (!read_headline(&c, out)) return 0;
    } else if (is_word(key, key_len, "monitored")) {
      ONCE(4u);
      if (!read_monitored(&c, out)) return 0;
    } else if (is_word(key, key_len, "fresh")) {
      ONCE(8u);
      if (!read_bool(&c, &out->fresh)) return 0;
    } else if (is_word(key, key_len, "showNames")) {
      ONCE(16u);
      if (!read_bool(&c, &out->show_names)) return 0;
    } else if (is_word(key, key_len, "generatedAt")) {
      ONCE(32u);
      if (!read_time(&c, &generated)) return 0;
    } else if (is_word(key, key_len, "nextPollSeconds")) {
      ONCE(64u);
      if (!read_uint(&c, &out->next_poll_s)) return 0;
    } else if (is_word(key, key_len, "update")) {
      hints++;
      if (!read_update_hint(&c, &hint)) return 0;
    } else if (is_word(key, key_len, "settings")) {
      settings_seen++;
      if (!settings_shape(c, &settings)) memset(&settings, 0, sizeof settings);
      if (!skip_value(&c, 1)) return 0;
    } else if (!skip_value(&c, 1)) {
      return 0;
    }
    more = object_next(&c);
  }
  if (more != 0 || seen != 127u || !at_end(&c)) return 0;
  if (!is_pair(out->level, out->label)) return 0;
  out->update_counter = hints == 1 ? hint : 0;
  out->update_malformed = hints > 0 && out->update_counter == 0;
  /* Twice is not of the shape, whatever each holds: the defaults hold. */
  if (settings_seen == 1) out->settings = settings;
  /* A critical headline counts at least the services it lists, and at least one. */
  if (out->level == SG_LEVEL_CRITICAL && (out->count == 0 || out->count < out->item_count)) return 0;
  /* Stale monitoring data is never calm: a body that says both is not believed. */
  if (out->level == SG_LEVEL_CALM && !out->fresh) return 0;
  if (!out->show_names) {
    /* The person chose not to have service names on this device: none is kept, whatever was sent. */
    size_t i;
    for (i = 0; i < SG_STATUS_ITEMS_MAX; i++) memset(out->items[i].name, 0, sizeof out->items[i].name);
  }
  if (out->level != SG_LEVEL_CRITICAL) {
    out->item_count = 0;
    memset(out->items, 0, sizeof out->items);
  }
  return 1;
}

sg_parse_result sg_status_parse(const char *body, size_t len, sg_status_body *out) {
  uint32_t version = 0;
  memset(out, 0, sizeof *out);
  if (!body || len == 0 || len > SG_STATUS_BODY_MAX) return SG_PARSE_MALFORMED;
  if (!is_utf8(body, len)) return SG_PARSE_MALFORMED;
  if (!find_version(body, len, &version)) return SG_PARSE_MALFORMED;
  if (version != 1u) return SG_PARSE_VERSION;
  if (!read_v1(body, len, out)) {
    memset(out, 0, sizeof *out);
    return SG_PARSE_MALFORMED;
  }
  return SG_PARSE_OK;
}
