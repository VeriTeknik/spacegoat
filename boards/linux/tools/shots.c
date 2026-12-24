/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Draws every screen at several sizes and in every language, without a window, and fails when anything on a screen
 * does not fit. One size is a round display: there nothing may reach out of its circle. With a directory as its
 * argument it also writes each screen there as a PPM image, to be looked at.
 *   shots [out-dir]
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_log.h"
#include "setup_menu.h"
#include "turn_rule.h"
#include "sg_status_view.h"
#include "ui.h"
#include "view_draw.h"

/* A paired device, for the flow the setup check runs (the round board's loop, turn_rule.c). */
#define DEVICE_ID "0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f9"
static uint8_t flow_byte(void *ctx) {
  (void)ctx;
  return 7;
}

#define FP "1234-5678-9ABC-DEF0"
#define NOW 1796116530u

typedef struct { const char *name; sg_flow_view view; sg_status_body body; const char *company; int focus_secondary; sg_card card; int has_card; int menu; int net_open; } shot;

static sg_status_body status(sg_level level, sg_label label, unsigned count, unsigned items, int names, const char *company) {
  sg_status_body b;
  unsigned i;
  static const char *const item_names[] = {"web-1", "posta.ornek.com.tr", "Müşteri paneli veritabanı sunucusu (birincil, İstanbul)", "db-2", "yedek"};
  memset(&b, 0, sizeof b);
  snprintf(b.company, sizeof b.company, "%s", company);
  b.level = level;
  b.label = label;
  b.count = count;
  snprintf(b.revision, sizeof b.revision, "00000000000000a1");
  b.item_count = (uint8_t)items;
  for (i = 0; i < items; i++) {
    b.items[i].kind = (sg_kind)(1 + i % 4);
    if (names) snprintf(b.items[i].name, sizeof b.items[i].name, "%s", item_names[i % 5]);
    b.items[i].since_unix = NOW - (i == 0 ? 30u : i == 1 ? 12u * 60u : i == 2 ? 5u * 3600u + 7u * 60u : 3u * 86400u);
  }
  b.fresh = 1;
  b.show_names = (uint8_t)names;
  return b;
}

static shot plain(const char *name, sg_screen screen, sg_reason reason) {
  shot s;
  memset(&s, 0, sizeof s);
  s.name = name;
  s.view.screen = screen;
  s.view.reason = reason;
  s.view.remaining_s = -1;
  return s;
}

#define LONG_NAME "Çağdaş Öğütülmüş Şeker ve Işıltılı Gıda Ürünleri Sanayi Ticaret A.Ş."
#define WIDE_NAME "WMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞW"
#define SOLID_NAME "ÇOKUZUNBOŞLUKSUZBİRŞİRKETADIÇOKUZUNBOŞLUKSUZBİRŞİRKETADIÇOKUZUNBOŞ"

static size_t make_shots(shot *out) {
  size_t n = 0;
  shot s;
  out[n++] = plain("starting", SG_SCREEN_STARTING, SG_REASON_NONE);
  out[n++] = plain("no-network", SG_SCREEN_NO_NETWORK, SG_REASON_NO_NETWORK);
  s = plain("pairing", SG_SCREEN_PAIRING, SG_REASON_NONE);
  s.view.code = "ACDEFGHJ";
  s.view.remaining_s = 599;
  out[n++] = s;
  s = plain("pairing-no-clock", SG_SCREEN_PAIRING, SG_REASON_NO_CLOCK);
  s.view.code = "ACDEFGHJ";
  out[n++] = s;
  s = plain("pairing-tls", SG_SCREEN_PAIRING, SG_REASON_TLS);
  s.view.code = "ACDEFGHJ";
  s.view.remaining_s = 61;
  out[n++] = s;
  out[n++] = plain("connecting", SG_SCREEN_CONNECTING, SG_REASON_NONE);
  s = plain("confirm", SG_SCREEN_CONFIRM, SG_REASON_NONE);
  s.company = "Örnek Bilişim A.Ş.";
  s.view.has_primary = s.view.has_secondary = 1;
  out[n++] = s;
  s.name = "confirm-focus-secondary";
  s.focus_secondary = 1;
  out[n++] = s;
  s.focus_secondary = 0;
  s.name = "confirm-long";
  s.company = LONG_NAME;
  out[n++] = s;
  s.name = "confirm-solid";
  s.company = SOLID_NAME;
  out[n++] = s;
  s.name = "confirm-wide";
  s.company = WIDE_NAME;
  out[n++] = s;
  s.name = "confirm-one-letter";
  s.company = "A";
  out[n++] = s;
  s.name = "confirm-foreign-letters";
  s.company = "\xE6\x9D\xB1\xE4\xBA\xAC ABC";
  out[n++] = s;
  s = plain("status-calm", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 7, 0, 1, "Örnek Bilişim A.Ş.");
  out[n++] = s;
  s.name = "status-calm-long-company";
  s.body = status(SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 1234, 0, 1, LONG_NAME);
  out[n++] = s;
  s.name = "status-pending";
  s.body = status(SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, 2, 0, 1, "Örnek Bilişim A.Ş.");
  out[n++] = s;
  s.name = "status-critical";
  s.body = status(SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 8, 5, 1, "Örnek Bilişim A.Ş.");
  s.view.item_index = 1;
  s.view.flash_on = 1;
  out[n++] = s;
  s.name = "status-critical-long-item";
  s.view.item_index = 2;
  s.view.flash_on = 0;
  out[n++] = s;
  s.name = "status-critical-no-names";
  s.body = status(SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 3, 3, 0, "Örnek Bilişim A.Ş.");
  s.view.item_index = 2;
  out[n++] = s;
  s.name = "status-critical-no-items";
  s.body = status(SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 4, 0, 1, "Örnek Bilişim A.Ş.");
  s.view.item_index = 0;
  out[n++] = s;
  s = plain("status-no-monitoring", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_UNKNOWN, SG_LABEL_NO_MONITORING, 0, 0, 1, "Örnek Bilişim A.Ş.");
  out[n++] = s;
  s.name = "status-paused";
  s.body = status(SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED, 12, 0, 1, "Örnek Bilişim A.Ş.");
  out[n++] = s;
  s.name = "status-stale";
  s.body = status(SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_STALE, 0, 0, 1, "Örnek Bilişim A.Ş.");
  out[n++] = s;
  out[n++] = plain("offline-unreachable", SG_SCREEN_OFFLINE, SG_REASON_UNREACHABLE);
  out[n++] = plain("offline-no-clock", SG_SCREEN_OFFLINE, SG_REASON_NO_CLOCK);
  out[n++] = plain("offline-tls", SG_SCREEN_OFFLINE, SG_REASON_TLS);
  s = plain("refused", SG_SCREEN_REFUSED, SG_REASON_NONE);
  s.view.has_primary = 1;
  out[n++] = s;
  out[n++] = plain("update-needed", SG_SCREEN_UPDATE_NEEDED, SG_REASON_NONE);
  s = plain("reset-confirm", SG_SCREEN_RESET_CONFIRM, SG_REASON_NONE);
  s.view.has_primary = s.view.has_secondary = 1;
  out[n++] = s;
  s.name = "reset-confirm-focus-secondary";
  s.focus_secondary = 1;
  out[n++] = s;
  {
    static const sg_reason reasons[] = {SG_REASON_NO_CLOCK, SG_REASON_NOT_OPEN, SG_REASON_BUSY, SG_REASON_UNREACHABLE, SG_REASON_TLS,
                                        SG_REASON_UNEXPECTED, SG_REASON_REFUSED, SG_REASON_PAIR_WAITING, SG_REASON_NO_NETWORK};
    size_t r;
    for (r = 0; r < sizeof reasons / sizeof reasons[0]; r++) {
      s = plain("pairing-reason", SG_SCREEN_PAIRING, reasons[r]);
      s.view.code = "ACDEFGHJ";
      s.view.remaining_s = r % 2 ? 86399 : 0;
      out[n++] = s;
      out[n++] = plain("offline-reason", SG_SCREEN_OFFLINE, reasons[r]);
    }
  }
  s = plain("status-huge-count", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 4294967295u, 5, 1, WIDE_NAME);
  s.view.item_index = 2;
  s.view.flash_on = 1;
  out[n++] = s;
  out[n++] = plain("halt-rng", SG_SCREEN_HALT, SG_REASON_RNG);
  s = plain("card", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 7, 0, 1, "Örnek Bilişim A.Ş.");
  s.has_card = 1;
  snprintf(s.card.title, sizeof s.card.title, "Claude");
  snprintf(s.card.value, sizeof s.card.value, "%%62");
  snprintf(s.card.note, sizeof s.card.note, "14:00'te yenilenir");
  s.card.bar = 62;
  out[n++] = s;
  s.name = "card-longest";
  snprintf(s.card.title, sizeof s.card.title, "WMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWM");
  snprintf(s.card.value, sizeof s.card.value, "WMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞ");
  snprintf(s.card.note, sizeof s.card.note, "WMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞWMŞ");
  s.card.bar = 100;
  out[n++] = s;
  s.name = "card-bare";
  snprintf(s.card.title, sizeof s.card.title, "Derleme");
  snprintf(s.card.value, sizeof s.card.value, "geçti");
  s.card.note[0] = 0;
  s.card.bar = -1;
  out[n++] = s;
  s.name = "card-net-open";
  s.net_open = 1;
  out[n++] = s;
  s.net_open = 0;
  s.name = "card-says-it-is-the-status";
  snprintf(s.card.title, sizeof s.card.title, "Örnek Bilişim A.Ş.");
  snprintf(s.card.value, sizeof s.card.value, "7 hizmet çalışıyor");
  s.card.bar = 0;
  out[n++] = s;
  out[n++] = plain("halt-storage", SG_SCREEN_HALT, SG_REASON_STORAGE);
  s = plain("menu-main", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE, 8, 5, 1, "Örnek Bilişim A.Ş.");
  s.menu = 1;
  s.net_open = 1;
  out[n++] = s;
  s.name = "menu-secret";
  s.menu = 2;
  out[n++] = s;
  s.name = "menu-senders";
  s.menu = 3;
  out[n++] = s;
  s.name = "setup-open";
  s.menu = 4;
  out[n++] = s;
  s.name = "setup-failed";
  s.menu = 5;
  out[n++] = s;
  s.name = "setup-trying";
  s.menu = 6;
  out[n++] = s;
  s.name = "setup-joined";
  s.menu = 7;
  out[n++] = s;
  s = plain("status-net-open", SG_SCREEN_STATUS, SG_REASON_NONE);
  s.body = status(SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 7, 0, 1, "Örnek Bilişim A.Ş.");
  s.net_open = 1;
  out[n++] = s;
  s = plain("pairing-net-open", SG_SCREEN_PAIRING, SG_REASON_TLS);
  s.view.code = "ACDEFGHJ";
  s.view.remaining_s = 61;
  s.net_open = 1;
  out[n++] = s;
  return n;
}

/* Not a secret: the digits in their order, twice, so that nothing here looks like one to a scanner. */
#define SHOWN_DIGITS "0123456789abcdef" "0123456789abcdef"
static char secret_text[SG_UI_SECRET_TEXT];
/* The menus as the loop builds them, with the longest texts of both languages. */
static void fill_menu(sg_ui_menu *menu, int which, sg_lang lang, char text[8][160]) {
  memset(menu, 0, sizeof *menu);
  menu->big_line = -1;
  if (which == 1) {
    menu->title = sg_text_of(lang, SG_T_MENU_TITLE);
    menu->items[0] = sg_text_of(lang, SG_T_MENU_NET_ON);
    menu->items[1] = sg_text_of(lang, SG_T_MENU_SENDER_ADD);
    menu->items[2] = sg_text_of(lang, SG_T_MENU_SENDERS);
    menu->items[3] = sg_text_of(lang, SG_T_MENU_SETUP);
    menu->items[4] = sg_text_of(lang, SG_T_RESET_BUTTON);
    menu->items[5] = sg_text_of(lang, SG_T_MENU_CLOSE);
    menu->count = 6;
    menu->focus = 5;
  } else if (which == 4 || which == 5) {
    /* The setup network, as the loop builds its screen; 5: after a network that could not be joined. */
    menu->title = sg_text_of(lang, SG_T_MENU_SETUP);
    menu->lines[0] = sg_text_of(lang, which == 5 ? SG_T_SETUP_FAILED : SG_T_SETUP_STEP);
    snprintf(text[0], 160, "%s: %s", sg_text_of(lang, SG_T_SETUP_NETWORK), "SpaceGoat-W8MW");
    menu->lines[1] = text[0];
    menu->lines[2] = "wmw8wmw8wmw8";
    menu->big_line = 2;
    menu->whole_lines = 1u << 1;
    snprintf(text[1], 160, sg_text_of(lang, SG_T_SETUP_LEFT), 15u);
    menu->lines[3] = text[1];
    menu->qr = "WIFI:T:WPA;S:SpaceGoat-W8MW;P:wmw8wmw8wmw8;;";
    menu->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    menu->count = 1;
  } else if (which == 6) {
    menu->title = sg_text_of(lang, SG_T_MENU_SETUP);
    menu->lines[0] = sg_text_of(lang, SG_T_SETUP_TRYING);
  } else if (which == 7) {
    /* The longest name a network can have, in the widest letters. */
    menu->title = sg_text_of(lang, SG_T_MENU_SETUP);
    snprintf(text[0], 160, sg_text_of(lang, SG_T_SETUP_JOINED), "WMWMWMWMWMWMWMWMWMWMWMWMWMWMWMWM");
    menu->lines[0] = text[0];
  } else if (which == 2) {
    menu->title = sg_text_of(lang, SG_T_SENDER_NEW_TITLE);
    menu->lines[0] = sg_text_of(lang, SG_T_SENDER_NEW_BODY);
    snprintf(text[0], 160, sg_text_of(lang, SG_T_SENDER_ID), "k3m9x2pa");
    menu->lines[1] = text[0];
    /* Through the function the program itself puts a secret on the screen with. */
    (void)sg_ui_secret_text(SHOWN_DIGITS, secret_text);
    menu->lines[2] = secret_text;
    menu->big_line = 2;
    snprintf(text[1], 160, sg_text_of(lang, SG_T_SENDER_ADDRESS), "192.168.100.185:8765");
    menu->lines[3] = text[1];
    menu->items[0] = sg_text_of(lang, SG_T_SENDER_DONE);
    menu->count = 1;
  } else {
    int i;
    menu->title = sg_text_of(lang, SG_T_SENDERS_TITLE);
    for (i = 0; i < 4; i++) {
      snprintf(text[i], 160, sg_text_of(lang, SG_T_SENDER_REMOVE), "k3m9x2pa");
      menu->items[i] = text[i];
    }
    menu->items[4] = sg_text_of(lang, SG_T_MENU_BACK);
    menu->count = 5;
    menu->focus = 4;
  }
}

/* ---- views ---- */

/* `n` code points of the widest letters, a space after every `word` of them (0: none). */
static void wide(char *out, size_t cap, unsigned n, unsigned word) {
  static const char *const letters[] = {"Ş", "Ğ", "W"};
  size_t used = 0;
  unsigned i;
  out[0] = 0;
  for (i = 0; i < n; i++) {
    const char *l = word && i % (word + 1) == word ? " " : letters[i % 3];
    if (used + strlen(l) + 1 > cap) break;
    memcpy(out + used, l, strlen(l) + 1);
    used += strlen(l);
  }
}

/* The line from its text with the two asterisks, as a card gives it. */
static void set_line(sg_view *v, const char *text) {
  size_t i, o = 0;
  unsigned cp = 0, stars = 0, start = 0;
  for (i = 0; text[i] && o + 1 < sizeof v->line; i++) {
    if (text[i] == '*') {
      if (stars++ == 0) start = cp;
      else {
        v->mark_start = (uint8_t)start;
        v->mark_len = (uint8_t)(cp - start);
      }
      continue;
    }
    if (((unsigned char)text[i] & 0xc0) != 0x80) cp++;
    v->line[o++] = text[i];
  }
  v->line[o] = 0;
}

static sg_view plain_view(const char *id, sg_view_source source, sg_shape_kind kind, int lang) {
  sg_view v;
  memset(&v, 0, sizeof v);
  snprintf(v.id, sizeof v.id, "%s", id);
  v.source = source;
  v.tone = source == SG_VIEW_LOCAL ? SG_TONE_LOCAL : SG_TONE_CALM;
  v.shape.kind = kind;
  snprintf(v.eyebrow, sizeof v.eyebrow, "%s", lang == SG_LANG_EN ? "Quota" : "Kota");
  set_line(&v, lang == SG_LANG_EN ? "*62%* of the week used" : "Haftanın *%62*'si kullanıldı");
  snprintf(v.more, sizeof v.more, "%s", lang == SG_LANG_EN ? "Resets on Monday." : "Pazartesi yenilenir.");
  return v;
}

static void figure(sg_view *v, const char *value, const char *label) {
  sg_figure *f = &v->figures[v->figure_count++];
  snprintf(f->value, sizeof f->value, "%s", value);
  snprintf(f->label, sizeof f->label, "%s", label);
}

/* One view of every shape, with the names this program uses everywhere. */
static size_t shape_views(sg_view *out, int lang) {
  static const char *const names[] = {"svc-a", "svc-b", "node-1", "node-2", "node-3", "node-4", "disk"};
  size_t n = 0;
  unsigned k;
  sg_view v = plain_view("status", SG_VIEW_SERVICE, SG_SHAPE_SPHERE, lang);
  figure(&v, "7", lang == SG_LANG_EN ? "watched" : "izlenen");
  figure(&v, "7", lang == SG_LANG_EN ? "reachable" : "ulaşılan");
  out[n++] = v;
  v = plain_view("disks", SG_VIEW_LOCAL, SG_SHAPE_BODIES, lang);
  v.shape.count = 3;
  for (k = 0; k < 3; k++) {
    snprintf(v.shape.bodies[k].name, sizeof v.shape.bodies[k].name, "%s", k == 2 ? names[6] : names[k]);
    v.shape.bodies[k].fill = (uint8_t)(20 + 30 * k);
    v.shape.bodies[k].size = (uint8_t)(1 + k);
  }
  figure(&v, "3", lang == SG_LANG_EN ? "disks" : "disk");
  out[n++] = v;
  v = plain_view("traffic", SG_VIEW_LOCAL, SG_SHAPE_STREAM, lang);
  v.shape.fill = 55;
  v.shape.peak = 80;
  out[n++] = v;
  v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
  v.shape.fill = 62;
  figure(&v, "62%", lang == SG_LANG_EN ? "used" : "kullanılan");
  out[n++] = v;
  v = plain_view("families", SG_VIEW_LOCAL, SG_SHAPE_CONSTELLATION, lang);
  v.shape.count = 4;
  for (k = 0; k < 4; k++) {
    snprintf(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, "%s", names[2 + k]);
    v.shape.nodes[k].count = (uint16_t)(k * 7);
  }
  out[n++] = v;
  v = plain_view("agenda", SG_VIEW_LOCAL, SG_SHAPE_HORIZON, lang);
  v.more[0] = 0;
  out[n++] = v;
  v = plain_view("build", SG_VIEW_LOCAL, SG_SHAPE_ROW, lang);
  v.shape.count = 6;
  for (k = 0; k < 6; k++) v.shape.steps[k] = k != 3;
  figure(&v, "5/6", lang == SG_LANG_EN ? "passed" : "geçti");
  figure(&v, "12 dk", lang == SG_LANG_EN ? "took" : "süre");
  figure(&v, "#41", lang == SG_LANG_EN ? "build" : "derleme");
  out[n++] = v;
  return n;
}

/* Every text at its longest, in the widest letters; `kind` bodies or constellation, `word` as in wide(). */
static sg_view longest_view(sg_shape_kind kind, unsigned word) {
  sg_view v;
  char text[256], line[300];
  unsigned k;
  memset(&v, 0, sizeof v);
  snprintf(v.id, sizeof v.id, "longest");
  v.source = SG_VIEW_LOCAL;
  v.tone = SG_TONE_LOCAL;
  wide(v.eyebrow, sizeof v.eyebrow, SG_VIEW_EYEBROW_POINTS, word);
  wide(text, sizeof text, SG_VIEW_LINE_POINTS, word);
  /* The emphasis in the middle: the marks are not counted in the 48. */
  {
    size_t i = 0, o = 0;
    unsigned cp = 0;
    for (; text[i]; i++) {
      if (((unsigned char)text[i] & 0xc0) != 0x80) {
        if (cp == 12 || cp == 30) line[o++] = '*';
        cp++;
      }
      line[o++] = text[i];
    }
    line[o] = 0;
  }
  set_line(&v, line);
  wide(v.more, sizeof v.more, SG_VIEW_MORE_POINTS, word);
  for (k = 0; k < SG_VIEW_FIGURES_MAX; k++) {
    wide(v.figures[k].value, sizeof v.figures[k].value, SG_VIEW_FIGURE_VALUE_POINTS, 0);
    wide(v.figures[k].label, sizeof v.figures[k].label, SG_VIEW_FIGURE_LABEL_POINTS, word ? 5 : 0);
  }
  v.figure_count = SG_VIEW_FIGURES_MAX;
  v.shape.kind = kind;
  if (kind == SG_SHAPE_BODIES) {
    v.shape.count = SG_VIEW_BODIES_MAX;
    for (k = 0; k < SG_VIEW_BODIES_MAX; k++) {
      wide(v.shape.bodies[k].name, sizeof v.shape.bodies[k].name, SG_VIEW_BODY_NAME_POINTS, word);
      v.shape.bodies[k].fill = 100;
      v.shape.bodies[k].size = SG_VIEW_BODY_SIZE_MAX;
    }
  } else {
    v.shape.count = SG_VIEW_NODES_MAX;
    for (k = 0; k < SG_VIEW_NODES_MAX; k++) {
      wide(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, SG_VIEW_NODE_NAME_POINTS, word);
      v.shape.nodes[k].count = SG_VIEW_NODE_COUNT_MAX;
    }
  }
  return v;
}

/* Whether `own` is `name`, or `name` made to give way, as the screen layer reads names. */
static int named(const char *own, const char *name) {
  size_t len = strlen(name);
  return own && (strcmp(own, name) == 0 || (strncmp(own, name, len) == 0 && strcmp(own + len, "-cut") == 0));
}

/* The objects of that name on the screen, in the order they are drawn. */
static unsigned collect(lv_obj_t *obj, const char *name, lv_obj_t **out, unsigned cap, unsigned n) {
  uint32_t i, c = lv_obj_get_child_count(obj);
  if (named(lv_obj_get_user_data(obj), name)) {
    if (n < cap) out[n] = obj;
    n++;
  }
  for (i = 0; i < c; i++) n = collect(lv_obj_get_child(obj, (int32_t)i), name, out, cap, n);
  return n;
}

static unsigned count_of(lv_display_t *disp, const char *name) {
  return collect(lv_display_get_screen_active(disp), name, NULL, 0, 0);
}

/* Pixels in amber or red, outside the area `skip` (the status dot). A pixel is warm when red leads both others by
 * far; amber has much green, red little. */
static void warm_pixels(const uint8_t *rgb, int w, int h, const lv_area_t *skip, unsigned *amber, unsigned *red) {
  int x, y;
  *amber = *red = 0;
  for (y = 0; y < h; y++) {
    for (x = 0; x < w; x++) {
      const uint8_t *p = rgb + 3 * (y * w + x);
      int r = p[0], g = p[1], b = p[2];
      if (skip && x >= skip->x1 - 1 && x <= skip->x2 + 1 && y >= skip->y1 - 1 && y <= skip->y2 + 1) continue;
      if (r < 70 || r < b + 50 || r < g + 25) continue;
      if (g * 2 > r) (*amber)++;
      else (*red)++;
    }
  }
}

/* Screenshots that could not be written whole (a disk that filled, a directory that is not there): each is a
 * failure of the run, never a short file taken for a picture. */
static int write_faults;

/* One picture as a PPM file, checked to the end: the header, every pixel and the close. 0, or 1 when any of them
 * failed (said on stderr). */
static int write_ppm(const char *path, const uint8_t *rgb, int w, int h) {
  FILE *f = fopen(path, "wb");
  int ok;
  if (!f) {
    fprintf(stderr, "cannot write %s\n", path);
    return 1;
  }
  ok = fprintf(f, "P6\n%d %d\n255\n", w, h) > 0;
  ok = fwrite(rgb, 3, (size_t)(w * h), f) == (size_t)(w * h) && ok;
  ok = fclose(f) == 0 && ok;
  if (!ok) fprintf(stderr, "cannot write %s whole\n", path);
  return ok ? 0 : 1;
}

static void save(const char *dir, const char *name, const uint8_t *rgb, int w, int h) {
  char path[512];
  if (!dir) return;
  snprintf(path, sizeof path, "%s/%dx%d-%s.ppm", dir, w, h, name);
  if (write_ppm(path, rgb, w, h)) write_faults++;
}

static lv_obj_t *the_one(lv_display_t *disp, const char *name, lv_area_t *a) {
  lv_obj_t *obj = NULL;
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  if (collect(lv_display_get_screen_active(disp), name, &obj, 1, 0) < 1) return NULL;
  lv_obj_get_coords(obj, a);
  return obj;
}

/* Pixels of `a` whose brightest channel is at least `floor`: how many, how many neutral (no channel more than 8% of the
 * brightest from it), how many clearly blue (blue a quarter above red). */
typedef struct {
  unsigned all, neutral, blue;
} hues;

static void count_hues(const uint8_t *rgb, int w, int h, const lv_area_t *a, int floor, hues *c) {
  int x, y;
  for (y = a->y1 < 0 ? 0 : a->y1; y <= a->y2 && y < h; y++) {
    for (x = a->x1 < 0 ? 0 : a->x1; x <= a->x2 && x < w; x++) {
      const uint8_t *p = rgb + 3 * (y * w + x);
      int hi = p[0] > p[1] ? p[0] : p[1], lo = p[0] < p[1] ? p[0] : p[1];
      hi = p[2] > hi ? p[2] : hi;
      lo = p[2] < lo ? p[2] : lo;
      if (hi < floor) continue;
      c->all++;
      if ((hi - lo) * 100 <= 8 * hi) c->neutral++;
      if (p[2] * 100 >= p[0] * 125) c->blue++;
    }
  }
}

/* The area everything is drawn in, on the screen: the whole screen, or on a round display the root (the circle's square
 * for the screens, the views' rectangle in the circle for the views). */
static lv_area_t room_of(void) {
  lv_area_t a;
  lv_obj_update_layout(sg_ui_root());
  lv_obj_get_coords(sg_ui_root(), &a);
  return a;
}

/* The cloud's room: right of the texts, as high as they stand, to the right edge of what is drawn. */
static int cloud_room(lv_display_t *disp, lv_area_t *a) {
  lv_area_t texts;
  if (!the_one(disp, "texts", &texts)) return 0;
  *a = (lv_area_t){texts.x2 + 2, texts.y1, room_of().x2, texts.y2};
  return 1;
}

/* The first label under `obj` named `name` that its width breaks onto more lines than its own text has; NULL when
 * there is none. */
static lv_obj_t *broken_label(lv_obj_t *obj, const char *name) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  const char *own = lv_obj_get_user_data(obj);
  if (own && strcmp(own, name) == 0 && lv_obj_check_type(obj, &lv_label_class)) {
    const lv_font_t *font = lv_obj_get_style_text_font(obj, 0);
    const int32_t space = lv_obj_get_style_text_line_space(obj, 0);
    lv_point_t whole, shown;
    lv_text_get_size(&whole, lv_label_get_text(obj), font, 0, space, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_text_get_size(&shown, lv_label_get_text(obj), font, 0, space, lv_obj_get_content_width(obj), LV_TEXT_FLAG_NONE);
    if (shown.y > whole.y) return obj;
  }
  for (i = 0; i < n; i++) {
    lv_obj_t *hit = broken_label(lv_obj_get_child(obj, (int32_t)i), name);
    if (hit) return hit;
  }
  return NULL;
}

/* A secret or a name a person types is never broken across lines: a break in it cannot be told from a space. */
static int whole_checks(lv_display_t *disp, const char *what, int w, int h) {
  static const char *const names[] = {"secret", "whole"};
  int faults = 0;
  size_t i;
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  for (i = 0; i < sizeof names / sizeof names[0]; i++) {
    lv_obj_t *hit = broken_label(lv_display_get_screen_active(disp), names[i]);
    if (hit) {
      printf("BROKEN ACROSS LINES %dx%d %s: %s \"%s\"\n", w, h, what, names[i], lv_label_get_text(hit));
      faults++;
    }
  }
  return faults;
}

/* A round display: everything drawn stands inside its circle (spec/device.md, section 10.3). Set while one is drawn,
 * with the pixels it is drawn into. */
static int round_now;
/* Presses where a second one after leaving would commit once the guard is over, by what made them: a touch on the box,
 * and the Enter key. Each must be found somewhere, or the leave checks could not fail for it: Enter alone reaching a
 * committing button would hide a box no touch of which can commit. */
static long leave_reach_touch, leave_reach_key;
static const uint8_t *rgb_now;

/* Whether the point is inside the circle the display of that size holds. */
static int in_circle(int32_t x, int32_t y, int w, int h) {
  const double r = (w < h ? w : h) / 2.0, dx = x - w / 2.0, dy = y - h / 2.0;
  return dx * dx + dy * dy <= r * r;
}

/* The first visible thing under `obj` with a corner outside the circle; NULL when there is none. It tests the boxes of
 * objects; text that escapes its box, or anything that escapes the root, is caught by sg_ui_overflowing (fits()). */
static lv_obj_t *outside_circle(lv_obj_t *obj, int w, int h) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  lv_area_t a;
  const int side = w < h ? w : h;
  if (lv_obj_is_hidden(obj)) return NULL;
  lv_obj_get_coords(obj, &a);
  /* The corners of its outermost pixels, on their outer edges. A root that is the circle itself (round, as large
   * as the circle and on it) is inside it whatever its box's corners; what is in it is asked all the same. */
  if (!(obj == sg_ui_root() && lv_obj_get_style_radius(obj, 0) == LV_RADIUS_CIRCLE && a.x1 == (w - side) / 2 && a.y1 == (h - side) / 2 &&
        lv_area_get_width(&a) == side && lv_area_get_height(&a) == side) &&
      (!in_circle(a.x1, a.y1, w, h) || !in_circle(a.x2 + 1, a.y1, w, h) || !in_circle(a.x1, a.y2 + 1, w, h) || !in_circle(a.x2 + 1, a.y2 + 1, w, h)))
    return obj;
  for (i = 0; i < n; i++) {
    lv_obj_t *hit = outside_circle(lv_obj_get_child(obj, (int32_t)i), w, h);
    if (hit) return hit;
  }
  return NULL;
}

/* On a round display: nothing on the screen reaches out of the circle, and the screen and the root everything is
 * drawn in are transparent, for the board's own drawing beneath them. Faults are printed with `what`; their number. */
static int round_checks(lv_display_t *disp, const char *what, int w, int h) {
  lv_obj_t *screen = lv_display_get_screen_active(disp), *root = sg_ui_root(), *hit = NULL;
  uint32_t i, n = lv_obj_get_child_count(screen);
  int faults = 0;
  if (!round_now) return 0;
  lv_obj_update_layout(screen);
  for (i = 0; i < n && !hit; i++) hit = outside_circle(lv_obj_get_child(screen, (int32_t)i), w, h);
  if (hit) {
    const char *name = lv_obj_get_user_data(hit);
    lv_area_t a;
    lv_obj_get_coords(hit, &a);
    printf("OUT OF THE CIRCLE %dx%d %s: %s at %d,%d-%d,%d\n", w, h, what, name ? name : hit == root ? "the root" : "an unnamed object", (int)a.x1,
           (int)a.y1, (int)a.x2, (int)a.y2);
    faults++;
  }
  if (root == screen || lv_obj_get_style_bg_opa(screen, 0) != LV_OPA_TRANSP || lv_obj_get_style_bg_opa(root, 0) != LV_OPA_TRANSP) {
    printf("A ROUND SCREEN HIDES WHAT IS BENEATH IT %dx%d %s\n", w, h, what);
    faults++;
  }
  return faults;
}

/* On a round display: what is on the screen after drawing only what changed is what drawing it all again shows. The
 * views' rectangle sits away from the screen's corner, so an area of it marked for drawing as if it were the screen's
 * leaves a trace. Faults are printed with `what`; their number. */
static int trace_checks(lv_display_t *disp, uint8_t *rgb, const char *what, int w, int h) {
  const size_t bytes = (size_t)w * (size_t)h * 3u;
  uint8_t *step;
  int faults = 0;
  if (!round_now) return 0;
  step = malloc(bytes);
  if (!step) return 1;
  lv_refr_now(disp);
  memcpy(step, rgb, bytes);
  lv_obj_invalidate(lv_display_get_screen_active(disp));
  lv_refr_now(disp);
  if (memcmp(step, rgb, bytes) != 0) {
    printf("A ROUND SCREEN KEEPS A TRACE OF WHAT WAS BEFORE %dx%d %s\n", w, h, what);
    faults++;
  }
  free(step);
  return faults;
}

/* On a round display: every pixel outside the circle is what the board draws beneath the screens (here black). The
 * boxes round_checks reads do not show a letter or a ring drawn past its box; the pixels do. */
static int pixel_checks(lv_display_t *disp, const uint8_t *rgb, const char *what, int w, int h) {
  int x, y;
  if (!round_now) return 0;
  lv_refr_now(disp);
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) {
      const uint8_t *p = rgb + ((size_t)y * (size_t)w + (size_t)x) * 3u;
      if ((p[0] || p[1] || p[2]) && !in_circle(x, y, w, h) && !in_circle(x + 1, y, w, h) && !in_circle(x, y + 1, w, h) && !in_circle(x + 1, y + 1, w, h)) {
        printf("A ROUND SCREEN DRAWS OUTSIDE ITS CIRCLE %dx%d %s: at %d,%d\n", w, h, what, x, y);
        return 1;
      }
    }
  return 0;
}

/* On a round display of 360 px, the letters are sized by the circle (the owner, 16.12.2026: the square's letters were
 * ant writing): no label's line is lower than the smallest letters' (13 px, a line of 16), and a screen that says
 * little (no network, offline) says it in its first sizes (a title of 30 px, a line of 39; text of 22 px, 28). */
#define ROUND_LINE_MIN 16
#define LINES_MAX 8
#define ROUND_TITLE_LINE 39
#define ROUND_TEXT_LINE 28
static lv_obj_t *small_label(lv_obj_t *obj) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  if (lv_obj_check_type(obj, &lv_label_class) && lv_font_get_line_height(lv_obj_get_style_text_font(obj, 0)) < ROUND_LINE_MIN) return obj;
  for (i = 0; i < n; i++) {
    lv_obj_t *hit = small_label(lv_obj_get_child(obj, (int32_t)i));
    if (hit) return hit;
  }
  return NULL;
}

static int letter_checks(const char *what, const char *name, int w, int h) {
  lv_obj_t *hit, *found[LINES_MAX];
  unsigned i, n;
  int faults = 0;
  if (!round_now || w != 360) return 0;
  hit = small_label(sg_ui_root());
  if (hit) {
    printf("LETTERS TOO SMALL FOR THE CIRCLE %dx%d %s: %s, a line of %d px\n", w, h, what, (const char *)lv_obj_get_user_data(hit),
           (int)lv_font_get_line_height(lv_obj_get_style_text_font(hit, 0)));
    faults++;
  }
  if (strcmp(name, "no-network") != 0 && strcmp(name, "offline-unreachable") != 0 && strcmp(name, "device-no-network") != 0) return faults;
  n = collect(sg_ui_root(), "title", found, LINES_MAX, 0);
  for (i = 0; i < n && i < LINES_MAX; i++)
    if (lv_font_get_line_height(lv_obj_get_style_text_font(found[i], 0)) < ROUND_TITLE_LINE) {
      printf("A SHORT SCREEN'S TITLE IS SMALL %dx%d %s\n", w, h, what);
      faults++;
    }
  n = collect(sg_ui_root(), "body", found, LINES_MAX, 0);
  for (i = 0; i < n && i < LINES_MAX; i++)
    if (lv_font_get_line_height(lv_obj_get_style_text_font(found[i], 0)) < ROUND_TEXT_LINE) {
      printf("A SHORT SCREEN'S TEXT IS SMALL %dx%d %s\n", w, h, what);
      faults++;
    }
  return faults;
}

/* The top of `obj` on the screen, or -1 when there is no such object. */
static int32_t top_of(const char *name, lv_area_t *a) {
  lv_obj_t *found[1];
  if (collect(sg_ui_root(), name, found, 1, 0) < 1) return -1;
  lv_obj_get_coords(found[0], a);
  return a->y1;
}

/* The labels of that name on the screen (a button and its label share the name), up to `cap` of them in `out`. */
static unsigned labels_named(const char *name, lv_obj_t **out, unsigned cap) {
  lv_obj_t *found[16];
  unsigned i, n = collect(sg_ui_root(), name, found, 16, 0), k = 0;
  for (i = 0; i < n && i < 16; i++) {
    if (!lv_obj_check_type(found[i], &lv_label_class)) continue;
    if (k < cap) out[k] = found[i];
    k++;
  }
  return k;
}

static int write_frame(lv_display_t *disp, const uint8_t *rgb, const char *dir, const char *name, int w, int h) {
  char path[512];
  if (!dir) return 0;
  lv_refr_now(disp);
  snprintf(path, sizeof path, "%s/%dx%d-%s.ppm", dir, w, h, name);
  return write_ppm(path, rgb, w, h);
}

/* The screens of a round board as the DFR1221 draws them: always in development mode (its storage is not encrypted),
 * no cards from the network, and the no-network screen with the hint of a board whose setup network a five-second
 * hold opens. The setup screen is the owner's (16.12.2026): the code at the top, the password large under it, the
 * short lines under that, and its two items last, in the bottom of the circle: the way out first, the reset question
 * after it; the code's squares 4 px or more, so that a phone reads it from further away than the square's 3 px allowed.
 * Opening, closing and the note of a session that could not be opened are drawn by the board's own menu too. */
#define ROUND_QR_MODULE_MIN 4
/* ---- a second tap after leaving the board's own screen (spec/device.md 8.1, the guard of a committing button) ---- */

#define LEAVE_STATUS "{\"v\":1,\"company\":{\"name\":\"Örnek Bilişim A.Ş.\"},\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\"," \
                     "\"count\":7,\"revision\":\"0000000000000001\",\"items\":[]},\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0}," \
                     "\"fresh\":true,\"showNames\":true,\"generatedAt\":\"2026-12-01T09:15:30.123Z\",\"nextPollSeconds\":15}"

/* The real flow, driven to `want` (the company question, refused, or the reset question) as a device gets there. */
static int flow_to(sg_flow *f, sg_flow_tick *t, sg_screen want) {
  int i;
  sg_flow_view v;
  memset(t, 0, sizeof *t);
  t->now_s = 1000;
  t->mono_ms = 1000000;
  t->wall_unix = 1796119500u;
  t->clock_known = 1;
  t->net_up = 1;
  sg_flow_init(f, NULL, DEVICE_ID, want == SG_SCREEN_CONFIRM ? NULL : DEVICE_ID, flow_byte, NULL, 0);
  for (i = 0; i < 200; i++) {
    sg_job job = sg_flow_step(f, t);
    if (job == SG_JOB_STATUS) {
      sg_status_reply reply;
      sg_flow_result res;
      memset(&reply, 0, sizeof reply);
      memset(&res, 0, sizeof res);
      reply.transport = SG_TRANSPORT_OK;
      reply.http_status = want == SG_SCREEN_REFUSED ? 401 : 200;
      reply.body = want == SG_SCREEN_REFUSED ? NULL : LEAVE_STATUS;
      reply.body_len = reply.body ? strlen(reply.body) : 0;
      res.ok = 1;
      res.status = &reply;
      sg_flow_done(f, job, &res, t);
    } else if (job != SG_JOB_NONE) {
      sg_flow_result res;
      memset(&res, 0, sizeof res);
      res.ok = 1;
      sg_flow_done(f, job, &res, t);
    }
    sg_flow_view_get(f, t, &v);
    if (want == SG_SCREEN_RESET_CONFIRM && v.screen == SG_SCREEN_STATUS) return 1;
    if (v.screen == want) return 1;
    t->now_s += 15;
    t->mono_ms += 15000;
  }
  return 0;
}

/* Whether `in`, a press begun at `down_ms`, stepped on a copy of `f` at `tick`, commits anything (now, or for later). */
static int leave_commits(const sg_flow *f, const sg_flow_tick *tick, sg_input in, uint64_t down_ms) {
  static sg_flow copy;
  sg_flow_tick tap = *tick;
  sg_job job;
  memcpy(&copy, f, sizeof copy);
  tap.input = in;
  tap.input_down_ms = down_ms;
  tap.mono_ms = down_ms + 120u;
  job = sg_flow_step(&copy, &tap);
  return job == SG_JOB_WIPE_ALL || job == SG_JOB_STORE_CONFIRMED || job == SG_JOB_ERASE_PAIRING || copy.want_wipe ||
         copy.want_store_confirmed || copy.want_erase_pairing;
}

/* A tap on `box` of the board's own screen (a setup screen's "Cancel", a menu's "Close") takes it away; the flow's
 * screen comes back, new to the person (the cover ends). The boards step the flow before they draw, so the turn the
 * board's screen goes (the tap, a note whose time is over, a session that closed by itself) hands an input to a flow
 * whose screen is not on the glass yet; then the frame is drawn, and is on the glass a little later. A second press at
 * any point of that box, or the Enter key on either button, commits nothing on the company question, the refused
 * screen or the reset question (asked again from the setup screen's "Reset"): in that turn however late it began, while
 * the frame is not presented, and within the guard after it is. The same tap after the guard does commit somewhere: the
 * check can fail. */
static int leave_checks(const lv_area_t *box, sg_lang lang, const char *what, int w, int h, int *drawn) {
  static const sg_screen screens[3] = {SG_SCREEN_CONFIRM, SG_SCREEN_REFUSED, SG_SCREEN_RESET_CONFIRM};
  static const char *const names[3] = {"the company question", "refused", "the reset question"};
  static const char *const stages[3] = {"in the turn it came back", "before it was on the glass", "within the guard"};
  static sg_flow flow, look;
  int k, faults = 0;
  for (k = 0; k < 3; k++) {
    sg_flow_tick t;
    sg_flow_view v;
    sg_ui_frame frame;
    sg_input ins[64];
    unsigned char by_touch[64], by_key[64]; /* what made each of ins: a touch on the box, the Enter key */
    int32_t x, y;
    int n = 0, i, stage, focus;
    if (!flow_to(&flow, &t, screens[k])) {
      printf("THE FLOW DID NOT COME TO %s %dx%d %s\n", names[k], w, h, what);
      faults++;
      continue;
    }
    sg_flow_view_get(&flow, &t, &v);
    sg_flow_presented(&flow, t.mono_ms);
    /* The board's own screen in front, and taken away by the tap on `box`. */
    sg_flow_cover(&flow, 1);
    t.mono_ms += 3000;
    sg_flow_view_get(&flow, &t, &v);
    sg_flow_presented(&flow, t.mono_ms);
    sg_flow_cover(&flow, 0);
    if (screens[k] == SG_SCREEN_RESET_CONFIRM) sg_flow_ask_reset(&flow);
    t.mono_ms += 40;
    /* What the screen coming back will be, and what a press on it means, from a copy: the flow itself is not drawn. */
    memcpy(&look, &flow, sizeof look);
    sg_flow_view_get(&look, &t, &v);
    if (v.screen != screens[k]) {
      printf("THE FLOW SHOWS ANOTHER SCREEN THAN %s %dx%d %s\n", names[k], w, h, what);
      faults++;
      continue;
    }
    memset(&frame, 0, sizeof frame);
    frame.view = &v;
    frame.fingerprint = FP;
    frame.lang = lang;
    frame.dev_mode = 1;
    frame.wall_unix = t.wall_unix;
    sg_ui_draw(&frame);
    (*drawn)++;
    /* The keys first (Enter on either button), then every point of the box. */
    for (focus = 0; focus < 2; focus++) {
      int f = focus;
      sg_input in = sg_press_meaning(SG_RAW_SELECT, v.has_primary, v.has_secondary, 0, &f);
      if (in == SG_IN_NONE) continue;
      for (i = 0; i < n && ins[i] != in; i++) {
      }
      if (i == n) {
        ins[n] = in;
        by_touch[n] = 0;
        by_key[n++] = 0;
      }
      by_key[i] = 1;
    }
    for (y = box->y1; y <= box->y2; y++)
      for (x = box->x1; x <= box->x2; x++) {
        int f = 0;
        sg_input in = sg_press_meaning(SG_RAW_TOUCH, v.has_primary, v.has_secondary, sg_ui_button_at(x, y), &f);
        if (in == SG_IN_NONE) continue;
        for (i = 0; i < n && ins[i] != in; i++) {
        }
        if (i == n) {
          if (n == (int)(sizeof ins / sizeof ins[0])) continue;
          ins[n] = in;
          by_key[n] = 0;
          by_touch[n++] = 0;
        }
        by_touch[i] = 1;
      }
    for (stage = 0; stage < 3; stage++) {
      sg_flow_tick at = t;
      uint64_t down = t.mono_ms + 5000u;
      if (stage == 1) {
        /* Drawn: the board's step of this turn is over and the frame is on its way, slowly. */
        sg_flow_view_get(&flow, &t, &v);
        at.mono_ms = t.mono_ms + 5000u;
      } else if (stage == 2) {
        /* On the glass 300 ms after it was drawn: the guard counts from there. */
        sg_flow_presented(&flow, t.mono_ms + 300u);
        down = t.mono_ms + 300u + SG_FLOW_COMMIT_GUARD_MS - 1u;
      }
      for (i = 0; i < n; i++) {
        if (leave_commits(&flow, &at, ins[i], down)) {
          printf("A SECOND PRESS AFTER LEAVING COMMITS ON %s %s %dx%d %s: input %d\n", names[k], stages[stage], w, h, what, (int)ins[i]);
          faults++;
        }
        if (stage == 2 && leave_commits(&flow, &at, ins[i], t.mono_ms + 300u + SG_FLOW_COMMIT_GUARD_MS)) {
          if (by_touch[i]) leave_reach_touch++;
          if (by_key[i]) leave_reach_key++;
        }
      }
    }
  }
  return faults;
}

static int round_device_checks(lv_display_t *disp, uint8_t *rgb, int w, int h, const char *dir, int *drawn) {
  int faults = 0, lang;
  if (!round_now) return 0;
  for (lang = 0; lang < SG_LANG_COUNT; lang++) {
    sg_flow_view view;
    sg_ui_frame frame;
    char where[64], what[96], name[64], got[320];
    const char *ln = lang == SG_LANG_EN ? "en" : "tr";
    int k;
    for (k = 0; k < 6; k++) {
      /* 5: open again after a network that could not be joined, its longest first line. */
      static const char *const kinds[6] = {"no-network", "setup", "setup-opening", "setup-closing", "setup-unavailable", "setup-failed"};
      const int open = k == 1 || k == 5;
      lv_area_t reset_box = {0, 0, -1, -1}, cancel_box = {0, 0, -1, -1};
      unsigned choices;
      memset(&view, 0, sizeof view);
      view.screen = k ? SG_SCREEN_PAIRING : SG_SCREEN_NO_NETWORK;
      view.code = "ACDEFGHJ";
      view.remaining_s = 599;
      memset(&frame, 0, sizeof frame);
      frame.view = &view;
      frame.fingerprint = FP;
      frame.lang = (sg_lang)lang;
      frame.dev_mode = 1;
      frame.no_network_hint = SG_T_NO_NETWORK_SETUP_HINT;
      if (k) {
        /* The board's own menu (boards/dfrobot-dfr1221/main/setup_menu.c), as its loop asks for it: open, opening, closing
         * after the person closed it, and the note of a session that could not be opened. */
        static sg_setup_net_state st;
        sg_setup_screen screen;
        memset(&st, 0, sizeof st);
        memset(&screen, 0, sizeof screen);
        st.running = k != 4;
        st.phase = open ? SG_SETUP_NET_OPEN : k == 4 ? SG_SETUP_NET_UNAVAILABLE : SG_SETUP_NET_OPENING;
        snprintf(st.name, sizeof st.name, "SpaceGoat-W8MW");
        snprintf(st.password, sizeof st.password, "wmw8wmw8wmw8");
        st.left_s = 15u * 60u;
        st.failed = k == 5;
        screen.closing = k == 3;
        screen.note = k == 4 ? SG_SETUP_NET_UNAVAILABLE : SG_SETUP_NET_CLOSED;
        screen.offer = open || k == 2 ? SG_SETUP_OFFER_CANCEL_RESET : k == 4 ? SG_SETUP_OFFER_DISMISS : SG_SETUP_OFFER_NONE;
        frame.menu = sg_setup_menu((sg_lang)lang, &st, &screen);
      }
      sg_ui_draw(&frame);
      (*drawn)++;
      snprintf(name, sizeof name, "%s-device-%s", ln, kinds[k]);
      snprintf(what, sizeof what, "%s", name);
      if (sg_ui_overflowing(where, sizeof where)) {
        printf("DOES NOT FIT %dx%d %s: %s\n", w, h, what, where);
        faults++;
      }
      faults += round_checks(disp, what, w, h);
      faults += whole_checks(disp, what, w, h);
      faults += pixel_checks(disp, rgb, what, w, h);
      snprintf(got, sizeof got, "device-%s", kinds[k]);
      faults += letter_checks(what, got, w, h);
      /* What can be touched: close it first and the reset after it while it is opening or open, the note's close item,
       * and nothing while it closes, where nothing of the network is shown either. */
      choices = labels_named("choice", NULL, 0);
      if (k && choices != (open || k == 2 ? 2u : k == 4 ? 1u : 0u)) {
        printf("THE ROUND SETUP SCREEN OFFERS %u ITEMS %dx%d %s\n", choices, w, h, what);
        faults++;
      }
      if ((open || k == 2) && choices == 2) {
        lv_obj_t *item[2];
        lv_area_t first, second;
        char said[2][96];
        unsigned i;
        (void)labels_named("choice", item, 2);
        for (i = 0; i < 2; i++) snprintf(said[i], sizeof said[i], "%s", lv_label_get_text(item[i]));
        /* The whole of what a touch takes for "Reset": its button, not only its label. */
        lv_obj_get_coords(lv_obj_get_parent(item[strcmp(said[1], sg_text_of((sg_lang)lang, SG_T_SETUP_RESET)) == 0 ? 1 : 0]), &reset_box);
        /* And of "Cancel", by its text too. */
        for (i = 0; i < 2; i++)
          if (strcmp(said[i], sg_text_of((sg_lang)lang, SG_T_RESET_NO)) == 0) lv_obj_get_coords(lv_obj_get_parent(item[i]), &cancel_box);
        lv_obj_get_coords(item[0], &first);
        lv_obj_get_coords(item[1], &second);
        /* Side by side, "Reset" on the left, where the reset question has its "cancel" (checked below). */
        if (strcmp(said[0], sg_text_of((sg_lang)lang, SG_T_SETUP_RESET)) != 0 || strcmp(said[1], sg_text_of((sg_lang)lang, SG_T_RESET_NO)) != 0 ||
            !(first.x2 <= second.x1 && first.y1 < second.y2 && second.y1 < first.y2)) {
          printf("THE ROUND SETUP SCREEN'S ITEMS ARE NOT SIDE BY SIDE, RESET ON THE LEFT %dx%d %s: \"%s\", \"%s\"\n", w, h, what, said[0], said[1]);
          faults++;
        }
      }
      if (k == 3 && (count_of(disp, "qr") || count_of(disp, "secret") || !sg_ui_text_of("body", got, sizeof got) ||
                     strcmp(got, sg_text_of((sg_lang)lang, SG_T_SETUP_CLOSING)) != 0)) {
        printf("THE ROUND SETUP SCREEN SHOWS THE NETWORK WHILE IT CLOSES %dx%d %s\n", w, h, what);
        faults++;
      }
      if (!k && (!sg_ui_text_of("body", got, sizeof got) || strcmp(got, sg_text_of((sg_lang)lang, SG_T_NO_NETWORK_SETUP_HINT)) != 0)) {
        printf("THE NO-NETWORK SCREEN DOES NOT SAY HOW THIS BOARD GETS A NETWORK %dx%d %s: \"%s\"\n", w, h, what, got);
        faults++;
      }
      if (open) {
        lv_area_t qr, secret, whole, choice, banner, body, pair;
        lv_obj_t *code[1];
        int32_t module = 0;
        if (collect(sg_ui_root(), "qr", code, 1, 0) == 1) module = lv_obj_get_content_width(code[0]) / 33;
        if (top_of("qr", &qr) < 0 || top_of("secret", &secret) < 0 || top_of("whole", &whole) < 0 || top_of("choice", &choice) < 0 ||
            top_of("banner", &banner) < 0 || top_of("body", &body) < 0 || !(qr.y2 < secret.y1 && secret.y2 < whole.y1 && whole.y2 < body.y1 &&
            body.y2 < choice.y1 && banner.y2 < choice.y1) || abs(2 * qr.x1 + lv_area_get_width(&qr) - w) > 1 ||
            abs(2 * choice.x1 + (top_of("choices", &pair) < 0 ? lv_area_get_width(&choice) : lv_area_get_width(&pair)) - w) > 1) {
          printf("THE ROUND SETUP SCREEN IS NOT IN ITS ORDER %dx%d %s\n", w, h, what);
          faults++;
        }
        if (module < ROUND_QR_MODULE_MIN) {
          printf("THE ROUND SETUP CODE IS SMALL %dx%d %s: %d px a square\n", w, h, what, (int)module);
          faults++;
        }
      }
      if (write_frame(disp, rgb, dir, name, w, h)) faults++;
      if (reset_box.x2 >= reset_box.x1) {
        /* "Reset" asks the reset question, whose "erase" must not stand where "Reset" stood: a second tap there erases
         * nothing (spec/device.md section 8, "Every way into the reset question"). */
        int32_t x, y, hits = 0, hx = -1, hy = -1;
        memset(&view, 0, sizeof view);
        view.screen = SG_SCREEN_RESET_CONFIRM;
        view.remaining_s = -1;
        memset(&frame, 0, sizeof frame);
        frame.view = &view;
        frame.fingerprint = FP;
        frame.lang = (sg_lang)lang;
        frame.dev_mode = 1;
        sg_ui_draw(&frame);
        (*drawn)++;
        /* Every point of the Reset button against the erase button: their whole intersection, none. */
        for (y = reset_box.y1; y <= reset_box.y2; y++)
          for (x = reset_box.x1; x <= reset_box.x2; x++)
            if (sg_ui_button_at(x, y) == 2) {
              if (!hits++) {
                hx = x;
                hy = y;
              }
            }
        if (hits) {
          printf("A SECOND TAP ON THE SETUP SCREEN'S RESET ERASES %dx%d %s: %d points, the first (%d, %d)\n", w, h, what, (int)hits, (int)hx,
                 (int)hy);
          faults++;
        }
      }
      if (cancel_box.x2 >= cancel_box.x1) {
        /* "Cancel" leads back to what the flow shows once the setup network is off the screen. The setup network came up
         * over the reset question (a hold on it): the flow as the board's loop leaves it (turn_rule.c), drawn, and a
         * second tap where "Cancel" stood must erase nothing. */
        static sg_flow flow;
        sg_flow_tick tick;
        int32_t x, y, hits = 0, hx = -1, hy = -1;
        memset(&tick, 0, sizeof tick);
        tick.now_s = 1000;
        tick.wall_unix = 1796120100u;
        tick.clock_known = 1;
        tick.net_up = 1;
        sg_flow_init(&flow, NULL, DEVICE_ID, DEVICE_ID, flow_byte, NULL, 0);
        sg_flow_ask_reset(&flow);
        sg_turn_setup_took_screen(&flow, false, true);
        sg_flow_view_get(&flow, &tick, &view);
        memset(&frame, 0, sizeof frame);
        frame.view = &view;
        frame.fingerprint = FP;
        frame.lang = (sg_lang)lang;
        frame.dev_mode = 1;
        frame.no_network_hint = SG_T_NO_NETWORK_SETUP_HINT;
        sg_ui_draw(&frame);
        (*drawn)++;
        for (y = cancel_box.y1; y <= cancel_box.y2; y++)
          for (x = cancel_box.x1; x <= cancel_box.x2; x++)
            if (view.screen == SG_SCREEN_RESET_CONFIRM && sg_ui_button_at(x, y) == 2) {
              if (!hits++) {
                hx = x;
                hy = y;
              }
            }
        if (view.screen == SG_SCREEN_RESET_CONFIRM || hits) {
          printf("CANCEL ON THE SETUP SCREEN LEADS BACK TO ERASE %dx%d %s: %d points under it erase, the first (%d, %d)\n", w, h, what, (int)hits,
                 (int)hx, (int)hy);
          faults++;
        }
        /* And whatever question the flow shows then, a second tap on Cancel's spot commits nothing within the guard. */
        faults += leave_checks(&cancel_box, (sg_lang)lang, what, w, h, drawn);
      }
    }
  }
  return faults;
}

#define VIEW_T 4.25f
/* The most a body's mark may move in 100 ms, in pixels: as far as a body on the outside of its orbit goes in that time
 * at 1024x768, and a little. */
#define MARK_STEP 8u

/* Defined with the checks that read them, below. */
enum { HUE_NONE, HUE_GREEN, HUE_AMBER, HUE_RED, HUE_BLUE, HUE_OTHER, HUE_COUNT };
static int hue_of(const uint8_t *p);
static int intersect(const lv_area_t *a, const lv_area_t *b);
static void join(lv_area_t *a, const lv_area_t *b);

/* ---- a round display: every view is a dial (view_draw.c, "a round display: the dial") ---- */

/* Whether the views were told to show the development "!" (sg_view_set_dev_mark): what the dial must then show. */
static int dev_mark_now;
static void set_dev_mark(int on) {
  dev_mark_now = on;
  sg_view_set_dev_mark(on);
}

/* 1 when anything on the screen was made to give way ("-cut"). */
static int any_cut(lv_obj_t *obj) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  const char *own = lv_obj_get_user_data(obj);
  size_t len = own ? strlen(own) : 0;
  if (len > 4 && strcmp(own + len - 4, "-cut") == 0) return 1;
  for (i = 0; i < n; i++)
    if (any_cut(lv_obj_get_child(obj, (int32_t)i))) return 1;
  return 0;
}

/* The parts of a dial that must never cover one another, each its own box: every bar, name and value too, so that a
 * name running into its neighbour's bar is seen. A bar's fill stands inside its bar and is not one of them. */
#define DIAL_PARTS (12 + 3 * SG_SHAPE_LABELS_MAX)
static unsigned dial_parts(lv_area_t *box, const char **name) {
  static const char *const parts[] = {"dot", "dev-mark", "notice", "eyebrow", "number", "line", "small", "progress", "bar", "list-name", "list-value"};
  lv_obj_t *found[DIAL_PARTS];
  unsigned n = 0, k, j, got;
  for (k = 0; k < sizeof parts / sizeof parts[0]; k++) {
    got = collect(sg_ui_root(), parts[k], found, DIAL_PARTS, 0);
    for (j = 0; j < got && j < DIAL_PARTS && n < DIAL_PARTS; j++) {
      lv_obj_get_coords(found[j], &box[n]);
      name[n++] = parts[k];
    }
  }
  return n;
}

/* The gauge's annulus on a circle 360 across: radius 141 to 154, from 139 degrees 263 round (clockwise from three
 * o'clock), that is everywhere but the foot where the pills stand. */
static int on_gauge(int x, int y, int w, int h) {
  const double side = w < h ? w : h, dx = x + 0.5 - w / 2.0, dy = y + 0.5 - h / 2.0, d = sqrt(dx * dx + dy * dy);
  double deg = atan2(dy, dx) * 180.0 / 3.14159265358979;
  if (deg < 0) deg += 360.0;
  return d >= 141.0 * side / 360.0 && d <= 154.0 * side / 360.0 && (deg >= 139.0 || deg <= 42.0);
}

/* The hue a view is drawn in where its gauge carries no fill (spec/device.md 10.3): blue for a local view, its tone for
 * a service view; HUE_NONE when it has no tone of a level. */
static int tone_hue(sg_tone tone);
static int fill_hue(sg_tone tone, unsigned fill);
static int own_hue(const sg_view *v) {
  if (v->source == SG_VIEW_LOCAL) return HUE_BLUE;
  if (v->tone == SG_TONE_CALM || v->tone == SG_TONE_ATTENTION || v->tone == SG_TONE_CRITICAL) return tone_hue(v->tone);
  return HUE_NONE;
}

/* The emphasised part of the view's line, as bytes. */
static void mark_text(const sg_view *v, char *out, size_t cap) {
  size_t i, a = 0, b = 0, o = 0;
  unsigned cp = 0;
  for (i = 0;; i++) {
    if (!v->line[i] || ((unsigned char)v->line[i] & 0xc0) != 0x80) {
      if (cp == v->mark_start) a = i;
      if (cp == (unsigned)v->mark_start + v->mark_len) b = i;
      if (!v->line[i]) break;
      cp++;
    }
  }
  if (!v->mark_len || b < a) b = a;
  for (i = a; i < b && o + 1 < cap; i++) out[o++] = v->line[i];
  out[o] = 0;
}

/* 1 when the emphasis is only part of a number: a digit, or a comma or a full stop with a digit beyond it, touches it
 * on either side ("*%15*,5", "1,*5%*", "*1*5"), or a sign of it left outside: a minus, a plus or a percent sign
 * before it, a percent sign after it ("-*5* °C", "%*40*", "*12*% used"). */
static int mark_inside_number(const sg_view *v) {
  size_t i, a = 0, b = 0;
  unsigned cp = 0;
  const char *l = v->line;
  for (i = 0;; i++) {
    if (!l[i] || ((unsigned char)l[i] & 0xc0) != 0x80) {
      if (cp == v->mark_start) a = i;
      if (cp == (unsigned)v->mark_start + v->mark_len) b = i;
      if (!l[i]) break;
      cp++;
    }
  }
  if (!v->mark_len || b <= a) return 0;
  if (a && (l[a - 1] == '-' || l[a - 1] == '+' || l[a - 1] == '%')) return 1;
  /* After it: a percent sign or a plus ("*12*% used", "*12*+ users"), or a dash that opens a range
   * ("*5*-10 minutes"): the mark is one end of a number or of a range, not the number. */
  if (l[b] == '%' || l[b] == '+' || (l[b] == '-' && l[b + 1] >= '0' && l[b + 1] <= '9')) return 1;
#define DIGIT(c) ((c) >= '0' && (c) <= '9')
  if (a && (DIGIT(l[a - 1]) || ((l[a - 1] == ',' || l[a - 1] == '.') && a > 1 && DIGIT(l[a - 2])))) return 1;
  if (DIGIT(l[b]) || ((l[b] == ',' || l[b] == '.') && DIGIT(l[b + 1]))) return 1;
#undef DIGIT
  return 0;
}

/* The number a dial must draw in its large digits, worked out from the view and not from the drawer: a ring's or a
 * stream's fill with its sign where the language puts it; else an emphasis that is a number; else, for the status, the
 * count its sentence holds. "" when it has none of at most four digits. */
static void expected_number(const sg_view *v, int lang, char *out, size_t cap) {
  char mark[64];
  size_t i, o = 0;
  int digits = 0, ok = 1;
  out[0] = 0;
  if (v->shape.kind == SG_SHAPE_RING || v->shape.kind == SG_SHAPE_STREAM) {
    if (lang == SG_LANG_TR) snprintf(out, cap, "%%%u", (unsigned)v->shape.fill);
    else snprintf(out, cap, "%u%%", (unsigned)v->shape.fill);
    return;
  }
  if (v->shape.kind == SG_SHAPE_BODIES || v->shape.kind == SG_SHAPE_CONSTELLATION) return;
  /* An emphasis that is only part of a number is not the number. */
  if (mark_inside_number(v)) mark[0] = 0;
  else mark_text(v, mark, sizeof mark);
  for (i = 0; mark[i]; i++) {
    const char c = mark[i];
    if (c >= '0' && c <= '9') digits++;
    else if (c == ' ' && (i == 0 || !mark[i + 1])) continue;
    else if (c != '%' && c != '+' && c != '.' && c != ',') ok = 0;
    if (o + 1 < cap) out[o++] = c;
  }
  out[o] = 0;
  if (ok && digits >= 1 && digits <= 4) return;
  out[0] = 0;
  if (v->shape.kind != SG_SHAPE_SPHERE) return;
  for (i = 0; v->line[i] && !(v->line[i] >= '0' && v->line[i] <= '9'); i++) {
  }
  for (o = 0, digits = 0; v->line[i] >= '0' && v->line[i] <= '9' && o + 1 < cap; i++, digits++) out[o++] = v->line[i];
  out[o] = 0;
  if (digits > 4) out[0] = 0;
  /* A whole number only: "15" of "15.5" is not one. */
  if ((v->line[i] == '.' || v->line[i] == ',') && v->line[i + 1] >= '0' && v->line[i + 1] <= '9') out[0] = 0;
}

/* Whether a sign of the large number is drawn at `at` (in the cell's units from its top left at x, y), within a pixel:
 * anything brighter than the dial's ground, in the ink or the view's colour. */
static int sign_lit(const uint8_t *rgb, int w, float x, float y, float k, float ax, float ay) {
  const int px = (int)lroundf(x + ax * k), py = (int)lroundf(y + ay * k);
  int dx, dy;
  for (dy = -1; dy <= 1; dy++)
    for (dx = -1; dx <= 1; dx++) {
      const uint8_t *p = rgb + 3 * ((py + dy) * w + px + dx);
      if (p[0] > 110 || p[1] > 110 || p[2] > 110) return 1;
    }
  return 0;
}

/* The characters the large number on the screen shows, read from its pixels: each digit by its seven segments (Maylo's
 * cell, 36 by 55, 40 apart, scaled to the box), against `want`'s widths for the signs between them, and each sign by
 * the pixels only it lights (a full stop: its square at the foot and nothing above; a comma: its higher square and its
 * tail to the foot; a percent sign: its two rings and the
 * middle of its stroke; a plus: where its two bars cross). 1 when every digit of `want` is drawn with exactly its
 * segments and every sign is drawn; a sign that is not is seen as '?'. */
static int digits_drawn(const uint8_t *rgb, int w, const lv_area_t *box, const char *want, char *seen, size_t cap) {
  static const uint8_t seven_bits[10] = {0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f};
  /* The middle of each segment in the cell: top, upper right, lower right, bottom, lower left, upper left, middle. */
  static const float at[7][2] = {{18, 2.5f}, {32.5f, 15}, {32.5f, 40}, {18, 52.5f}, {3.5f, 40}, {3.5f, 15}, {18, 27.5f}};
  const float k = (float)(lv_area_get_height(box) - 1) / 55.0f;
  float x = (float)box->x1;
  size_t i, o = 0;
  int all = 1;
  for (i = 0; want[i]; i++) {
    const char c = want[i];
    float gw = c >= '0' && c <= '9' ? 36 : c == '%' ? 24 : c == '+' ? 30 : 9;
    if (c >= '0' && c <= '9') {
      unsigned bits = 0, b, d;
      for (b = 0; b < 7; b++) {
        const int px = (int)lroundf(x + at[b][0] * k), py = (int)lroundf((float)box->y1 + at[b][1] * k);
        int dx, dy, lit = 0;
        for (dy = -1; dy <= 1; dy++)
          for (dx = -1; dx <= 1; dx++) {
            const uint8_t *p = rgb + 3 * ((py + dy) * w + px + dx);
            if (p[0] > 150 && p[1] > 150 && p[2] > 150) lit = 1;
          }
        if (lit) bits |= 1u << b;
      }
      for (d = 0; d < 10 && seven_bits[d] != bits; d++) {
      }
      if (d == 10 || (char)('0' + d) != c) all = 0;
      if (o + 1 < cap) seen[o++] = d < 10 ? (char)('0' + d) : '?';
    } else {
      const float y = (float)box->y1;
      int lit;
      if (c == '%') lit = sign_lit(rgb, w, x, y, k, 2.5f, 22.5f) && sign_lit(rgb, w, x, y, k, 21.5f, 41.5f) && sign_lit(rgb, w, x, y, k, 12, 31.5f);
      else if (c == '+') lit = sign_lit(rgb, w, x, y, k, 15, 27.5f) && sign_lit(rgb, w, x, y, k, 15, 19.5f) && sign_lit(rgb, w, x, y, k, 7, 27.5f);
      /* A full stop is a square at the foot and nothing above it; a comma has its square higher, and a tail to the
       * foot: the two are told apart. */
      else if (c == ',') lit = sign_lit(rgb, w, x, y, k, 4.5f, 45.5f) && sign_lit(rgb, w, x, y, k, 4.5f, 53.0f);
      else lit = sign_lit(rgb, w, x, y, k, 4.5f, 52.5f) && !sign_lit(rgb, w, x, y, k, 4.5f, 45.5f);
      if (!lit) all = 0;
      if (o + 1 < cap) seen[o++] = lit ? c : '?';
    }
    x += (gw + 4) * k;
  }
  seen[o] = 0;
  return all;
}

/* The pixels of the gauge's ring (radius 141 to 154 on a circle 360 across), counted by hue. */
static void ring_hues(const uint8_t *rgb, int w, int h, unsigned *n) {
  const double side = w < h ? w : h, r1 = 141.0 * side / 360.0, r2 = 154.0 * side / 360.0;
  int x, y;
  memset(n, 0, HUE_COUNT * sizeof *n);
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) {
      const double dx = x + 0.5 - w / 2.0, dy = y + 0.5 - h / 2.0, d = sqrt(dx * dx + dy * dy);
      if (d >= r1 && d <= r2) n[hue_of(rgb + 3 * (y * w + x))]++;
    }
}

/* The same ring's pixels as count_hues reads them (neutral, blue). */
static void ring_count(const uint8_t *rgb, int w, int h, int floor, hues *c) {
  const double side = w < h ? w : h, r1 = 141.0 * side / 360.0, r2 = 154.0 * side / 360.0;
  int x, y;
  for (y = 0; y < h; y++)
    for (x = 0; x < w; x++) {
      const double dx = x + 0.5 - w / 2.0, dy = y + 0.5 - h / 2.0, d = sqrt(dx * dx + dy * dy);
      if (d >= r1 && d <= r2) {
        const lv_area_t a = {x, y, x, y};
        count_hues(rgb, w, h, &a, floor, c);
      }
    }
}

/* Draws `v` as a dial and checks it:
 * - everything fits, inside the circle, and nothing reaches past it in pixels;
 * - the status dot stands in the circle's upper left quarter;
 * - the title, and the line or the number, are there; the status view says its whole sentence, which says the level
 *   in words;
 * - bodies and nodes each have their bar, name and value;
 * - the development "!" is there exactly when it was asked for;
 * - a pill for every view of the turn, none for one;
 * - nothing is cut where the view's texts are not at their longest (no density drop past what fits whole);
 * - no two parts cover one another (a notice of 9.5 never runs into the digits). */
static int check_dial(lv_display_t *disp, const sg_view *v, sg_level level, unsigned count, const char *what, int w, int h, int lang) {
  int failures = 0;
  char where[64], got[400];
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  const unsigned n_labels = sg_shape_labels(v, VIEW_T, labels);
  const int may_cut = strstr(what, "longest") || strstr(what, "notice") || strstr(what, "widest");
  lv_area_t box[DIAL_PARTS];
  const char *names[DIAL_PARTS];
  unsigned n, a, b, segs;
  lv_obj_t *dot[1];
  (void)level;
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  if (sg_ui_overflowing(where, sizeof where)) {
    printf("DOES NOT FIT %dx%d %s view %s: %s\n", w, h, lang == SG_LANG_EN ? "en" : "tr", what, where);
    failures++;
  }
  failures += round_checks(disp, what, w, h);
  failures += pixel_checks(disp, rgb_now, what, w, h);
  failures += letter_checks(what, "view", w, h);
  if (collect(sg_ui_root(), "dot", dot, 1, 0) != 1) {
    printf("A DIAL WITHOUT ITS STATUS DOT %dx%d %s\n", w, h, what);
    failures++;
  } else {
    lv_area_t d;
    lv_obj_get_coords(dot[0], &d);
    if (d.x2 >= w / 2 || d.y2 >= h / 2) {
      printf("THE DOT IS NOT IN THE CIRCLE'S UPPER LEFT %dx%d %s: %d,%d-%d,%d\n", w, h, what, (int)d.x1, (int)d.y1, (int)d.x2, (int)d.y2);
      failures++;
    }
  }
  if (!sg_ui_has("eyebrow")) {
    printf("A DIAL WITHOUT ITS TITLE %dx%d %s\n", w, h, what);
    failures++;
  }
  if ((sg_ui_has("dev-mark") != 0) != (dev_mark_now != 0)) {
    printf("THE DEVELOPMENT MARK IS %s %dx%d %s\n", dev_mark_now ? "MISSING" : "THERE UNASKED", w, h, what);
    failures++;
  }
  /* The line: the view's own, or what is left of it beside the number; and the status's always whole. */
  {
    int have = sg_ui_text_of("line", got, sizeof got);
    char *nb;
    while (have && (nb = strstr(got, "\xC2\xA0")) != NULL) {
      *nb = ' ';
      memmove(nb + 1, nb + 2, strlen(nb + 2) + 1);
    }
    if (!have && !sg_ui_has("number")) {
      printf("A DIAL SAYS NOTHING %dx%d %s\n", w, h, what);
      failures++;
    } else if (!have && strcmp(v->id, SG_VIEW_STATUS_ID) == 0) {
      /* The status says its level in words: its sentence is always there, under the number too. */
      printf("THE STATUS DIAL DOES NOT SAY ITS LEVEL %dx%d %s\n", w, h, what);
      failures++;
    } else if (have && count_of(disp, "line-cut") == 0 && strcmp(got, v->line) != 0 &&
               (strcmp(v->id, SG_VIEW_STATUS_ID) == 0 || !sg_ui_has("number") || !strstr(v->line, got))) {
      /* Beside a number the line may lose its emphasised number and keep its words in order; the status may not. */
      int in_order = 1;
      const char *at = v->line;
      char copy[400], *word, *save_ptr = NULL;
      snprintf(copy, sizeof copy, "%s", got);
      for (word = strtok_r(copy, " ", &save_ptr); word && in_order; word = strtok_r(NULL, " ", &save_ptr)) {
        const char *hit = strstr(at, word);
        if (!hit) in_order = 0;
        else at = hit + strlen(word);
      }
      if (strcmp(v->id, SG_VIEW_STATUS_ID) == 0 || !sg_ui_has("number") || !in_order) {
        printf("THE LINE IS NOT THE VIEW'S %dx%d %s: \"%s\"\n", w, h, what, got);
        failures++;
      }
    }
  }
  if (v->shape.kind == SG_SHAPE_BODIES || v->shape.kind == SG_SHAPE_CONSTELLATION) {
    if (count_of(disp, "list-name") != n_labels || count_of(disp, "list-value") != n_labels || count_of(disp, "bar") != n_labels) {
      printf("A DIAL'S BARS ARE NOT ALL SHOWN %dx%d %s: %u names, %u bars of %u\n", w, h, what, count_of(disp, "list-name"), count_of(disp, "bar"),
             n_labels);
      failures++;
    }
  }
  segs = count_of(disp, "segment");
  if ((count >= 2) != (sg_ui_has("progress") != 0) || segs != (count >= 2 ? count : 0)) {
    printf("THE PILLS ARE WRONG %dx%d %s: %u pills for %u\n", w, h, what, segs, count);
    failures++;
  }
  if (!may_cut && any_cut(sg_ui_root())) {
    printf("A DIAL GAVE WAY %dx%d %s: something is cut\n", w, h, what);
    failures++;
  }
  /* The "!" says "!". */
  if (dev_mark_now && (!sg_ui_text_of("dev-mark-sign", got, sizeof got) || strcmp(got, "!") != 0)) {
    printf("THE DEVELOPMENT MARK DOES NOT SAY ! %dx%d %s\n", w, h, what);
    failures++;
  }
  /* Nothing stands on the gauge: every part's box is clear of its annulus. */
  {
    lv_obj_t *root = sg_ui_root();
    uint32_t c, kids = lv_obj_get_child_count(root);
    for (c = 0; c < kids; c++) {
      lv_obj_t *part = lv_obj_get_child(root, (int32_t)c);
      const char *own = lv_obj_get_user_data(part);
      lv_area_t pa;
      int x, y, hit = 0;
      lv_obj_get_coords(part, &pa);
      for (y = pa.y1 < 0 ? 0 : pa.y1; y <= pa.y2 && y < h && !hit; y++)
        for (x = pa.x1 < 0 ? 0 : pa.x1; x <= pa.x2 && x < w && !hit; x++) hit = on_gauge(x, y, w, h);
      if (hit) {
        printf("A PART OF A DIAL STANDS ON ITS GAUGE %dx%d %s: %s %d,%d-%d,%d\n", w, h, what, own ? own : "?", (int)pa.x1, (int)pa.y1, (int)pa.x2,
               (int)pa.y2);
        failures++;
      }
    }
  }
  /* A view whose gauge carries no fill (a horizon, bodies) still shows its own colour, on a thin edge ring. */
  if ((v->shape.kind == SG_SHAPE_HORIZON || v->shape.kind == SG_SHAPE_BODIES) && own_hue(v) != HUE_NONE) {
    unsigned ring[HUE_COUNT];
    ring_hues(rgb_now, w, h, ring);
    if (ring[own_hue(v)] < 12) {
      printf("A DIAL DOES NOT SHOW ITS VIEW'S COLOUR %dx%d %s: %u pixels of it on the edge\n", w, h, what, ring[own_hue(v)]);
      failures++;
    }
  }
  /* A fill gauge is lit as far as its fill, in its colour: read along the gauge's middle, degree by degree. */
  if ((v->shape.kind == SG_SHAPE_RING || v->shape.kind == SG_SHAPE_STREAM) && own_hue(v) != HUE_NONE) {
    const int want_hue = v->source == SG_VIEW_LOCAL ? HUE_BLUE : fill_hue(v->tone, v->shape.fill);
    const double side = w < h ? w : h, r = 147.5 * side / 360.0;
    unsigned lit = 0, steps = 0;
    double deg;
    for (deg = 139.0; deg < 139.0 + 263.0; deg += 0.5, steps++) {
      const int x = (int)floor(w / 2.0 + cos(deg * 3.14159265358979 / 180.0) * r), y = (int)floor(h / 2.0 + sin(deg * 3.14159265358979 / 180.0) * r);
      if (hue_of(rgb_now + 3 * (y * w + x)) == want_hue) lit++;
    }
    if (fabs((double)lit / steps - v->shape.fill / 100.0) > 0.03) {
      printf("A DIAL'S GAUGE IS NOT LIT AS FAR AS ITS FILL %dx%d %s: %.0f%% lit for %u\n", w, h, what, 100.0 * lit / steps, (unsigned)v->shape.fill);
      failures++;
    }
  }
  /* The large digits are the number the view holds, read from the pixels; and a line beside them drops its emphasis
   * only when the emphasis is that same number, sign and decimals and all. */
  {
    char want[24], seen[24], mark[64];
    lv_obj_t *num[1];
    expected_number(v, lang, want, sizeof want);
    {
      const int numbers = count_of(disp, "number");
      if (numbers != (want[0] ? 1 : 0)) {
        printf("A DIAL HAS %d NUMBERS %dx%d %s for \"%s\"\n", numbers, w, h, what, want);
        failures++;
      }
    }
    if (collect(sg_ui_root(), "number", num, 1, 0) == 1) {
      lv_area_t na;
      lv_obj_get_coords(num[0], &na);
      if (!want[0] || !digits_drawn(rgb_now, w, &na, want, seen, sizeof seen)) {
        printf("A DIAL DRAWS THE WRONG NUMBER %dx%d %s: \"%s\" for \"%s\"\n", w, h, what, want[0] ? seen : "?", want);
        failures++;
      }
    }
    mark_text(v, mark, sizeof mark);
    if (sg_ui_text_of("line", got, sizeof got)) {
      char *nb;
      while ((nb = strstr(got, "\xC2\xA0")) != NULL) {
        *nb = ' ';
        memmove(nb + 1, nb + 2, strlen(nb + 2) + 1);
      }
    } else {
      got[0] = 0;
    }
    if (got[0] && v->mark_len && count_of(disp, "line-cut") == 0 && strcmp(got, v->line) != 0) {
      char trimmed[64];
      size_t a0 = 0, b0 = strlen(mark);
      while (mark[a0] == ' ') a0++;
      while (b0 > a0 && mark[b0 - 1] == ' ') b0--;
      snprintf(trimmed, sizeof trimmed, "%.*s", (int)(b0 - a0), mark + a0);
      if (strcmp(trimmed, want) != 0) {
        printf("A DIAL DROPS AN EMPHASIS THAT IS NOT ITS NUMBER %dx%d %s: \"%s\" under \"%s\"\n", w, h, what, got, want);
        failures++;
      } else if (mark_inside_number(v)) {
        printf("A DIAL DROPS PART OF A NUMBER %dx%d %s: \"%s\" under \"%s\"\n", w, h, what, got, want);
        failures++;
      }
    }
  }
  /* Under the digits the line takes two lines at most: a longer one goes to smaller letters, and is cut only when the
   * smallest cannot hold it. */
  if (sg_ui_has("number")) {
    lv_area_t la;
    lv_obj_t *line = the_one(disp, "line", &la);
    if (line) {
      const int32_t lines = lv_spangroup_get_expand_height(line, lv_obj_get_content_width(line)) / lv_font_get_line_height(lv_obj_get_style_text_font(line, 0));
      if (lines > 2) {
        printf("A LINE UNDER THE DIGITS TAKES %d LINES %dx%d %s\n", (int)lines, w, h, what);
        failures++;
      }
    }
  }
  n = dial_parts(box, names);
  for (a = 0; a < n; a++)
    for (b = a + 1; b < n; b++)
      if (intersect(&box[a], &box[b])) {
        printf("TWO PARTS OF A DIAL OVERLAP %dx%d %s: %s %d,%d-%d,%d and %s %d,%d-%d,%d\n", w, h, what, names[a], (int)box[a].x1, (int)box[a].y1,
               (int)box[a].x2, (int)box[a].y2, names[b], (int)box[b].x1, (int)box[b].y1, (int)box[b].x2, (int)box[b].y2);
        failures++;
      }
  return failures;
}

/* Draws `v` and checks it: everything fits, and every part it has is on the screen. */
static int check_view(lv_display_t *disp, const sg_view *v, sg_level level, const char *company, unsigned count, const char *what, int w, int h,
                      int lang, int *drawn) {
  int failures = 0;
  char where[64], got[400];
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  unsigned n_labels = sg_shape_labels(v, VIEW_T, labels), segs;
  static const char *const always[] = {"cloud", "dot", "company", "eyebrow", "line"};
  size_t i;
  sg_view_draw(v, level, company, VIEW_T, 300, count ? count - 1 : 0, count);
  (*drawn)++;
  if (round_now) return check_dial(disp, v, level, count, what, w, h, lang);
  if (sg_ui_overflowing(where, sizeof where)) {
    printf("DOES NOT FIT %dx%d %s view %s: %s\n", w, h, lang == SG_LANG_EN ? "en" : "tr", what, where);
    failures++;
  }
  failures += round_checks(disp, what, w, h);
  failures += pixel_checks(disp, rgb_now, what, w, h);
  if (round_now) {
    /* The level dot stands in the circle's upper left quarter (design, item 6). */
    lv_obj_t *dot[1];
    lv_area_t a;
    if (collect(sg_ui_root(), "dot", dot, 1, 0) == 1) {
      lv_obj_get_coords(dot[0], &a);
      if (a.x2 >= w / 2 || a.y2 >= h / 2) {
        printf("THE DOT IS NOT IN THE CIRCLE'S UPPER LEFT %dx%d %s: %d,%d-%d,%d\n", w, h, what, (int)a.x1, (int)a.y1, (int)a.x2, (int)a.y2);
        failures++;
      }
    }
  }
  for (i = 0; i < sizeof always / sizeof always[0]; i++) {
    if (!sg_ui_has(always[i])) {
      printf("A VIEW WITHOUT ITS %s %dx%d %s\n", always[i], w, h, what);
      failures++;
    }
  }
  if ((v->more[0] != 0) != (sg_ui_has("more") != 0)) {
    printf("A VIEW'S MORE IS NOT SHOWN %dx%d %s\n", w, h, what);
    failures++;
  }
  if (count_of(disp, "figure-value") != v->figure_count || count_of(disp, "figure-label") != v->figure_count) {
    printf("A VIEW'S FIGURES ARE NOT ALL SHOWN %dx%d %s\n", w, h, what);
    failures++;
  }
  if (count_of(disp, "list-name") != n_labels || count_of(disp, "list-value") != n_labels || count_of(disp, "list-mark") != n_labels ||
      count_of(disp, "shape-mark") != n_labels) {
    printf("A SHAPE'S NAMES ARE NOT ALL SHOWN %dx%d %s: %u of %u\n", w, h, what, count_of(disp, "list-name"), n_labels);
    failures++;
  }
  segs = count_of(disp, "segment");
  if ((count >= 2) != (sg_ui_has("progress") != 0) || segs != (count >= 2 ? count : 0)) {
    printf("THE PROGRESS BAR IS WRONG %dx%d %s: %u segments for %u\n", w, h, what, segs, count);
    failures++;
  }
  /* The line as it is drawn: the view's own, without the marks (cut only when it had to give way). */
  /* A space the drawer made unbreakable is still the view's space. */
  {
    int have = sg_ui_text_of("line", got, sizeof got);
    char *nb;
    while (have && (nb = strstr(got, "\xC2\xA0")) != NULL) {
      *nb = ' ';
      memmove(nb + 1, nb + 2, strlen(nb + 2) + 1);
    }
    if (!have || (count_of(disp, "line-cut") == 0 && strcmp(got, v->line) != 0)) {
      printf("THE LINE IS NOT THE VIEW'S %dx%d %s: \"%s\"\n", w, h, what, got);
      failures++;
    }
  }
  return failures;
}

static void status_of(sg_status *s, sg_level level, sg_label label, uint32_t count, unsigned items) {
  unsigned i;
  memset(s, 0, sizeof *s);
  s->have = 1;
  s->confirmed = 1;
  s->view = SG_SVIEW_STATUS;
  snprintf(s->body.company, sizeof s->body.company, "%s", "Example Ltd");
  s->body.level = level;
  s->body.label = label;
  s->body.count = count;
  s->body.fresh = 1;
  s->body.show_names = 1;
  s->body.total = 4294967295u;
  s->body.reachable = 4294967294u;
  s->body.item_count = (uint8_t)items;
  for (i = 0; i < items; i++) {
    s->body.items[i].kind = (sg_kind)(i % 5);
    wide(s->body.items[i].name, sizeof s->body.items[i].name, SG_ITEM_NAME_POINTS, i % 2 ? 0 : 6);
    s->body.items[i].since_unix = 1;
  }
}

static int view_checks(lv_display_t *disp, uint8_t *rgb, int w, int h, const char *dir, int *drawn) {
  int failures = 0, lang;
  for (lang = 0; lang < SG_LANG_COUNT; lang++) {
    sg_view views[16], v;
    size_t n, i;
    char name[96];
    unsigned amber, red;
    lv_obj_t *dot;
    lv_area_t dot_area;
    sg_view_set_lang((sg_lang)lang);
    sg_view_forget();
    n = shape_views(views, lang);
    for (i = 0; i < n; i++) {
      snprintf(name, sizeof name, "view-%s-%.24s", lang == SG_LANG_EN ? "en" : "tr", views[i].id);
      sg_view_forget();
      failures += check_view(disp, &views[i], SG_LEVEL_CALM, "Example Ltd", 4, name, w, h, lang, drawn);
      lv_refr_now(disp);
      save(dir, name, rgb, w, h);
    }
    /* On a round display a development build marks every view with a "!" (the sentence itself is in the menu): every
     * view again with it, and none without (above). */
    if (round_now) {
      set_dev_mark(1);
      for (i = 0; i < n; i++) {
        snprintf(name, sizeof name, "view-%s-dev-%.24s", lang == SG_LANG_EN ? "en" : "tr", views[i].id);
        sg_view_forget();
        failures += check_view(disp, &views[i], SG_LEVEL_CALM, "Example Ltd", 4, name, w, h, lang, drawn);
        lv_refr_now(disp);
        if (i == 0) save(dir, name, rgb, w, h);
      }
      set_dev_mark(0);
    }
    /* The longest texts everywhere, in words and in one solid run, and the longest company. */
    for (i = 0; i < 4; i++) {
      v = longest_view(i % 2 ? SG_SHAPE_CONSTELLATION : SG_SHAPE_BODIES, i < 2 ? 5 : 0);
      snprintf(name, sizeof name, "view-%s-longest-%u", lang == SG_LANG_EN ? "en" : "tr", (unsigned)i);
      sg_view_forget();
      failures += check_view(disp, &v, SG_LEVEL_DECISION_PENDING, LONG_NAME, SG_VIEW_SEGMENTS_MAX, name, w, h, lang, drawn);
      lv_refr_now(disp);
      save(dir, name, rgb, w, h);
    }
    /* The board's own lines (spec/device.md 9.5: every screen says that cards from the network are on), each and
     * both, over the longest views and the status: each one whole, on a line of its own, and nothing else pushed off
     * the screen. */
    {
      const char *dev = sg_text_of((sg_lang)lang, SG_T_DEV_MODE), *net = sg_text_of((sg_lang)lang, SG_T_NET_BADGE);
      const char *pairs[3][2] = {{dev, NULL}, {NULL, net}, {dev, net}};
      unsigned p, k, j, want;
      /* On a round display also a status of a few digits and a ring, whose number is drawn big: two notices never run
       * into the digits (check_dial). */
      const unsigned kinds = round_now ? 5 : 3;
      for (p = 0; p < 3; p++) {
        for (k = 0; k < kinds; k++) {
          lv_obj_t *found[3];
          const char *expect[2];
          sg_status s;
          if (k < 2) v = longest_view(k ? SG_SHAPE_CONSTELLATION : SG_SHAPE_BODIES, 5);
          else if (k == 4) {
            v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
            v.shape.fill = 88;
          } else {
            status_of(&s, SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING, k == 3 ? 7u : 12345678u, 0);
            sg_view_from_status(&s, (sg_lang)lang, &v);
          }
          sg_view_set_notices(pairs[p][0], pairs[p][1]);
          sg_view_forget();
          snprintf(name, sizeof name, "view-%s-notice-%u-%u", lang == SG_LANG_EN ? "en" : "tr", p, k);
          failures += check_view(disp, &v, SG_LEVEL_DECISION_PENDING, LONG_NAME, SG_VIEW_SEGMENTS_MAX, name, w, h, lang, drawn);
          want = 0;
          if (pairs[p][0]) expect[want++] = pairs[p][0];
          if (pairs[p][1]) expect[want++] = pairs[p][1];
          if (collect(lv_display_get_screen_active(disp), "notice", found, 3, 0) != want) {
            printf("NOT EVERY NOTICE IS ON THE SCREEN %dx%d %s\n", w, h, name);
            failures++;
            continue;
          }
          for (j = 0; j < want; j++) {
            const char *own = lv_obj_get_user_data(found[j]);
            if (strcmp(own, "notice") != 0 || strcmp(lv_label_get_text(found[j]), expect[j]) != 0) {
              printf("A NOTICE IS NOT WHOLE %dx%d %s: \"%s\"\n", w, h, name, lv_label_get_text(found[j]));
              failures++;
            }
          }
          lv_refr_now(disp);
          if (k == 0 || (round_now && k == 1 && p == 2)) save(dir, name, rgb, w, h);
        }
      }
      sg_view_set_notices(NULL, NULL);
    }
    /* The status as a view, for every level and label, with long items. */
    {
      sg_status s;
      unsigned level, label, stale;
      for (level = 0; level < 4; level++)
        for (label = 0; label < 6; label++)
          for (stale = 0; stale < 2; stale++) {
            status_of(&s, (sg_level)level, (sg_label)label, level == SG_LEVEL_CRITICAL ? 4294967295u : 12345678u,
                      level == SG_LEVEL_CRITICAL ? SG_STATUS_ITEMS_MAX : 0);
            if (stale) s.view = SG_SVIEW_UNREACHABLE;
            sg_view_from_status(&s, (sg_lang)lang, &v);
            snprintf(name, sizeof name, "status-view-%u-%u-%u", level, label, stale);
            failures += check_view(disp, &v, (sg_level)level, "Example Ltd", 1, name, w, h, lang, drawn);
          }
    }
    /* A local view that fills 95 shows no amber and no red but the status dot, whatever the status says; and the
     * dot says critical in red. */
    {
      static const sg_shape_kind kinds[] = {SG_SHAPE_RING, SG_SHAPE_BODIES, SG_SHAPE_STREAM, SG_SHAPE_CONSTELLATION};
      size_t k;
      for (k = 0; k < sizeof kinds / sizeof kinds[0]; k++) {
        unsigned b;
        v = plain_view("svc-a", SG_VIEW_LOCAL, kinds[k], lang);
        v.shape.fill = 95;
        v.shape.peak = 100;
        v.shape.count = kinds[k] == SG_SHAPE_BODIES ? SG_VIEW_BODIES_MAX : kinds[k] == SG_SHAPE_CONSTELLATION ? SG_VIEW_NODES_MAX : 0;
        for (b = 0; b < v.shape.count; b++) {
          snprintf(v.shape.nodes[b].name, sizeof v.shape.nodes[b].name, "svc-%c", 'a' + b);
          v.shape.nodes[b].count = 950;
          if (b >= SG_VIEW_BODIES_MAX) continue;
          snprintf(v.shape.bodies[b].name, sizeof v.shape.bodies[b].name, "svc-%c", 'a' + b);
          v.shape.bodies[b].fill = 95;
          v.shape.bodies[b].size = 2;
        }
        sg_view_forget();
        snprintf(name, sizeof name, "local-95-%u", (unsigned)k);
        failures += check_view(disp, &v, SG_LEVEL_CRITICAL, "Example Ltd", 3, name, w, h, lang, drawn);
        lv_refr_now(disp);
        if (collect(lv_display_get_screen_active(disp), "dot", &dot, 1, 0) != 1) {
          printf("NO STATUS DOT %dx%d\n", w, h);
          failures++;
          continue;
        }
        lv_obj_get_coords(dot, &dot_area);
        warm_pixels(rgb, w, h, &dot_area, &amber, &red);
        if (amber || red) {
          printf("A LOCAL VIEW DRAWS IN A LEVEL'S COLOUR %dx%d %s: %u amber, %u red pixels\n", w, h, name, amber, red);
          failures++;
        }
        {
          const uint8_t *c = rgb + 3 * (((dot_area.y1 + dot_area.y2) / 2) * w + (dot_area.x1 + dot_area.x2) / 2);
          if (!(c[0] > 150 && c[1] < 100 && c[2] < 100)) {
            printf("THE STATUS DOT IS NOT RED ON A LOCAL VIEW %dx%d: %u,%u,%u\n", w, h, c[0], c[1], c[2]);
            failures++;
          }
        }
        if (round_now) {
          /* On a dial the gauge says the fill: blue only on a local view. */
          unsigned ring[HUE_COUNT];
          ring_hues(rgb, w, h, ring);
          if (kinds[k] == SG_SHAPE_RING && (!ring[HUE_BLUE] || ring[HUE_AMBER] || ring[HUE_RED] || ring[HUE_GREEN])) {
            printf("A LOCAL DIAL'S GAUGE IS NOT BLUE %dx%d %s: %u blue, %u green, %u amber, %u red\n", w, h, name, ring[HUE_BLUE], ring[HUE_GREEN],
                   ring[HUE_AMBER], ring[HUE_RED]);
            failures++;
          }
        }
        if (k == 0) save(dir, lang == SG_LANG_EN ? "view-en-local-95" : "view-tr-local-95", rgb, w, h);
      }
      /* A calm service view shows no alarm at 95 either; and the count is not blind: one that is not calm has red in it. */
      for (k = 0; k < 2; k++) {
        v = plain_view("svc-a", SG_VIEW_SERVICE, SG_SHAPE_RING, lang);
        v.tone = k ? SG_TONE_ATTENTION : SG_TONE_CALM;
        v.shape.fill = 95;
        sg_view_forget();
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, k ? "service-95" : "service-calm-95", w, h, lang, drawn);
        lv_refr_now(disp);
        collect(lv_display_get_screen_active(disp), "dot", &dot, 1, 0);
        lv_obj_get_coords(dot, &dot_area);
        warm_pixels(rgb, w, h, &dot_area, &amber, &red);
        if (k && red < 50) {
          printf("THE COLOUR CHECK IS BLIND %dx%d: a service view at 95 shows %u red pixels\n", w, h, red);
          failures++;
        }
        if (!k && (amber || red)) {
          printf("A CALM VIEW DRAWS AN ALARM %dx%d: %u amber, %u red pixels\n", w, h, amber, red);
          failures++;
        }
      }
    }
    /* The progress bar: none for one view; for three, the first done, the second half, the third not begun. */
    {
      lv_obj_t *segs[4], *fill;
      int32_t full[3], done[3];
      unsigned s;
      v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 500, 0, 1);
      (*drawn)++;
      if (sg_ui_has("progress") || sg_ui_has("segment")) {
        printf("A PROGRESS BAR FOR ONE VIEW %dx%d\n", w, h);
        failures++;
      }
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 500, 1, 3);
      (*drawn)++;
      lv_obj_update_layout(lv_display_get_screen_active(disp));
      if (collect(lv_display_get_screen_active(disp), "segment", segs, 4, 0) != 3) {
        printf("NOT THREE SEGMENTS %dx%d\n", w, h);
        failures++;
      } else {
        for (s = 0; s < 3; s++) {
          full[s] = lv_obj_get_width(segs[s]);
          done[s] = collect(segs[s], "segment-fill", &fill, 1, 0) == 1 ? lv_obj_get_width(fill) : -1;
        }
        if (done[0] != full[0] || done[1] < full[1] / 2 - 1 || done[1] > full[1] / 2 + 1 || done[2] != 0 || full[0] < 10) {
          printf("THE PROGRESS BAR DOES NOT SAY 1 OF 3, HALF %dx%d: %d/%d %d/%d %d/%d\n", w, h, done[0], full[0], done[1], full[1], done[2], full[2]);
          failures++;
        }
      }
    }
    /* The same inputs after a forget draw the same frame; a change of view is a morph, not a cut (a dial stands still:
     * the same frame only). */
    {
      size_t bytes = (size_t)w * (size_t)h * 3u;
      uint8_t *first = malloc(bytes);
      if (!first) return failures + 1;
      sg_view_forget();
      sg_view_draw(&views[3], SG_LEVEL_CALM, "Example Ltd", 7.5f, 250, 1, 3);
      lv_refr_now(disp);
      memcpy(first, rgb, bytes);
      sg_view_draw(&views[1], SG_LEVEL_CALM, "Example Ltd", 7.6f, 250, 2, 3);
      sg_view_forget();
      sg_view_draw(&views[3], SG_LEVEL_CALM, "Example Ltd", 7.5f, 250, 1, 3);
      lv_refr_now(disp);
      if (memcmp(first, rgb, bytes) != 0) {
        printf("THE SAME VIEW DRAWS TWO FRAMES %dx%d\n", w, h);
        failures++;
      }
      /* One frame after the ring, the bodies are not yet where they go. */
      sg_view_draw(&views[1], SG_LEVEL_CALM, "Example Ltd", 7.5f + 1.0f / 30.0f, 250, 1, 3);
      lv_refr_now(disp);
      memcpy(first, rgb, bytes);
      sg_view_forget();
      sg_view_draw(&views[1], SG_LEVEL_CALM, "Example Ltd", 7.5f + 1.0f / 30.0f, 250, 1, 3);
      lv_refr_now(disp);
      if (!round_now && memcmp(first, rgb, bytes) == 0) {
        printf("A NEW VIEW IS A CUT, NOT A MORPH %dx%d\n", w, h);
        failures++;
      }
      free(first);
      *drawn += 6;
    }
    /* Particles leave a trail: four frames into the morph from the ring to the bodies, the particles on their way
     * light 1.6 times as much of the screen as the same particles standing still in a frame of their own: measured
     * 1.8 to 2.6 with the trail, 0.9 to 1.4 without one. A dial has no particles. */
    if (!round_now) {
      lv_area_t room;
      hues still = {0, 0, 0}, moving = {0, 0, 0};
      unsigned frame;
      sg_view_forget();
      sg_view_draw(&views[1], SG_LEVEL_CALM, "Example Ltd", 2.0f, 250, 1, 3);
      lv_refr_now(disp);
      if (cloud_room(disp, &room)) count_hues(rgb, w, h, &room, 24, &still);
      sg_view_forget();
      sg_view_draw(&views[3], SG_LEVEL_CALM, "Example Ltd", 2.0f - 4.0f / 30.0f, 250, 1, 3);
      for (frame = 3; frame-- > 0;) sg_view_draw(&views[1], SG_LEVEL_CALM, "Example Ltd", 2.0f - (float)frame / 30.0f, 250, 1, 3);
      lv_refr_now(disp);
      if (cloud_room(disp, &room)) count_hues(rgb, w, h, &room, 24, &moving);
      if (!still.all || moving.all * 5 < still.all * 8) {
        printf("THE CLOUD LEAVES NO TRAIL %dx%d: %u lit pixels on the way, %u standing still\n", w, h, moving.all, still.all);
        failures++;
      }
      *drawn += 5;
    }
    /* A card after a service view at 95, with no forget between: no trail of the service view's colours. */
    {
      unsigned frame;
      lv_obj_t *dot2;
      lv_area_t dot2_area;
      v = plain_view("svc-a", SG_VIEW_SERVICE, SG_SHAPE_RING, lang);
      v.tone = SG_TONE_ATTENTION; /* a calm one has no level's colour to leave behind */
      v.shape.fill = 95;
      sg_view_forget();
      for (frame = 0; frame < 10; frame++) sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T + (float)frame / 30.0f, 250, 0, 2);
      v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
      v.shape.fill = 95;
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T + 10.0f / 30.0f, 250, 1, 2);
      lv_refr_now(disp);
      *drawn += 11;
      if (collect(lv_display_get_screen_active(disp), "dot", &dot2, 1, 0) == 1) {
        lv_obj_get_coords(dot2, &dot2_area);
        warm_pixels(rgb, w, h, &dot2_area, &amber, &red);
        if (amber || red) {
          printf("A CARD SHOWS A SERVICE VIEW'S TRAIL %dx%d: %u amber, %u red pixels\n", w, h, amber, red);
          failures++;
        }
      }
    }
  }
  return failures;
}

/* ---- what was seen on the real screens ---- */

/* The lightness (CIE L*, 0 black to 100 white) of a pixel. */
static double lightness_of(const uint8_t *p) {
  double lin[3], y;
  int i;
  for (i = 0; i < 3; i++) {
    double c = p[i] / 255.0;
    lin[i] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
  }
  y = 0.2126 * lin[0] + 0.7152 * lin[1] + 0.0722 * lin[2];
  return y > 216.0 / 24389.0 ? 116.0 * cbrt(y) - 16.0 : y * 24389.0 / 27.0;
}

/* The mean lightness of the glyph pixels of the line's emphasised part and of the rest of it. */
static int emphasis_lightness(lv_display_t *disp, const uint8_t *rgb, int w, const sg_view *v, double *marked, double *rest) {
  lv_area_t a;
  lv_obj_t *line = the_one(disp, "line", &a);
  lv_span_t *mark;
  double sum[2] = {0, 0};
  unsigned n[2] = {0, 0};
  int x, y;
  if (!line || !v->mark_len) return 0;
  mark = lv_spangroup_get_child(line, v->mark_start ? 1 : 0);
  for (y = a.y1; y <= a.y2; y++) {
    for (x = a.x1; x <= a.x2; x++) {
      const uint8_t *p = rgb + 3 * (y * w + x);
      lv_point_t at = {x, y};
      lv_span_t *span;
      if (p[0] < 16 && p[1] < 16 && p[2] < 16) continue;
      span = lv_spangroup_get_span_by_point(line, &at);
      if (!span) continue;
      sum[span == mark] += lightness_of(p);
      n[span == mark]++;
    }
  }
  if (!n[0] || !n[1]) return 0;
  *rest = sum[0] / n[0];
  *marked = sum[1] / n[1];
  return 1;
}

static int intersect(const lv_area_t *a, const lv_area_t *b) { return a->x1 <= b->x2 && b->x1 <= a->x2 && a->y1 <= b->y2 && b->y1 <= a->y2; }

/* `a` grows to take `b` in. */
static void join(lv_area_t *a, const lv_area_t *b) {
  if (b->x1 < a->x1) a->x1 = b->x1;
  if (b->y1 < a->y1) a->y1 = b->y1;
  if (b->x2 > a->x2) a->x2 = b->x2;
  if (b->y2 > a->y2) a->y2 = b->y2;
}

/* The marks of the bodies or nodes, in their order, and where they stand. */
static unsigned marks_of(lv_display_t *disp, const char *name, lv_area_t *at) {
  lv_obj_t *marks[SG_SHAPE_LABELS_MAX];
  unsigned n, k;
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  n = collect(lv_display_get_screen_active(disp), name, marks, SG_SHAPE_LABELS_MAX, 0);
  for (k = 0; k < n && k < SG_SHAPE_LABELS_MAX; k++) lv_obj_get_coords(marks[k], &at[k]);
  return n;
}

/* The colour a mark is drawn in: a pixel left of its middle, clear of its number. */
static uint32_t mark_pixel(const uint8_t *rgb, int w, const lv_area_t *a) {
  const int32_t x = a->x1 + lv_area_get_width(a) / 6, y = (a->y1 + a->y2) / 2;
  const uint8_t *p = rgb + 3 * (y * w + x);
  return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];
}

static int near_color(uint32_t a, uint32_t b) {
  int i;
  for (i = 0; i < 24; i += 8) {
    int d = (int)((a >> i) & 0xFF) - (int)((b >> i) & 0xFF);
    if (d < -6 || d > 6) return 0;
  }
  return 1;
}

/* The colour of body or node k's particles where they are lit, by the spec (10.3), not the drawer's code. */
static uint32_t expected_mark(const sg_view *v, unsigned k) {
  sg_tone tone;
  if (v->source == SG_VIEW_LOCAL) return 0x64AAFF;
  if (v->shape.kind == SG_SHAPE_BODIES) {
    unsigned fill = v->shape.bodies[k].fill;
    tone = v->tone == SG_TONE_CALM ? SG_TONE_CALM : fill >= 90 ? SG_TONE_CRITICAL : fill >= 75 ? SG_TONE_ATTENTION : v->tone;
  } else {
    tone = v->shape.nodes[k].tone;
  }
  return tone == SG_TONE_CALM ? SG_UI_COLOR_CALM : tone == SG_TONE_ATTENTION ? SG_UI_COLOR_WARN : tone == SG_TONE_CRITICAL ? SG_UI_COLOR_CRITICAL
                                                                                                                         : SG_UI_COLOR_CLOSED;
}

/*
 * Bodies and a constellation drawn large with their names in a list beside them, at the sizes this is made for: the
 * shape, wherever its bodies are on their orbit, is at least 40% of the screen's height and in its right half, clear
 * of the texts and of the list; every name in the list is whole, however long it may be; and each row's mark, and the
 * mark beside its body or node, are in that body's or node's colour. Faults are printed with `what`; their number.
 */
static int list_faults(lv_display_t *disp, const uint8_t *rgb, const sg_view *v, const char *what, int w, int h) {
  sg_shape_label labels[SG_SHAPE_LABELS_MAX];
  const unsigned n = sg_shape_labels(v, VIEW_T, labels);
  lv_obj_t *names[SG_SHAPE_LABELS_MAX], *values[SG_SHAPE_LABELS_MAX];
  lv_area_t list = {w, h, -1, -1}, texts, a, marks[SG_SHAPE_LABELS_MAX];
  int32_t box[4], room[4], x1 = w, y1 = h, x2 = -1, y2 = -1, drawn_h, mid_x;
  lv_area_t drawn;
  int faults = 0;
  unsigned k, t;
  if (collect(lv_display_get_screen_active(disp), "list-name", names, SG_SHAPE_LABELS_MAX, 0) != n ||
      collect(lv_display_get_screen_active(disp), "list-value", values, SG_SHAPE_LABELS_MAX, 0) != n || !the_one(disp, "texts", &texts) ||
      !sg_view_shape_room(room)) {
    printf("NO LIST OF NAMES %dx%d %s\n", w, h, what);
    return 1;
  }
  for (k = 0; k < n; k++) {
    const char *own = lv_obj_get_user_data(names[k]);
    lv_point_t size;
    lv_obj_get_coords(names[k], &a);
    lv_text_get_size(&size, labels[k].name, lv_obj_get_style_text_font(names[k], 0), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (strcmp(own, "list-name") != 0 || strcmp(lv_label_get_text(names[k]), labels[k].name) != 0 || size.x > lv_area_get_width(&a)) {
      printf("A NAME IN THE LIST IS NOT WHOLE %dx%d %s: \"%s\" for \"%s\"\n", w, h, what, lv_label_get_text(names[k]), labels[k].name);
      faults++;
    }
    join(&list, &a);
    lv_obj_get_coords(values[k], &a);
    join(&list, &a);
  }
  /* The shape over its whole period: the union of where its bodies or nodes stand. */
  for (t = 0; t < 48; t++) {
    sg_view_draw(v, SG_LEVEL_CALM, "Example Ltd", (float)t * (float)SG_SHAPE_PERIOD_S / 48.0f, 300, 0, 3);
    for (k = 0; sg_view_shape_box(k, box); k++) {
      if (box[0] < x1) x1 = box[0];
      if (box[1] < y1) y1 = box[1];
      if (box[2] > x2) x2 = box[2];
      if (box[3] > y2) y2 = box[3];
    }
  }
  sg_view_draw(v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
  /* Measured against what is drawn in: the whole screen, or on a round display the views' rectangle in its circle. */
  drawn = room_of();
  drawn_h = lv_area_get_height(&drawn);
  mid_x = drawn.x1 + lv_area_get_width(&drawn) / 2;
  if ((y2 - y1 + 1) * 100 < 40 * drawn_h || x1 < mid_x || x1 <= texts.x2 || x2 > drawn.x2 || y1 < room[1] || y2 > room[3] ||
      intersect(&(lv_area_t){x1, y1, x2, y2}, &list)) {
    printf("THE SHAPE IS NOT LARGE AND ON THE RIGHT %dx%d %s: %d,%d-%d,%d (%d%% of the height), texts end at %d, list %d,%d-%d,%d\n", w, h, what,
           (int)x1, (int)y1, (int)x2, (int)y2, (int)((y2 - y1 + 1) * 100 / drawn_h), (int)texts.x2, (int)list.x1, (int)list.y1, (int)list.x2,
           (int)list.y2);
    faults++;
  }
  if (list.x1 <= texts.x2 || list.x1 < mid_x || list.x2 > drawn.x2) {
    printf("THE LIST IS NOT IN THE RIGHT HALF %dx%d %s\n", w, h, what);
    faults++;
  }
  /* The marks, read back from the screen. */
  lv_refr_now(disp);
  for (t = 0; t < 2; t++) {
    unsigned got = marks_of(disp, t ? "shape-mark" : "list-mark", marks);
    if (got != n) {
      printf("NOT EVERY %s IS DRAWN %dx%d %s\n", t ? "SHAPE MARK" : "LIST MARK", w, h, what);
      faults++;
      continue;
    }
    for (k = 0; k < n; k++) {
      uint32_t want = expected_mark(v, k), seen = mark_pixel(rgb, w, &marks[k]);
      if (!near_color(want, seen)) {
        printf("A %s IS NOT ITS BODY'S COLOUR %dx%d %s: %u is %06X, wants %06X\n", t ? "SHAPE MARK" : "LIST MARK", w, h, what, k, (unsigned)seen,
               (unsigned)want);
        faults++;
      }
    }
  }
  return faults;
}

static int polish_checks(lv_display_t *disp, uint8_t *rgb, int w, int h, int *drawn) {
  int failures = 0, lang;
  const int big = (w == 800 && h == 480) || (w == 1024 && h == 768);
  for (lang = 0; lang < SG_LANG_COUNT; lang++) {
    sg_status s;
    sg_view v;
    lv_area_t a;
    const char *ln = lang == SG_LANG_EN ? "en" : "tr";
    sg_view_set_lang((sg_lang)lang);
    /* Unknown is grey, with no blue in it; a local view is blue, and the count tells the two apart. */
    {
      hues dot = {0, 0, 0}, eyebrow = {0, 0, 0}, cloud = {0, 0, 0};
      status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED, 7, 0);
      sg_view_from_status(&s, (sg_lang)lang, &v);
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_UNKNOWN, "Example Ltd", VIEW_T, 0, 0, 1);
      (*drawn)++;
      lv_refr_now(disp);
      if (the_one(disp, "dot", &a)) count_hues(rgb, w, h, &a, 24, &dot);
      if (the_one(disp, "eyebrow", &a)) count_hues(rgb, w, h, &a, 24, &eyebrow);
      if (round_now) ring_count(rgb, w, h, 60, &cloud);
      else if (cloud_room(disp, &a)) count_hues(rgb, w, h, &a, 60, &cloud);
      if (!dot.all || !eyebrow.all || !cloud.all || dot.neutral != dot.all || eyebrow.neutral != eyebrow.all || cloud.neutral != cloud.all) {
        printf("UNKNOWN IS NOT GREY %dx%d %s: dot %u/%u, eyebrow %u/%u, cloud %u/%u neutral\n", w, h, ln, dot.neutral, dot.all, eyebrow.neutral,
               eyebrow.all, cloud.neutral, cloud.all);
        failures++;
      }
      memset(&eyebrow, 0, sizeof eyebrow);
      memset(&cloud, 0, sizeof cloud);
      v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
      v.shape.fill = 62;
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_UNKNOWN, "Example Ltd", VIEW_T, 0, 0, 1);
      (*drawn)++;
      lv_refr_now(disp);
      if (the_one(disp, "eyebrow", &a)) count_hues(rgb, w, h, &a, 24, &eyebrow);
      /* On a dial the title is white, and the gauge is what says local. */
      if (round_now) ring_count(rgb, w, h, 60, &cloud);
      else if (cloud_room(disp, &a)) count_hues(rgb, w, h, &a, 60, &cloud);
      if (!cloud.all || cloud.neutral || cloud.blue != cloud.all ||
          (!round_now && (!eyebrow.all || eyebrow.neutral || eyebrow.blue != eyebrow.all))) {
        printf("THE GREY CHECK IS BLIND %dx%d %s: a local view's eyebrow %u/%u and cloud %u/%u neutral, %u and %u blue\n", w, h, ln,
               eyebrow.neutral, eyebrow.all, cloud.neutral, cloud.all, eyebrow.blue, cloud.blue);
        failures++;
      }
    }
    /* The emphasised word is never harder to read than the words around it: in every tone, and in a local view. */
    {
      static const struct {
        sg_level level;
        sg_label label;
      } tones[] = {{SG_LEVEL_CALM, SG_LABEL_ALL_CALM},
                   {SG_LEVEL_DECISION_PENDING, SG_LABEL_DECISIONS_PENDING},
                   {SG_LEVEL_CRITICAL, SG_LABEL_UNREACHABLE},
                   {SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED},
                   {SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_STALE},
                   {SG_LEVEL_UNKNOWN, SG_LABEL_NO_MONITORING}};
      size_t k;
      for (k = 0; k <= sizeof tones / sizeof tones[0]; k++) {
        double marked, rest;
        if (k < sizeof tones / sizeof tones[0]) {
          status_of(&s, tones[k].level, tones[k].label, 7, 0);
          sg_view_from_status(&s, (sg_lang)lang, &v);
        } else {
          v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, lang);
        }
        sg_view_forget();
        sg_view_draw(&v, k < sizeof tones / sizeof tones[0] ? tones[k].level : SG_LEVEL_CALM, "Example Ltd", VIEW_T, 0, 0, 1);
        (*drawn)++;
        lv_refr_now(disp);
        /* LVGL places a part that starts a wrapped line at the end of the line before; where that happens no pixel of
         * it is found, and only the displays this is made for must be measurable whatever the wrapping. */
        if (!emphasis_lightness(disp, rgb, w, &v, &marked, &rest)) {
          if (big) {
            printf("THE EMPHASIS CANNOT BE MEASURED %dx%d %s %s\n", w, h, ln, v.line);
            failures++;
          }
        } else if (marked < rest - 35.0) {
          printf("THE EMPHASISED WORD IS THE HARDEST TO READ %dx%d %s %s: lightness %.1f against %.1f\n", w, h, ln, v.line, marked, rest);
          failures++;
        }
      }
    }
    /* Every sentence of the status takes two lines at most on the displays it is made for. */
    if (big) {
      static const uint32_t counts[] = {0, 7, 100000, 4294967295u};
      unsigned level, label, stale, c, most = 0;
      for (level = 0; level < 4; level++)
        for (label = 0; label < 6; label++)
          for (stale = 0; stale < 2; stale++)
            for (c = 0; c < 4; c++) {
              lv_obj_t *line;
              int32_t lines;
              status_of(&s, (sg_level)level, (sg_label)label, counts[c], 0);
              if (stale) s.view = SG_SVIEW_UNREACHABLE;
              sg_view_from_status(&s, (sg_lang)lang, &v);
              sg_view_forget();
              failures += check_view(disp, &v, (sg_level)level, "Example Ltd", 4, "status-lines", w, h, lang, drawn);
              line = the_one(disp, "line", &a);
              if (!line) continue;
              lines = lv_spangroup_get_expand_height(line, lv_obj_get_content_width(line)) /
                      lv_font_get_line_height(lv_obj_get_style_text_font(line, 0));
              if ((unsigned)lines > most) most = (unsigned)lines;
              if (lines > 2) {
                printf("A STATUS SENTENCE TAKES %d LINES %dx%d %s: %s\n", (int)lines, w, h, ln, v.line);
                failures++;
              }
            }
      if (!most) {
        printf("NO STATUS SENTENCE WAS MEASURED %dx%d\n", w, h);
        failures++;
      }
    }
    /* Bodies and nodes large, their names whole in a list: every count, short names and names at the bound in the
     * widest letters, in a service view of each tone and in a card. On a round display every count as a dial. */
    if (big || round_now) {
      static const char *const everyday[] = {"web-1", "db-1", "mail", "cache", "build", "backup", "edge"};
      static const sg_tone tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL};
      unsigned kind, c, which, k;
      for (kind = 0; kind < 2; kind++)
        for (c = kind ? 2 : 1; c <= (kind ? SG_VIEW_NODES_MAX : SG_VIEW_BODIES_MAX); c++)
          for (which = 0; which < 4; which++) {
            char what[80];
            if (which < 2) {
              v = longest_view(kind ? SG_SHAPE_CONSTELLATION : SG_SHAPE_BODIES, which ? 5 : 0);
              if (which) {
                v.source = SG_VIEW_SERVICE;
                v.tone = SG_TONE_CALM;
              }
            } else {
              v = plain_view("disks", which == 2 ? SG_VIEW_SERVICE : SG_VIEW_LOCAL, kind ? SG_SHAPE_CONSTELLATION : SG_SHAPE_BODIES, lang);
              if (which == 2) v.tone = SG_TONE_ATTENTION;
            }
            v.shape.count = (uint8_t)c;
            for (k = 0; k < c; k++) {
              if (which >= 2) {
                snprintf(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, "%s", everyday[k]);
                v.shape.nodes[k].count = (uint16_t)(1 + 37 * k);
                if (k < SG_VIEW_BODIES_MAX) {
                  snprintf(v.shape.bodies[k].name, sizeof v.shape.bodies[k].name, "%s", everyday[k]);
                  v.shape.bodies[k].fill = (uint8_t)(98 - 16 * k);
                  v.shape.bodies[k].size = (uint8_t)(1 + k % 3);
                }
              }
              v.shape.nodes[k].tone = v.source == SG_VIEW_SERVICE ? tones[k % 3] : SG_TONE_NONE;
            }
            sg_view_forget();
            snprintf(what, sizeof what, "%s of %u, %s", kind ? "nodes" : "bodies", c,
                     which == 0 ? "widest names" : which == 1 ? "widest names in words, service" : which == 2 ? "service" : "card");
            failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, what, w, h, lang, drawn);
            if (!round_now) failures += list_faults(disp, rgb, &v, what, w, h);
          }
    }
    /* A number stays with its word: the paused sentence breaks before its parenthesis, not inside it. */
    if (big) {
      lv_obj_t *line;
      status_of(&s, SG_LEVEL_UNKNOWN, SG_LABEL_MONITORING_PAUSED, 7, 0);
      sg_view_from_status(&s, (sg_lang)lang, &v);
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_UNKNOWN, "Example Ltd", VIEW_T, 0, 0, 1);
      (*drawn)++;
      lv_refr_now(disp);
      line = the_one(disp, "line", &a);
      if (line) {
        const lv_font_t *font = lv_obj_get_style_text_font(line, 0);
        int32_t lh = lv_font_get_line_height(font), lo = w, hi = -1, x, y;
        const char *group = strchr(v.line, '(');
        lv_point_t size;
        if (group && lv_area_get_height(&a) >= 2 * lh) {
          lv_text_get_size(&size, group, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
          for (y = a.y2 - lh + 1; y <= a.y2; y++)
            for (x = a.x1; x <= a.x2; x++) {
              const uint8_t *p = rgb + 3 * (y * w + x);
              if (p[0] < 60 && p[1] < 60 && p[2] < 60) continue;
              if (x < lo) lo = x;
              if (x > hi) hi = x;
            }
          if (hi - lo + 1 < size.x - lh / 4) {
            printf("A NUMBER IS PARTED FROM ITS WORD %dx%d %s: the last line is %d pixels wide, \"%s\" is %d\n", w, h, ln, (int)(hi - lo + 1), group,
                   (int)size.x);
            failures++;
          }
        }
      }
    }
    /* The figures leave room above the progress bar: half a label's height at least (a dial has no figures: its
     * parts never touching is check_dial's). */
    if (!round_now) {
      unsigned which;
      for (which = 0; which < 2; which++) {
        lv_obj_t *labels[SG_VIEW_FIGURES_MAX];
        lv_area_t bar, label;
        unsigned n, k;
        int32_t lowest = -1, label_h = 0;
        if (which == 0) {
          status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 7, 0);
          sg_view_from_status(&s, (sg_lang)lang, &v);
        } else {
          v = longest_view(SG_SHAPE_BODIES, 5);
        }
        sg_view_forget();
        sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 4);
        (*drawn)++;
        if (!the_one(disp, "progress", &bar)) {
          printf("NO PROGRESS BAR %dx%d\n", w, h);
          failures++;
          continue;
        }
        n = collect(lv_display_get_screen_active(disp), "figure-label", labels, SG_VIEW_FIGURES_MAX, 0);
        for (k = 0; k < n && k < SG_VIEW_FIGURES_MAX; k++) {
          lv_obj_get_coords(labels[k], &label);
          if (label.y2 > lowest) lowest = label.y2;
          label_h = lv_area_get_height(&label);
        }
        if (!n || bar.y1 - lowest - 1 < (label_h + 1) / 2) {
          printf("THE FIGURES SIT ON THE BAR %dx%d %s: %d pixels between, a label is %d high\n", w, h, ln, (int)(bar.y1 - lowest - 1), (int)label_h);
          failures++;
        }
      }
    }
  }
  /* A body's mark moves with its body and never jumps: for one to six bodies, over a whole period in steps of 100 ms,
   * no mark moves more than MARK_STEP pixels from one step to the next. */
  if (big) {
    unsigned which, step, k, worst = 0;
    for (which = 0; which < SG_VIEW_BODIES_MAX; which++) {
      lv_area_t before[SG_SHAPE_LABELS_MAX], now[SG_SHAPE_LABELS_MAX];
      sg_view v = longest_view(SG_SHAPE_BODIES, 5);
      unsigned n;
      v.shape.count = (uint8_t)(which + 1);
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", 0.0f, 300, 0, 3);
      n = marks_of(disp, "shape-mark", before);
      for (step = 1; step <= 600; step++) {
        sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", (float)step * 0.1f, 300, 0, 3);
        (*drawn)++;
        if (marks_of(disp, "shape-mark", now) != n) break;
        for (k = 0; k < n; k++) {
          unsigned dx = (unsigned)abs((int)(now[k].x1 - before[k].x1)), dy = (unsigned)abs((int)(now[k].y1 - before[k].y1));
          unsigned d = dx > dy ? dx : dy;
          if (d > worst) worst = d;
          before[k] = now[k];
        }
      }
      if (n != v.shape.count || step <= 600 || worst > MARK_STEP) {
        printf("A MARK JUMPS %dx%d with %u bodies: %u pixels in 100 ms\n", w, h, v.shape.count, worst);
        failures++;
      }
    }
  }
  /* The cloud glows: a lit particle in front is a bright centre in a dimmer edge, not a flat square. */
  if (big) {
    sg_status s;
    sg_view v;
    lv_area_t a;
    unsigned glowing = 0;
    int x, y;
    status_of(&s, SG_LEVEL_CALM, SG_LABEL_ALL_CALM, 7, 0);
    sg_view_from_status(&s, SG_LANG_EN, &v);
    sg_view_forget();
    sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 0, 0, 1);
    (*drawn)++;
    lv_refr_now(disp);
    if (cloud_room(disp, &a)) {
      for (y = a.y1 + 1; y < a.y2; y++) {
        for (x = a.x1 + 1; x < a.x2; x++) {
          const uint8_t *p = rgb + 3 * (y * w + x);
          int dx, dy, ok = p[1] > 60;
          for (dy = -1; dy <= 1 && ok; dy++)
            for (dx = -1; dx <= 1 && ok; dx++) {
              const uint8_t *q = rgb + 3 * ((y + dy) * w + x + dx);
              if (dx || dy) ok = q[1] < p[1] && q[1] * 4 >= p[1];
            }
          glowing += (unsigned)ok;
        }
      }
    }
    if (glowing < 100) {
      printf("THE CLOUD DOES NOT GLOW %dx%d: %u particles with a bright centre\n", w, h, glowing);
      failures++;
    }
  }
  sg_view_set_lang(SG_LANG_TR);
  return failures;
}


/* ---- hub views: a service view in its own tone (spec/device.md, "Colour") ---- */


/* The hue a pixel of the cloud is read as: none for black and greys, else the nearest of the device's colours. */
static int hue_of(const uint8_t *p) {
  int r = p[0], g = p[1], b = p[2], hi = r > g ? (r > b ? r : b) : (g > b ? g : b), lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
  double h;
  if (hi < 50 || (hi - lo) * 100 < 35 * hi) return HUE_NONE;
  if (hi == r) h = 60.0 * fmod((double)(g - b) / (hi - lo), 6.0);
  else if (hi == g) h = 60.0 * ((double)(b - r) / (hi - lo) + 2.0);
  else h = 60.0 * ((double)(r - g) / (hi - lo) + 4.0);
  if (h < 0) h += 360.0;
  if (h < 20.0 || h >= 340.0) return HUE_RED;
  if (h >= 22.0 && h < 65.0) return HUE_AMBER;
  if (h >= 110.0 && h < 185.0) return HUE_GREEN;
  if (h >= 195.0 && h < 245.0) return HUE_BLUE;
  return HUE_OTHER;
}

static void hues_in(const uint8_t *rgb, int w, int h, int32_t x1, int32_t y1, int32_t x2, int32_t y2, unsigned *n) {
  int32_t x, y;
  memset(n, 0, HUE_COUNT * sizeof *n);
  for (y = y1 < 0 ? 0 : y1; y <= y2 && y < h; y++)
    for (x = x1 < 0 ? 0 : x1; x <= x2 && x < w; x++) n[hue_of(rgb + 3 * (y * w + x))]++;
}

static int tone_hue(sg_tone tone) { return tone == SG_TONE_CALM ? HUE_GREEN : tone == SG_TONE_ATTENTION ? HUE_AMBER : tone == SG_TONE_CRITICAL ? HUE_RED : HUE_BLUE; }

/* The hue of a filled part at `fill` in a view of `tone`, by the thresholds of the spec, not the core's code. */
static int fill_hue(sg_tone tone, unsigned fill) {
  if (tone == SG_TONE_CALM) return HUE_GREEN;
  return fill >= 90 ? HUE_RED : fill >= 75 ? HUE_AMBER : tone_hue(tone);
}

static const char *const hue_names[HUE_COUNT] = {"none", "green", "amber", "red", "blue", "other"};

/* In an area of the cloud: the hue `lit` is there, and no hue but `lit` and `also` is, but for a few pixels where two
 * particles of different hues glow into each other. */
static int hues_are(const unsigned *n, int lit, int also, const char *what, int w, int h) {
  unsigned coloured = 0, stray = 0;
  int k;
  for (k = HUE_GREEN; k < HUE_COUNT; k++) {
    coloured += n[k];
    if (k != lit && k != also) stray += n[k];
  }
  if (n[lit] < 12 || stray * 50 > coloured) {
    printf("A HUB VIEW IS NOT IN ITS COLOURS %dx%d %s: %u %s wanted;", w, h, what, n[lit], hue_names[lit]);
    for (k = HUE_GREEN; k < HUE_COUNT; k++) printf(" %s %u", hue_names[k], n[k]);
    printf("\n");
    return 1;
  }
  return 0;
}

/* The box of the k-th body or node: its place in the cloud, or on a dial the filled part of its bar. */
static int part_box(lv_display_t *disp, unsigned k, int32_t *box) {
  lv_obj_t *fills[SG_SHAPE_LABELS_MAX];
  lv_area_t a;
  if (!round_now) return sg_view_shape_box(k, box);
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  if (collect(lv_display_get_screen_active(disp), "bar-fill", fills, SG_SHAPE_LABELS_MAX, 0) <= k) return 0;
  lv_obj_get_coords(fills[k], &a);
  box[0] = a.x1;
  box[1] = a.y1;
  box[2] = a.x2;
  box[3] = a.y2;
  return 1;
}

static sg_view hub_view(const char *id, sg_tone tone, sg_shape_kind kind, int lang) {
  sg_view v = plain_view(id, SG_VIEW_SERVICE, kind, lang);
  v.tone = tone;
  return v;
}

/* Hub views of three shapes in each tone: each fits, is drawn in its tone, its fills past 75 and 90 in the attention
 * and the problem colour unless the view is calm, each node of a constellation in its own tone; and a card at 95 stays blue. */
static int hub_view_checks(lv_display_t *disp, uint8_t *rgb, int w, int h, const char *dir, int *drawn) {
  static const char *const names[] = {"svc-a", "svc-b", "svc-c", "node-1", "node-2", "node-3", "node-4"};
  static const sg_tone tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL};
  static const sg_tone node_tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL, SG_TONE_CALM};
  static const unsigned fills[] = {30, 80, 95};
  int failures = 0, lang;
  unsigned t, k, f, n[HUE_COUNT];
  int32_t box[4];
  char name[96];
  sg_view v;
  lv_area_t room;
  for (lang = 0; lang < SG_LANG_COUNT; lang++) {
    sg_view_set_lang((sg_lang)lang);
    for (t = 0; t < 3; t++) {
      const sg_tone tone = tones[t];
      const char *tn = tone == SG_TONE_CALM ? "calm" : tone == SG_TONE_ATTENTION ? "attention" : "critical";
      /* Bodies at 30, 80 and 95. */
      v = hub_view("hub-disks", tone, SG_SHAPE_BODIES, lang);
      v.shape.count = 3;
      for (k = 0; k < 3; k++) {
        snprintf(v.shape.bodies[k].name, sizeof v.shape.bodies[k].name, "%s", names[k]);
        v.shape.bodies[k].fill = (uint8_t)fills[k];
        v.shape.bodies[k].size = 3;
      }
      figure(&v, "3", lang == SG_LANG_EN ? "disks" : "disk");
      snprintf(name, sizeof name, "hub-%s-bodies-%s", lang == SG_LANG_EN ? "en" : "tr", tn);
      sg_view_forget();
      failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 4, name, w, h, lang, drawn);
      lv_refr_now(disp);
      if (lang == 0) save(dir, name, rgb, w, h);
      for (k = 0; k < 3; k++) {
        if (!part_box(disp, k, box)) {
          printf("NO BOX FOR BODY %u %dx%d %s\n", k, w, h, name);
          failures++;
          continue;
        }
        hues_in(rgb, w, h, box[0], box[1], box[2], box[3], n);
        snprintf(name, sizeof name, "hub bodies %s %s, body at %u", lang == SG_LANG_EN ? "en" : "tr", tn, fills[k]);
        failures += hues_are(n, fill_hue(tone, fills[k]), tone_hue(tone), name, w, h);
      }
      /* A ring at each fill. */
      for (f = 0; f < 3; f++) {
        v = hub_view("hub-quota", tone, SG_SHAPE_RING, lang);
        v.shape.fill = (uint8_t)fills[f];
        figure(&v, "62%", lang == SG_LANG_EN ? "used" : "kullanılan");
        snprintf(name, sizeof name, "hub-%s-ring-%u-%s", lang == SG_LANG_EN ? "en" : "tr", fills[f], tn);
        sg_view_forget();
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 4, name, w, h, lang, drawn);
        lv_refr_now(disp);
        if (round_now) {
          /* On a dial the gauge is the ring. */
          if (f == 2) save(dir, name, rgb, w, h);
          ring_hues(rgb, w, h, n);
          failures += hues_are(n, fill_hue(tone, fills[f]), tone_hue(tone), name, w, h);
        } else if (cloud_room(disp, &room)) {
          if (f == 2) save(dir, name, rgb, w, h);
          hues_in(rgb, w, h, room.x1, room.y1, room.x2, room.y2, n);
          failures += hues_are(n, fill_hue(tone, fills[f]), tone_hue(tone), name, w, h);
        }
      }
      /* A constellation whose nodes are calm, attention, critical and calm. */
      v = hub_view("hub-services", tone, SG_SHAPE_CONSTELLATION, lang);
      v.shape.count = 4;
      for (k = 0; k < 4; k++) {
        snprintf(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, "%s", names[3 + k]);
        v.shape.nodes[k].count = (uint16_t)(3 + 40 * k);
        v.shape.nodes[k].tone = node_tones[k];
      }
      snprintf(name, sizeof name, "hub-%s-constellation-%s", lang == SG_LANG_EN ? "en" : "tr", tn);
      sg_view_forget();
      failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 4, name, w, h, lang, drawn);
      lv_refr_now(disp);
      if (lang == 0) save(dir, name, rgb, w, h);
      for (k = 0; k < 4; k++) {
        int nh = tone_hue(node_tones[k]);
        if (!part_box(disp, k, box)) {
          printf("NO BOX FOR NODE %u %dx%d %s\n", k, w, h, name);
          failures++;
          continue;
        }
        hues_in(rgb, w, h, box[0], box[1], box[2], box[3], n);
        snprintf(name, sizeof name, "hub constellation %s %s, node %u", lang == SG_LANG_EN ? "en" : "tr", tn, k);
        /* The centre and the arcs of the other nodes may cross a node: the view's tone is allowed beside its own. */
        failures += hues_are(n, nh, tone_hue(tone), name, w, h);
      }
    }
  }
  /* The dot is the company's level, whatever the hub view's tone: every tone under every level, a critical view under
   * a calm level and a calm view under a critical one among them. */
  {
    static const sg_level levels[] = {SG_LEVEL_CALM, SG_LEVEL_DECISION_PENDING, SG_LEVEL_CRITICAL};
    static const int level_hues[] = {HUE_GREEN, HUE_AMBER, HUE_RED};
    unsigned l;
    lv_obj_t *dot;
    lv_area_t a;
    for (t = 0; t < 3; t++)
      for (l = 0; l < 3; l++) {
        v = hub_view("hub-quota", tones[t], SG_SHAPE_RING, SG_LANG_EN);
        v.shape.fill = 95;
        sg_view_forget();
        snprintf(name, sizeof name, "hub view of tone %u under level %u", t, l);
        failures += check_view(disp, &v, levels[l], "Example Ltd", 3, name, w, h, SG_LANG_EN, drawn);
        lv_refr_now(disp);
        if (collect(lv_display_get_screen_active(disp), "dot", &dot, 1, 0) != 1) {
          printf("NO STATUS DOT ON A HUB VIEW %dx%d\n", w, h);
          failures++;
          continue;
        }
        lv_obj_get_coords(dot, &a);
        {
          int got = hue_of(rgb + 3 * (((a.y1 + a.y2) / 2) * w + (a.x1 + a.x2) / 2));
          if (got != level_hues[l]) {
            printf("THE DOT ON A HUB VIEW IS NOT THE COMPANY'S LEVEL %dx%d %s: %s\n", w, h, name, hue_names[got]);
            failures++;
          }
        }
      }
  }
  /* A card at 95 stays blue, in every part of its shape. */
  v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, SG_LANG_EN);
  v.shape.fill = 95;
  sg_view_forget();
  failures += check_view(disp, &v, SG_LEVEL_CRITICAL, "Example Ltd", 3, "local ring 95", w, h, SG_LANG_EN, drawn);
  lv_refr_now(disp);
  if (round_now) {
    ring_hues(rgb, w, h, n);
    failures += hues_are(n, HUE_BLUE, HUE_BLUE, "local ring 95", w, h);
  } else if (cloud_room(disp, &room)) {
    hues_in(rgb, w, h, room.x1, room.y1, room.x2, room.y2, n);
    failures += hues_are(n, HUE_BLUE, HUE_BLUE, "local ring 95", w, h);
  }
  sg_view_set_lang(SG_LANG_TR);
  return failures;
}

/* The boxes of the objects of that name on the screen, in drawing order; how many. */
static unsigned boxes_of(lv_display_t *disp, const char *name, lv_area_t *out, unsigned cap) {
  lv_obj_t *found[16];
  unsigned n, k;
  lv_obj_update_layout(lv_display_get_screen_active(disp));
  n = collect(lv_display_get_screen_active(disp), name, found, 16, 0);
  for (k = 0; k < n && k < cap && k < 16; k++) lv_obj_get_coords(found[k], &out[k]);
  return n;
}

/* A dial's own cases (round displays only): what changes is drawn again, fills keep their proportion, a stream's peak
 * never meets the dot or the "!", long names stay off the gauge, an emphasis that is not the gauge's number keeps its
 * line, and a long line keeps off the pills. */
static int dial_checks(lv_display_t *disp, uint8_t *rgb, int w, int h, int *drawn) {
  int failures = 0, lang = SG_LANG_EN;
  sg_view v;
  lv_area_t a[16], b[16];
  unsigned n, k;
  if (!round_now) return 0;
  sg_view_set_lang(SG_LANG_EN);
  /* A body's size alone changes: its bar is drawn again, wider in a row of three, thicker in a table. */
  {
    static const unsigned counts[] = {3, 5};
    unsigned c;
    for (c = 0; c < 2; c++) {
      v = plain_view("disks", SG_VIEW_LOCAL, SG_SHAPE_BODIES, lang);
      v.shape.count = (uint8_t)counts[c];
      for (k = 0; k < counts[c]; k++) {
        snprintf(v.shape.bodies[k].name, sizeof v.shape.bodies[k].name, "disk-%u", k);
        v.shape.bodies[k].fill = 50;
        v.shape.bodies[k].size = 1;
      }
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      n = boxes_of(disp, "bar", a, 16);
      for (k = 0; k < counts[c]; k++) v.shape.bodies[k].size = 3;
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      *drawn += 2;
      if (boxes_of(disp, "bar", b, 16) != n || n != counts[c] ||
          (c == 0 ? lv_area_get_width(&b[0]) <= lv_area_get_width(&a[0]) : lv_area_get_height(&b[0]) <= lv_area_get_height(&a[0]))) {
        printf("A BODY'S SIZE DOES NOT SHOW %dx%d with %u bodies: %d to %d pixels\n", w, h, counts[c],
               (int)(c == 0 ? lv_area_get_width(&a[0]) : lv_area_get_height(&a[0])), (int)(n ? (c == 0 ? lv_area_get_width(&b[0]) : lv_area_get_height(&b[0])) : -1));
        failures++;
      }
    }
  }
  /* Fills in proportion: bodies at 1, 50 and 100, in a row and in a table, and nodes of 1, 500 and 999 (the one of 1
   * still a pixel). */
  {
    static const unsigned fills[] = {1, 50, 100};
    unsigned c;
    for (c = 0; c < 3; c++) {
      const unsigned count = c == 1 ? 5 : 3;
      v = plain_view("disks", SG_VIEW_LOCAL, c == 2 ? SG_SHAPE_CONSTELLATION : SG_SHAPE_BODIES, lang);
      v.shape.count = (uint8_t)count;
      for (k = 0; k < count; k++) {
        snprintf(v.shape.bodies[k < SG_VIEW_BODIES_MAX ? k : 0].name, sizeof v.shape.bodies[0].name, "disk-%u", k);
        snprintf(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, "node-%u", k);
        v.shape.bodies[k].fill = (uint8_t)fills[k % 3];
        v.shape.bodies[k].size = 3;
        v.shape.nodes[k].count = (uint16_t)(k == 0 ? 1 : k == 1 ? 500 : 999);
      }
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      (*drawn)++;
      if (boxes_of(disp, "bar", a, 16) != count || boxes_of(disp, "bar-fill", b, 16) != count) {
        printf("A FILL IS MISSING %dx%d case %u: %u fills of %u\n", w, h, c, boxes_of(disp, "bar-fill", b, 16), count);
        failures++;
        continue;
      }
      for (k = 0; k < 3; k++) {
        const int table = c == 1, whole = table ? lv_area_get_width(&a[k]) : lv_area_get_height(&a[k]);
        const int got = table ? lv_area_get_width(&b[k]) : lv_area_get_height(&b[k]);
        const double share = c == 2 ? (k == 0 ? 1.0 / 999 : k == 1 ? 500.0 / 999 : 1.0) : fills[k] / 100.0;
        const double want = whole * share;
        if (got < 1 || fabs(got - want) > 1.0 + (want < 1 ? 1 : 0)) {
          printf("A FILL IS OUT OF PROPORTION %dx%d case %u, part %u: %d of %d pixels for %.3f\n", w, h, c, k, got, whole, share);
          failures++;
        }
      }
    }
  }
  /* A stream's peak at 37, 63 and 100, with the development mark: the dot and the "!" are what they are with no
   * peak, pixel for pixel. */
  {
    static const unsigned peaks[] = {37, 63, 100};
    const size_t bytes = (size_t)w * (size_t)h * 3u;
    uint8_t *bare = malloc(bytes);
    unsigned p;
    lv_area_t dot, mark;
    if (!bare) return failures + 1;
    set_dev_mark(1);
    for (p = 0; p < 3; p++) {
      int x, y, differ = 0;
      v = plain_view("tokens", SG_VIEW_LOCAL, SG_SHAPE_STREAM, lang);
      v.shape.fill = 20;
      v.shape.peak = 0;
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      lv_refr_now(disp);
      memcpy(bare, rgb, bytes);
      if (boxes_of(disp, "dot", &dot, 1) != 1 || boxes_of(disp, "dev-mark", &mark, 1) != 1) {
        printf("NO DOT OR NO MARK ON A STREAM %dx%d\n", w, h);
        failures++;
        break;
      }
      v.shape.peak = (uint8_t)peaks[p];
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      lv_refr_now(disp);
      *drawn += 2;
      for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
          const int in_dot = x >= dot.x1 - 1 && x <= dot.x2 + 1 && y >= dot.y1 - 1 && y <= dot.y2 + 1;
          const int in_mark = x >= mark.x1 - 1 && x <= mark.x2 + 1 && y >= mark.y1 - 1 && y <= mark.y2 + 1;
          if ((in_dot || in_mark) && memcmp(bare + 3 * (y * w + x), rgb + 3 * (y * w + x), 3) != 0) differ++;
        }
      if (differ) {
        printf("A STREAM'S PEAK MEETS THE DOT OR THE MARK %dx%d at peak %u: %d pixels\n", w, h, peaks[p], differ);
        failures++;
      }
      /* And the peak is drawn: its bright point stands where the peak is, on the thin ring inside the gauge. */
      {
        const double side = w < h ? w : h, deg = 139.0 + 263.0 * peaks[p] / 100.0, r = 132.0 * side / 360.0;
        const int cx = (int)floor(w / 2.0 + cos(deg * 3.14159265358979 / 180.0) * r);
        const int cy = (int)floor(h / 2.0 + sin(deg * 3.14159265358979 / 180.0) * r);
        const int half = (int)ceil(3.0 * side / 360.0);
        int lit = 0;
        for (y = cy - half; y <= cy + half; y++)
          for (x = cx - half; x <= cx + half; x++)
            if (x >= 0 && y >= 0 && x < w && y < h && memcmp(bare + 3 * (y * w + x), rgb + 3 * (y * w + x), 3) != 0) lit++;
        if (lit < (2 * half + 1) * (2 * half + 1) / 2) {
          printf("A STREAM'S PEAK IS NOT DRAWN %dx%d at peak %u: %d of %d pixels\n", w, h, peaks[p], lit, (2 * half + 1) * (2 * half + 1));
          failures++;
        }
      }
    }
    set_dev_mark(0);
    free(bare);
  }
  /* Three nodes with long names, an emphasis that is not the gauge's number, and a long line on a ring: each as a dial
   * (check_dial: nothing on the gauge, the line, the parts apart). */
  {
    char name[96];
    v = hub_view("hub-services", SG_TONE_CALM, SG_SHAPE_CONSTELLATION, lang);
    v.shape.count = 3;
    for (k = 0; k < 3; k++) {
      wide(v.shape.nodes[k].name, sizeof v.shape.nodes[k].name, SG_VIEW_NODE_NAME_POINTS, 0);
      v.shape.nodes[k].count = (uint16_t)(10 + 40 * k);
      v.shape.nodes[k].tone = SG_TONE_CALM;
    }
    sg_view_forget();
    failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, "three long-named nodes, widest", w, h, lang, drawn);
    v = plain_view("quota", SG_VIEW_SERVICE, SG_SHAPE_RING, lang);
    v.shape.fill = 15;
    set_line(&v, "*1.5* GB free");
    sg_view_forget();
    failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, "an emphasis of 1.5 on a fill of 15", w, h, lang, drawn);
    /* An emphasis that is the gauge's number but only its whole part, or part of a number on either side: the line
     * keeps it. And one that is the whole number: the line may drop it. */
    {
      static const struct {
        int lang;
        uint8_t fill;
        const char *line;
      } decimals[] = {
          {SG_LANG_TR, 15, "*%15*,5 dolu"}, {SG_LANG_TR, 15, "*%15*.5 dolu"}, {SG_LANG_TR, 5, "1,*%5* dolu"},
          {SG_LANG_TR, 15, "*%1*5 dolu"},   {SG_LANG_TR, 15, "*%15* dolu"},   {SG_LANG_EN, 15, "*15%*.5 used"},
          {SG_LANG_EN, 15, "*15%*,5 used"}, {SG_LANG_EN, 5, "1.*5%* used"},   {SG_LANG_EN, 5, "*5*5% used"},
          {SG_LANG_EN, 15, "*15%* used"},
      };
      for (k = 0; k < sizeof decimals / sizeof decimals[0]; k++) {
        sg_view_set_lang((sg_lang)decimals[k].lang);
        v = plain_view("quota", SG_VIEW_SERVICE, SG_SHAPE_RING, decimals[k].lang);
        v.shape.fill = decimals[k].fill;
        set_line(&v, decimals[k].line);
        sg_view_forget();
        snprintf(name, sizeof name, "a decimal emphasis \"%s\"", decimals[k].line);
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, name, w, h, decimals[k].lang, drawn);
      }
      sg_view_set_lang(SG_LANG_EN);
    }
    /* Large numbers with signs in them, on shapes with no fill of their own: each sign is read from the pixels, not
     * taken from the line (digits_drawn). */
    {
      static const struct {
        int lang;
        sg_shape_kind kind;
        const char *line;
      } signs[] = {
          {SG_LANG_EN, SG_SHAPE_HORIZON, "*1.5* GB free"}, {SG_LANG_TR, SG_SHAPE_HORIZON, "*12,5* GB boş"},
          {SG_LANG_EN, SG_SHAPE_ROW, "*+12%* this week"}, {SG_LANG_TR, SG_SHAPE_ROW, "Bu hafta *%40*"},
          {SG_LANG_EN, SG_SHAPE_HORIZON, "*+5* \xC2\xB0" "C outside"}, {SG_LANG_EN, SG_SHAPE_HORIZON, "*12%* used"},
      };
      for (k = 0; k < sizeof signs / sizeof signs[0]; k++) {
        sg_view_set_lang((sg_lang)signs[k].lang);
        v = plain_view("quota", SG_VIEW_SERVICE, signs[k].kind, signs[k].lang);
        if (signs[k].kind == SG_SHAPE_ROW) {
          v.shape.count = 3;
          v.shape.steps[0] = 1;
        }
        set_line(&v, signs[k].line);
        sg_view_forget();
        snprintf(name, sizeof name, "a large number with a sign \"%s\"", signs[k].line);
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, name, w, h, signs[k].lang, drawn);
      }
      sg_view_set_lang(SG_LANG_EN);
    }
    /* On shapes with no fill of their own, an emphasis that is only part of a number is no large number: a large
     * "15" over "15.5 GB free" says something the line does not. The same for a sphere's first number. */
    {
      static const struct {
        int lang;
        sg_shape_kind kind;
        const char *line;
      } parts[] = {
          {SG_LANG_EN, SG_SHAPE_HORIZON, "*15*.5 GB free"}, {SG_LANG_TR, SG_SHAPE_HORIZON, "*15*,5 GB boş"},
          {SG_LANG_EN, SG_SHAPE_HORIZON, "1.*5* GB free"},  {SG_LANG_EN, SG_SHAPE_ROW, "*1*5 steps done"},
          {SG_LANG_TR, SG_SHAPE_ROW, "*%15*,5 bitti"},      {SG_LANG_EN, SG_SHAPE_SPHERE, "*15*.5 GB free"},
          {SG_LANG_EN, SG_SHAPE_SPHERE, "15.5 GB free"},    {SG_LANG_TR, SG_SHAPE_SPHERE, "15,5 GB boş"},
          /* A sign of the number left outside the emphasis: the digits stay in the sentence. */
          {SG_LANG_EN, SG_SHAPE_HORIZON, "-*5* \xC2\xB0" "C outside"}, {SG_LANG_EN, SG_SHAPE_HORIZON, "*12*% used"}, {SG_LANG_EN, SG_SHAPE_HORIZON, "*12*+ users"}, {SG_LANG_EN, SG_SHAPE_HORIZON, "*5*-10 minutes"},
          {SG_LANG_TR, SG_SHAPE_ROW, "Bu hafta %*40*"},     {SG_LANG_EN, SG_SHAPE_ROW, "+*12* this week"},
      };
      for (k = 0; k < sizeof parts / sizeof parts[0]; k++) {
        sg_view_set_lang((sg_lang)parts[k].lang);
        v = plain_view("quota", SG_VIEW_SERVICE, parts[k].kind, parts[k].lang);
        if (parts[k].kind == SG_SHAPE_ROW) {
          v.shape.count = 3;
          v.shape.steps[0] = 1;
        }
        set_line(&v, parts[k].line);
        if (!strchr(parts[k].line, '*')) v.mark_start = v.mark_len = 0;
        sg_view_forget();
        snprintf(name, sizeof name, "part of a number \"%s\"", parts[k].line);
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, name, w, h, parts[k].lang, drawn);
      }
      sg_view_set_lang(SG_LANG_EN);
    }
    for (k = 0; k < 2; k++) {
      char line[300];
      v = plain_view("quota", SG_VIEW_SERVICE, SG_SHAPE_RING, lang);
      v.shape.fill = 62;
      wide(line, sizeof line, SG_VIEW_LINE_POINTS, k ? 5 : 3);
      set_line(&v, line);
      sg_view_forget();
      snprintf(name, sizeof name, "a ring's longest line, words of %u", k ? 5u : 3u);
      failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, name, w, h, lang, drawn);
    }
    /* A horizon and bodies in each tone, and local: the view's colour on the edge. */
    for (k = 0; k < 4; k++) {
      static const sg_tone tones[] = {SG_TONE_CALM, SG_TONE_ATTENTION, SG_TONE_CRITICAL};
      unsigned shape;
      for (shape = 0; shape < 2; shape++) {
        v = k < 3 ? hub_view("hub-x", tones[k], shape ? SG_SHAPE_BODIES : SG_SHAPE_HORIZON, lang)
                  : plain_view("x", SG_VIEW_LOCAL, shape ? SG_SHAPE_BODIES : SG_SHAPE_HORIZON, lang);
        set_line(&v, "Everything is quiet");
        if (shape) {
          unsigned j;
          v.shape.count = 2;
          for (j = 0; j < 2; j++) {
            snprintf(v.shape.bodies[j].name, sizeof v.shape.bodies[j].name, "disk-%u", j);
            v.shape.bodies[j].fill = 10;
            v.shape.bodies[j].size = 1;
          }
        }
        sg_view_forget();
        snprintf(name, sizeof name, "%s in tone %u", shape ? "bodies" : "a horizon", k);
        failures += check_view(disp, &v, SG_LEVEL_CALM, "Example Ltd", 3, name, w, h, lang, drawn);
      }
    }
  }
  return failures;
}

/* When LVGL said something at error level since the last call, says so, with where it was drawing. The
 * line itself is on standard error, with SG_LVGL_ERROR_PREFIX. A screen's objects are deleted when the next one is
 * built, so both are named. */
static unsigned lvgl_seen;
static void lvgl_said(int w, int h, const char *left, const char *entered) {
  unsigned now = sg_lvgl_errors();
  if (now != lvgl_seen) printf("LVGL LOGGED %u ERROR LINE(S) %dx%d leaving %s for %s\n", now - lvgl_seen, w, h, left, entered);
  lvgl_seen = now;
}

int main(int argc, char **argv) {
  /* Width, height, and whether the display is round. */
  static const int sizes[][3] = {{320, 240, 0}, {800, 480, 0}, {1024, 768, 0}, {1920, 1080, 0}, {360, 360, 1}};
  static shot shots[96];
  size_t count = make_shots(shots), ttf_len = sg_font_ttf_len, i, k;
  const void *ttf = sg_font_ttf;
  int failures = 0, lang, drawn = 0, dev;
  const char *last = "nothing";
  lv_init();
  for (k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
    int w = sizes[k][0], h = sizes[k][1];
    uint8_t *rgb = calloc((size_t)(w * h), 3);
    lv_display_t *disp = sg_backend_headless(w, h, rgb);
    round_now = sizes[k][2];
    rgb_now = rgb;
    sg_ui_set_round(round_now);
    /* The round display is the DFR1221's, whose reset also erases its saved network, and says so. */
    sg_ui_set_reset_erases_network(round_now);
    if (!rgb || !disp || sg_ui_create(disp, ttf, ttf_len) != 0) { fprintf(stderr, "cannot make a %dx%d display\n", w, h); return 2; }
    if (round_now) {
      /* As a round board's screen: only what changed is drawn again, so that an area marked in the wrong place shows. */
      lv_display_set_render_mode(disp, LV_DISPLAY_RENDER_MODE_PARTIAL);
      /* What a round board draws beneath the screens (its dial), as plain black. */
      lv_obj_set_style_bg_color(lv_display_get_layer_bottom(disp), lv_color_black(), 0);
      lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(disp), LV_OPA_COVER, 0);
    }
    for (dev = 0; dev < 2; dev++)
    for (lang = 0; lang < SG_LANG_COUNT; lang++) {
      for (i = 0; i < count; i++) {
        sg_ui_frame frame;
        char where[64];
        shot *s = &shots[i];
        s->view.company = s->view.screen == SG_SCREEN_CONFIRM ? s->company : NULL;
        s->view.status = s->view.screen == SG_SCREEN_STATUS ? &s->body : NULL;
        memset(&frame, 0, sizeof frame);
        frame.view = &s->view;
        frame.fingerprint = FP;
        frame.lang = (sg_lang)lang;
        frame.wall_unix = NOW;
        frame.dev_mode = dev;
        frame.focus_secondary = s->focus_secondary;
        frame.card = s->has_card ? &s->card : NULL;
        frame.net_open = s->net_open;
        if (s->menu) {
          static sg_ui_menu menu;
          static char menu_text[8][160];
          fill_menu(&menu, s->menu, (sg_lang)lang, menu_text);
          frame.menu = &menu;
        }
        sg_ui_draw(&frame);
        drawn++;
        lvgl_said(w, h, last, s->name);
        last = s->name;
        if (sg_ui_overflowing(where, sizeof where)) {
          printf("DOES NOT FIT %dx%d %s%s %s: %s\n", w, h, lang == SG_LANG_EN ? "en" : "tr", dev ? " dev" : "", s->name, where);
          failures++;
        }
        {
          char what[96];
          snprintf(what, sizeof what, "%s%s %s", lang == SG_LANG_EN ? "en" : "tr", dev ? " dev" : "", s->name);
          failures += round_checks(disp, what, w, h);
          failures += whole_checks(disp, what, w, h);
          failures += pixel_checks(disp, rgb, what, w, h);
          failures += letter_checks(what, s->name, w, h);
          /* A rectangular menu's choices are in the letters a menu's choices take there: the text letters, or at a
           * denser step the small letters of that step. Never the usual step's small letters, which only the round
           * layout's two choices side by side take. */
          if (s->menu && !round_now) {
            lv_obj_t *choice[SG_UI_MENU_ITEMS];
            unsigned c, n = labels_named("choice", choice, SG_UI_MENU_ITEMS);
            for (c = 0; c < n && c < SG_UI_MENU_ITEMS; c++) {
              const lv_font_t *f = lv_obj_get_style_text_font(choice[c], 0);
              if (f != sg_ui_font(0, SG_UI_FONT_TEXT) && f != sg_ui_font(1, SG_UI_FONT_SMALL)) {
                printf("A MENU'S CHOICES ARE NOT IN A MENU'S LETTERS %dx%d %s\n", w, h, what);
                failures++;
                break;
              }
            }
          }
        }
        /* What must be whole is whole: the item line always ends in its time, the code and the fingerprint are
         * never cut, and a letter the font does not have is a question mark, not an empty box. */
        if (!s->menu && s->view.screen == SG_SCREEN_STATUS && s->body.item_count && s->body.items[s->view.item_index].name[0]) {
          char got[320];
          const char *tail = lang == SG_LANG_EN ? (s->view.item_index == 2 ? "5 h 7 min" : "12 min") : (s->view.item_index == 2 ? "5 sa 7 dk" : "12 dk");
          if (!sg_ui_text_of("item", got, sizeof got) || strlen(got) < strlen(tail) || strcmp(got + strlen(got) - strlen(tail), tail) != 0) {
            printf("ITEM LINE LOST ITS TIME %dx%d %s: \"%s\"\n", w, h, s->name, got);
            failures++;
          }
        }
        if (s->menu == 4 || s->menu == 5) {
          /* The setup network: its code for a phone is there, and its password is whole for a person who types it. */
          char got[320];
          if (!sg_ui_has("qr") || !sg_ui_text_of("secret", got, sizeof got) || strcmp(got, "wmw8wmw8wmw8") != 0 ||
              !sg_ui_text_of("whole", got, sizeof got) || !strstr(got, "SpaceGoat-W8MW")) {
            printf("THE SETUP SCREEN IS NOT WHOLE %dx%d %s\n", w, h, s->name);
            failures++;
          }
        }
        if (s->menu) {
          /* Nothing of the company is on a menu, whatever the view behind it holds; a secret is never cut. */
          char got[320];
          if (sg_ui_has("face") || sg_ui_text_of("top", got, sizeof got) || sg_ui_text_of("item", got, sizeof got)) {
            printf("THE STATUS SHOWS THROUGH A MENU %dx%d %s\n", w, h, s->name);
            failures++;
          }
          if (s->menu == 2 && (!sg_ui_text_of("secret", got, sizeof got) || strcmp(got, "0123 4567 89ab cdef\n0123 4567 89ab cdef") != 0)) {
            printf("THE SECRET IS NOT WHOLE %dx%d %s: \"%s\"\n", w, h, s->name, got);
            failures++;
          }
        }
        if (s->net_open && !sg_ui_text_of("badge", (char[320]){0}, 320)) {
          printf("THE OPEN DOOR IS NOT SAID %dx%d %s\n", w, h, s->name);
          failures++;
        }
        if (s->has_card) {
          /* A card always says that it is one, and never wears the status's face. */
          char got[320];
          if (!sg_ui_text_of("card-label", got, sizeof got) || strcmp(got, lang == SG_LANG_EN ? "Local card" : "Yerel kart") != 0) {
            printf("A CARD WITHOUT ITS LABEL %dx%d %s: \"%s\"\n", w, h, s->name, got);
            failures++;
          }
          if (sg_ui_has("face")) {
            printf("A CARD WITH THE STATUS FACE %dx%d %s\n", w, h, s->name);
            failures++;
          }
        }
        if (strcmp(s->name, "confirm-foreign-letters") == 0) {
          char got[320];
          if (!sg_ui_text_of("name", got, sizeof got) || strcmp(got, "?? ABC") != 0) {
            printf("UNKNOWN LETTERS ARE NOT QUESTION MARKS %dx%d: \"%s\"\n", w, h, got);
            failures++;
          }
        }
        if (argc > 1 && dev) continue;
        if (argc > 1) {
          char path[512];
          lv_refr_now(disp);
          snprintf(path, sizeof path, "%s/%dx%d-%s-%02d-%s.ppm", argv[1], w, h, lang == SG_LANG_EN ? "en" : "tr", (int)i, s->name);
          if (write_ppm(path, rgb, w, h)) return 2;
        }
        if (s->menu == 1 || s->menu == 4 || s->menu == 5) {
          /* What takes this board's own screen away ("Close" on the menu, "Cancel" on the setup screen), and a second
           * tap at the same spot on the flow's screen that comes back. After the frame is written: it draws. */
          lv_obj_t *choice[SG_UI_MENU_ITEMS];
          unsigned c, n;
          char what[96];
          sg_ui_draw(&frame);
          n = labels_named("choice", choice, SG_UI_MENU_ITEMS);
          snprintf(what, sizeof what, "%s%s %s", lang == SG_LANG_EN ? "en" : "tr", dev ? " dev" : "", s->name);
          for (c = 0; c < n && c < SG_UI_MENU_ITEMS; c++) {
            const char *said = lv_label_get_text(choice[c]);
            if (strcmp(said, sg_text_of((sg_lang)lang, s->menu == 1 ? SG_T_MENU_CLOSE : SG_T_RESET_NO)) == 0) {
              lv_area_t box;
              lv_obj_get_coords(lv_obj_get_parent(choice[c]), &box);
              failures += leave_checks(&box, (sg_lang)lang, what, w, h, &drawn);
            }
          }
        }
      }
    }
    failures += round_device_checks(disp, rgb, w, h, argc > 1 ? argv[1] : NULL, &drawn);
    failures += view_checks(disp, rgb, w, h, argc > 1 ? argv[1] : NULL, &drawn);
    lvgl_said(w, h, last, "the views");
    failures += polish_checks(disp, rgb, w, h, &drawn);
    lvgl_said(w, h, "the views", "the views (polish)");
    failures += hub_view_checks(disp, rgb, w, h, argc > 1 ? argv[1] : NULL, &drawn);
    lvgl_said(w, h, "the views (polish)", "the hub views");
    failures += dial_checks(disp, rgb, w, h, &drawn);
    lvgl_said(w, h, "the hub views", "the dial's own cases");
    if (round_now) {
      /* The cloud of a view, drawn frame by frame, and then a screen in place of the view. */
      sg_view views[16];
      shape_views(views, SG_LANG_EN);
      /* A dial's next frame differs from the last in its pill, its fill and its words, and only what changed is drawn. */
      const size_t bytes = (size_t)w * (size_t)h * 3u;
      uint8_t *before = malloc(bytes);
      if (!before) return 2;
      sg_view_forget();
      sg_view_draw(&views[3], SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      lv_refr_now(disp);
      memcpy(before, rgb, bytes);
      views[3].shape.fill = (uint8_t)(views[3].shape.fill + 9);
      sg_view_draw(&views[3], SG_LEVEL_CALM, "Example Ltd", VIEW_T + 1.0f / 30.0f, 700, 0, 3);
      lv_refr_now(disp);
      drawn += 2;
      if (memcmp(before, rgb, bytes) == 0) {
        printf("A VIEW'S NEXT FRAME IS THE SAME FRAME %dx%d\n", w, h);
        failures++;
      }
      free(before);
      failures += trace_checks(disp, rgb, "a view's next frame", w, h);
    }
    {
      /* The screens take the display back from the views, and nothing of a view stays behind. */
      sg_ui_frame frame;
      char where[64];
      memset(&frame, 0, sizeof frame);
      shots[13].view.status = &shots[13].body;
      frame.view = &shots[13].view;
      frame.fingerprint = FP;
      sg_ui_draw(&frame);
      drawn++;
      lvgl_said(w, h, "the hub views", shots[13].name);
      last = shots[13].name;
      if (sg_ui_has("cloud") || sg_ui_has("dot") || !sg_ui_has("face") || sg_ui_overflowing(where, sizeof where)) {
        printf("THE STATUS SCREEN DOES NOT TAKE THE DISPLAY BACK FROM A VIEW %dx%d\n", w, h);
        failures++;
      }
      failures += round_checks(disp, shots[13].name, w, h);
      failures += trace_checks(disp, rgb, "a screen after a view", w, h);
    }
    {
      /* A company whose data the core dropped (a refusal, a newer version: spec/device.md 7.5) leaves nothing in the
       * views' memory once another screen stands and the board has forgotten the views: not its name, not its
       * services' names, not the line under a gauge's number (a dial keeps that apart). Asked first with the views
       * still drawn, so that the check can fail. */
      static const char *const needles[] = {"Qorvex Holding", "Qorvexsvc", "Qorvexline"};
      sg_view named_views[2];
      sg_ui_frame frame;
      unsigned q, held = 0;
      named_views[0] = hub_view("hub-disks", SG_TONE_CALM, SG_SHAPE_BODIES, SG_LANG_TR);
      named_views[0].shape.count = 2;
      for (q = 0; q < 2; q++) {
        snprintf(named_views[0].shape.bodies[q].name, sizeof named_views[0].shape.bodies[q].name, "Qorvexsvc%u", q);
        named_views[0].shape.bodies[q].fill = (uint8_t)(40 + 20 * q);
        named_views[0].shape.bodies[q].size = 3;
      }
      named_views[1] = plain_view("quota", SG_VIEW_SERVICE, SG_SHAPE_RING, SG_LANG_TR);
      named_views[1].shape.fill = 15;
      set_line(&named_views[1], "*%15* Qorvexline dolu");
      sg_view_set_lang(SG_LANG_TR);
      for (q = 0; q < 2; q++) {
        unsigned n;
        sg_view_forget();
        sg_view_draw(&named_views[q], SG_LEVEL_CALM, "Qorvex Holding", VIEW_T, 300, 0, 3);
        lv_refr_now(disp);
        drawn++;
        for (n = 0; n < sizeof needles / sizeof needles[0]; n++) held += (unsigned)sg_view_cache_holds(needles[n]);
        if (sg_view_cache_empty()) {
          printf("THE VIEWS' MEMORY CHECK SEES NO FIGURE WHILE THE VIEW STANDS %dx%d (view %u)\n", w, h, q);
          failures++;
        }
        memset(&frame, 0, sizeof frame);
        frame.view = &shots[13].view;
        frame.fingerprint = FP;
        sg_ui_draw(&frame);
        sg_view_forget();
        drawn++;
        for (n = 0; n < sizeof needles / sizeof needles[0]; n++)
          if (sg_view_cache_holds(needles[n])) {
            printf("THE VIEWS KEEP \"%s\" AFTER THEY WERE FORGOTTEN %dx%d (view %u)\n", needles[n], w, h, q);
            failures++;
          }
        /* Nor its figures: the gauge's fill, a stream's peak, the steps' states and shares, the tones. */
        if (!sg_view_cache_empty()) {
          printf("THE VIEWS KEEP FIGURES AFTER THEY WERE FORGOTTEN %dx%d (view %u)\n", w, h, q);
          failures++;
        }
      }
      if (held < 3) {
        printf("THE VIEWS' MEMORY CHECK SEES NOTHING WHILE THE VIEWS STAND %dx%d: %u of the names\n", w, h, held);
        failures++;
      }
      sg_view_set_lang(SG_LANG_EN);
    }
    lv_display_delete(disp);
    lvgl_said(w, h, last, "no display");
    last = "nothing";
    if (round_now) {
      /* A second round display after the first is gone: its dials have their gauge too. */
      lv_display_t *again = sg_backend_headless(w, h, rgb);
      sg_view v = plain_view("quota", SG_VIEW_LOCAL, SG_SHAPE_RING, SG_LANG_EN);
      unsigned ring[HUE_COUNT];
      v.shape.fill = 62;
      if (!again || sg_ui_create(again, ttf, ttf_len) != 0) return 2;
      lv_obj_set_style_bg_color(lv_display_get_layer_bottom(again), lv_color_black(), 0);
      lv_obj_set_style_bg_opa(lv_display_get_layer_bottom(again), LV_OPA_COVER, 0);
      sg_view_forget();
      sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", VIEW_T, 300, 0, 3);
      lv_refr_now(again);

      drawn++;
      ring_hues(rgb, w, h, ring);
      if (ring[HUE_BLUE] < 100) {
        printf("A SECOND ROUND DISPLAY DRAWS NO GAUGE %dx%d: %u blue pixels on it\n", w, h, ring[HUE_BLUE]);
        failures++;
      }
      lv_display_delete(again);
      lvgl_said(w, h, "a second round display", "no display");
    }
  }
  round_now = 0;
  sg_ui_set_round(0);
  sg_ui_set_reset_erases_network(0);
  {
    /* The check itself is checked: something added to a full screen that cannot fit must be reported. */
    uint8_t *rgb = calloc(320 * 240, 3);
    lv_display_t *disp = sg_backend_headless(320, 240, rgb);
    sg_ui_frame frame;
    char where[64];
    lv_obj_t *extra;
    memset(&frame, 0, sizeof frame);
    frame.view = &shots[2].view;
    frame.fingerprint = FP;
    if (!disp || sg_ui_create(disp, ttf, ttf_len) != 0) return 2;
    sg_ui_draw(&frame);
    extra = lv_obj_create(lv_display_get_screen_active(disp));
    lv_obj_set_size(extra, 300, 200);
    if (!sg_ui_overflowing(where, sizeof where)) {
      printf("THE CHECK IS BLIND: a screen with 200 more pixels than it has was reported to fit\n");
      failures++;
    }
    lv_obj_delete(extra);
    if (sg_ui_overflowing(where, sizeof where)) {
      printf("THE CHECK CRIES WOLF: %s\n", where);
      failures++;
    }
    {
      /* A one-line label that hides most of its text, inside the screen. */
      lv_obj_t *cut = lv_label_create(lv_display_get_screen_active(disp));
      lv_obj_set_floating(cut, true);
      lv_label_set_long_mode(cut, LV_LABEL_LONG_MODE_DOTS);
      lv_obj_set_size(cut, 40, 14);
      lv_label_set_text(cut, "a text that cannot be read in forty pixels");
      if (!sg_ui_overflowing(where, sizeof where)) {
        printf("THE CHECK IS BLIND: a label that hides its text was reported to fit\n");
        failures++;
      }
    }
    lv_display_delete(disp);
  }
  {
    /* What is not one secret's digits never reaches the screen. */
    char text[SG_UI_SECRET_TEXT];
    char digits[40];
    int wrong = 0;
    snprintf(digits, sizeof digits, "%s", SHOWN_DIGITS);
    digits[31] = 0; /* one short */
    wrong |= sg_ui_secret_text(digits, text);
    snprintf(digits, sizeof digits, "%s0", SHOWN_DIGITS); /* one long */
    wrong |= sg_ui_secret_text(digits, text);
    snprintf(digits, sizeof digits, "%s", SHOWN_DIGITS);
    digits[31] = 'g'; /* not a hex digit */
    wrong |= sg_ui_secret_text(digits, text);
    wrong |= sg_ui_secret_text(NULL, text);
    if (wrong || text[0]) {
      printf("A SECRET THAT IS NOT ONE WAS TAKEN\n");
      failures++;
    }
  }
  lvgl_said(320, 240, "the check's own screens", "no display");
  if (sg_lvgl_errors()) printf("LVGL LOGGED %u ERROR LINE(S) IN ALL\n", sg_lvgl_errors());
  if (leave_reach_touch == 0) {
    /* Not one point of a box where a tap after the guard commits: the touch half of the leave checks would pass
     * whatever the guard did. */
    printf("THE LEAVE CHECKS CANNOT FAIL FOR A TOUCH\n");
    failures++;
  }
  if (leave_reach_key == 0) {
    printf("THE LEAVE CHECKS CANNOT FAIL FOR THE ENTER KEY\n");
    failures++;
  }
  printf("%d screens drawn, %d do not fit\n", drawn, failures);
  if (write_faults) printf("%d screenshots could not be written whole\n", write_faults);
  return failures || write_faults || sg_lvgl_errors() ? 1 : 0;
}
