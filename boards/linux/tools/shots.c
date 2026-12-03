/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Draws every screen at several sizes and in every language, without a window, and fails when anything on a screen
 * does not fit. With a directory as its argument it also writes each screen there as a PPM image, to be looked at.
 *   shots [out-dir]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui.h"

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
    menu->title = sg_text_of(lang, SG_T_SETUP_TITLE);
    menu->lines[0] = sg_text_of(lang, which == 5 ? SG_T_SETUP_FAILED : SG_T_SETUP_STEP);
    snprintf(text[0], 160, "%s: %s", sg_text_of(lang, SG_T_SETUP_NETWORK), "SpaceGoat-W8MW");
    menu->lines[1] = text[0];
    menu->lines[2] = "wmw8wmw8wmw8";
    menu->big_line = 2;
    snprintf(text[1], 160, sg_text_of(lang, SG_T_SETUP_LEFT), 15u);
    menu->lines[3] = text[1];
    menu->qr = "WIFI:T:WPA;S:SpaceGoat-W8MW;P:wmw8wmw8wmw8;;";
    menu->items[0] = sg_text_of(lang, SG_T_RESET_NO);
    menu->count = 1;
  } else if (which == 6) {
    menu->title = sg_text_of(lang, SG_T_SETUP_TITLE);
    menu->lines[0] = sg_text_of(lang, SG_T_SETUP_TRYING);
  } else if (which == 7) {
    /* The longest name a network can have, in the widest letters. */
    menu->title = sg_text_of(lang, SG_T_SETUP_TITLE);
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

int main(int argc, char **argv) {
  static const int sizes[][2] = {{320, 240}, {800, 480}, {1024, 768}, {1920, 1080}};
  static shot shots[96];
  size_t count = make_shots(shots), ttf_len = sg_font_ttf_len, i, k;
  const void *ttf = sg_font_ttf;
  int failures = 0, lang, drawn = 0, dev;
  lv_init();
  for (k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
    int w = sizes[k][0], h = sizes[k][1];
    uint8_t *rgb = calloc((size_t)(w * h), 3);
    lv_display_t *disp = sg_backend_headless(w, h, rgb);
    if (!rgb || !disp || sg_ui_create(disp, ttf, ttf_len) != 0) { fprintf(stderr, "cannot make a %dx%d display\n", w, h); return 2; }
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
        if (sg_ui_overflowing(where, sizeof where)) {
          printf("DOES NOT FIT %dx%d %s%s %s: %s\n", w, h, lang == SG_LANG_EN ? "en" : "tr", dev ? " dev" : "", s->name, where);
          failures++;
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
          if (!sg_ui_has("qr") || !sg_ui_text_of("secret", got, sizeof got) || strcmp(got, "wmw8wmw8wmw8") != 0) {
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
          FILE *f;
          lv_refr_now(disp);
          snprintf(path, sizeof path, "%s/%dx%d-%s-%02d-%s.ppm", argv[1], w, h, lang == SG_LANG_EN ? "en" : "tr", (int)i, s->name);
          f = fopen(path, "wb");
          if (!f) { fprintf(stderr, "cannot write %s\n", path); return 2; }
          fprintf(f, "P6\n%d %d\n255\n", w, h);
          fwrite(rgb, 3, (size_t)(w * h), f);
          fclose(f);
        }
      }
    }
    lv_display_delete(disp);
  }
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
  printf("%d screens drawn, %d do not fit\n", drawn, failures);
  return failures ? 1 : 0;
}
