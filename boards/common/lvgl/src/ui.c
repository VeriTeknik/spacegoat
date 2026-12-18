/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * The screens (spec/device.md, sections 7.5 and 8.2). One column on any display from 320x240 up; sizes follow the
 * display. A screen is described first as plain text and numbers (`model`), and built again only when that changes,
 * so that nothing of an earlier screen can stay behind: every build starts from an empty root.
 */
#include "ui.h"

#include <stdio.h>
#include <string.h>

#define COLOR_BG SG_UI_COLOR_BG
#define COLOR_TEXT SG_UI_COLOR_TEXT
#define COLOR_DIM SG_UI_COLOR_DIM
#define COLOR_CALM SG_UI_COLOR_CALM
#define COLOR_WARN SG_UI_COLOR_WARN
#define COLOR_CRITICAL SG_UI_COLOR_CRITICAL
#define COLOR_CLOSED SG_UI_COLOR_CLOSED
#define COLOR_BUTTON SG_UI_COLOR_BUTTON

#define LINES 8
#define TEXT_MAX 320

typedef enum { FACE_NONE, FACE_CALM, FACE_ATTENTIVE, FACE_SAD, FACE_NEUTRAL, FACE_OFFLINE } face_kind;

/* Everything that is on a screen. Two equal models are two equal screens. */
typedef struct {
  int screen;
  int face;
  uint32_t face_color;
  int frame_on;
  int focus_secondary;
  int dev_mode;
  uint32_t secondary_color;
  char banner[TEXT_MAX];
  char top[TEXT_MAX];      /* small and dim, one line */
  char title[TEXT_MAX];
  char big[TEXT_MAX];      /* the pairing code, or the company to confirm */
  int big_is_name;         /* a name is never shortened unless it cannot fit at all */
  char body[LINES][TEXT_MAX];
  int body_dim[LINES];
  char primary[TEXT_MAX], secondary[TEXT_MAX];
  /* An item of a critical headline, in parts: when the line is too long its name gives way, never its kind or
   * its time. */
  char item_head[64], item_name[SG_ITEM_NAME_POINTS * 4 + 1], item_tail[64];
  /* A card: its own frame and label, no face, no status colour. */
  int is_card, bar;
  /* The menu. */
  int is_menu, menu_count, menu_focus, menu_big, menu_pair;
  unsigned menu_whole; /* the lines never broken across lines */
  char menu_items[SG_UI_MENU_ITEMS][TEXT_MAX];
  char menu_qr[TEXT_MAX];
  char badge[TEXT_MAX]; /* "cards from the network are on" */
} model;

/* Set before sg_ui_create, which clears everything else. */
static int round_display;

static struct {
  lv_display_t *disp;
  lv_obj_t *root;  /* the screen; on a round display a child of the screen (round_room) */
  int32_t w, h;    /* the root's size */
  int32_t x, y;    /* where the root stands on the screen */
  int32_t side;    /* on a round display: the circle's diameter; it is centred on the screen */
  int32_t screen_w, screen_h;
  lv_font_t *font[2][5]; /* [density][small, text, title, big, tiny] */
  lv_font_t *display[2][3]; /* the display face: [density][small, text, title] */
  lv_font_t *list[SG_UI_LIST_SIZES];
  sg_ui_owner owner;     /* who built what is on the screen */
  model shown;
  int have_shown;
  lv_obj_t *primary, *secondary;
  lv_obj_t *items[SG_UI_MENU_ITEMS];
  lv_obj_t *round_lines[32]; /* on a round display: the lines round_fit fits, for the current build */
  uint32_t round_count;
} ui;

enum { F_SMALL = SG_UI_FONT_SMALL, F_TEXT = SG_UI_FONT_TEXT, F_TITLE = SG_UI_FONT_TITLE, F_BIG = SG_UI_FONT_BIG, F_TINY = SG_UI_FONT_TINY };

/* On a round display a design unit is the circle's diameter over ROUND_DESIGN: the sizes a 240 px tall screen is
 * designed for, made as large as they are on a screen as tall as the circle is wide. */
#define ROUND_DESIGN 240

static int32_t px(int32_t n) {
  int32_t v;
  if (round_display) v = n * ui.side / ROUND_DESIGN;
  else {
    int32_t by_w = n * ui.w / 320, by_h = n * ui.h / 240;
    v = by_w < by_h ? by_w : by_h;
  }
  return v > 0 ? v : 1;
}

void sg_ui_set_round(int round) { round_display = round != 0; }

int sg_ui_is_round(void) { return round_display; }

static int reset_erases_network;
void sg_ui_set_reset_erases_network(int on) { reset_erases_network = on != 0; }

/* Whether a point of the screen is inside the round display's circle, on its edge included. In halves of a pixel,
 * so that a centre between two pixels is exact. */
static int in_circle(int32_t x, int32_t y) {
  const int64_t dx = 2 * (int64_t)x - ui.screen_w, dy = 2 * (int64_t)y - ui.screen_h, d = ui.side;
  return dx * dx + dy * dy <= d * d;
}

/* How wide a box centred on the circle may be from row y1 to row y2 of the screen and still stand inside it, less
 * `inset` on each side. */
static int32_t chord(int32_t y1, int32_t y2, int32_t inset) {
  const int64_t top = 2 * (int64_t)y1 - ui.screen_h, bottom = 2 * ((int64_t)y2 + 1) - ui.screen_h;
  const int64_t far = top * top > bottom * bottom ? top * top : bottom * bottom, d = ui.side;
  int64_t half = 0, w;
  if (far >= d * d) return 0;
  /* The largest half width whose corners (on their outer edges) are inside: (2 half)^2 + far <= d^2. */
  while ((2 * (half + 1)) * (2 * (half + 1)) + far <= d * d) half++;
  w = 2 * (half - inset);
  return w > 0 ? (int32_t)w : 0;
}

/* Where the root stands on a round display: the circle's square, for the screens and the views alike. Each lays
 * itself out in the circle (the screens' lines as wide as the circle is where they stand, round_fit; the views as
 * view_draw.c says). */
static void round_room(int32_t *x, int32_t *y, int32_t *w, int32_t *h) {
  *w = *h = ui.side;
  *x = (ui.screen_w - *w) / 2;
  *y = (ui.screen_h - *h) / 2;
}

int32_t sg_ui_round_chord(int32_t y1, int32_t y2, int32_t inset) {
  return round_display ? chord(y1 + ui.y, y2 + ui.y, inset) : 0;
}

int sg_ui_create(lv_display_t *disp, const void *ttf, size_t ttf_len) {
  static const int32_t sizes[2][5] = {{12, 15, 20, 34, 10}, {11, 13, 17, 28, 9}};
  /* A round display's letters, in pixels on a circle 360 across (as many more as it is larger): the first as large as
   * on a 240 px tall screen made as tall as the circle is wide, the second (a screen with more on it) a fifth
   * smaller. */
  static const int32_t round_sizes[2][5] = {{18, 22, 30, 51, 15}, {15, 18, 24, 40, 13}};
  int d, i;
  memset(&ui, 0, sizeof ui);
  ui.disp = disp;
  ui.w = lv_display_get_horizontal_resolution(disp);
  ui.h = lv_display_get_vertical_resolution(disp);
  if (round_display) {
    ui.screen_w = ui.w;
    ui.screen_h = ui.h;
    ui.side = ui.w < ui.h ? ui.w : ui.h;
    round_room(&ui.x, &ui.y, &ui.w, &ui.h);
  }
  static const int32_t list_sizes[SG_UI_LIST_SIZES] = {12, 11, 10, 9, 8, 7, 6};
  for (d = 0; d < 2; d++) {
    for (i = 0; i < 5; i++) {
      ui.font[d][i] = lv_tiny_ttf_create_data(ttf, ttf_len, round_display ? round_sizes[d][i] * ui.side / 360 : px(sizes[d][i]));
      if (!ui.font[d][i]) return -1;
    }
    /* The display face at the same sizes; a letter it does not have is the plain face's. */
    for (i = 0; i < 3; i++) {
      ui.display[d][i] = lv_tiny_ttf_create_data(sg_display_ttf, sg_display_ttf_len, round_display ? round_sizes[d][i] * ui.side / 360 : px(sizes[d][i]));
      if (!ui.display[d][i]) return -1;
      ui.display[d][i]->fallback = ui.font[d][i];
    }
  }
  for (i = 0; i < SG_UI_LIST_SIZES; i++) {
    ui.list[i] = lv_tiny_ttf_create_data(ttf, ttf_len, px(list_sizes[i]));
    if (!ui.list[i]) return -1;
  }
  ui.root = lv_display_get_screen_active(disp);
  if (round_display) {
    /* The screen shows what the board draws beneath it; everything of this layer is in the circle. */
    lv_obj_t *screen = ui.root;
    lv_obj_remove_style_all(screen);
    lv_obj_set_scrollable(screen, false);
    lv_obj_set_style_bg_opa(screen, LV_OPA_TRANSP, 0);
    ui.root = lv_obj_create(screen);
    sg_ui_clean_root();
  }
  return 0;
}

/* ---- from a view to a model ---- */

static sg_text reason_text(sg_reason reason) {
  switch (reason) {
    case SG_REASON_NO_NETWORK: return SG_T_NO_NETWORK;
    case SG_REASON_NO_CLOCK: return SG_T_NO_CLOCK;
    case SG_REASON_NOT_OPEN: return SG_T_NOT_OPEN;
    case SG_REASON_BUSY: return SG_T_BUSY;
    case SG_REASON_UNREACHABLE: return SG_T_UNREACHABLE;
    case SG_REASON_TLS: return SG_T_TLS;
    case SG_REASON_UNEXPECTED: return SG_T_UNEXPECTED;
    case SG_REASON_REFUSED: return SG_T_REFUSED;
    case SG_REASON_PAIR_WAITING: return SG_T_PAIR_WAITING;
    case SG_REASON_STORAGE: return SG_T_STORAGE_FAULT;
    case SG_REASON_RNG: return SG_T_RNG_FAULT;
    default: return SG_T_COUNT;
  }
}

static sg_text kind_text(sg_kind kind) {
  switch (kind) {
    case SG_KIND_VPS: return SG_T_KIND_VPS;
    case SG_KIND_SERVER: return SG_T_KIND_SERVER;
    case SG_KIND_DOMAIN: return SG_T_KIND_DOMAIN;
    default: return SG_T_KIND_SERVICE;
  }
}

static void put(char *out, const char *text) { snprintf(out, TEXT_MAX, "%s", text ? text : ""); }

/* A name as the hub sent it, made drawable: a letter the font does not have is a question mark, never an empty box
 * and never a dropped name; anything that would break the line (a control character) is a space. The core only
 * hands out valid UTF-8; a byte that is not is a question mark as well. */
static void drawable(char *out, size_t cap, const char *name) {
  const unsigned char *p = (const unsigned char *)(name ? name : "");
  size_t used = 0;
  while (*p) {
    uint32_t cp = 0;
    size_t len = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0, i;
    lv_font_glyph_dsc_t glyph;
    int ok = len != 0;
    if (used + (len ? len : 1) >= cap) break;
    for (i = 1; ok && i < len; i++) if ((p[i] & 0xC0) != 0x80) ok = 0;
    if (!ok) {
      out[used++] = '?';
      p++;
      continue;
    }
    cp = len == 1 ? p[0] : len == 2 ? (uint32_t)(p[0] & 0x1F) : len == 3 ? (uint32_t)(p[0] & 0x0F) : (uint32_t)(p[0] & 0x07);
    for (i = 1; i < len; i++) cp = (cp << 6) | (uint32_t)(p[i] & 0x3F);
    if (cp < 0x20 || cp == 0x7F) out[used++] = ' ';
    else if (!lv_font_get_glyph_dsc(ui.font[0][F_TEXT], &glyph, cp, 0)) out[used++] = '?';
    else {
      memcpy(out + used, p, len);
      used += len;
    }
    p += len;
  }
  out[used] = 0;
}

static void how_long(sg_lang lang, uint64_t since, uint64_t now, char *out, size_t cap) {
  uint64_t minutes = now > since ? (now - since) / 60u : 0;
  if (minutes < 1) snprintf(out, cap, "%s", sg_text_of(lang, SG_T_FOR_NOW));
  else if (minutes < 60) snprintf(out, cap, sg_text_of(lang, SG_T_FOR_MIN), (unsigned)minutes);
  else if (minutes < 60 * 24) snprintf(out, cap, sg_text_of(lang, SG_T_FOR_HOUR), (unsigned)(minutes / 60), (unsigned)(minutes % 60));
  else snprintf(out, cap, sg_text_of(lang, SG_T_FOR_DAY), (unsigned)(minutes / (60 * 24)));
}

static void describe(const sg_ui_frame *fr, model *m) {
  const sg_flow_view *v = fr->view;
  sg_lang lang = fr->lang;
  memset(m, 0, sizeof *m);
  m->screen = (int)v->screen;
  m->dev_mode = fr->dev_mode;
  if (fr->dev_mode) put(m->banner, sg_text_of(lang, SG_T_DEV_MODE));
  m->secondary_color = COLOR_BUTTON;
  m->bar = -1;
  m->menu_big = -1;
  if (fr->net_open) put(m->badge, sg_text_of(lang, SG_T_NET_BADGE));
  if (fr->menu) {
    /* The menu stands in front of everything; nothing of the view is described. */
    int i;
    m->is_menu = 1;
    m->screen = -1;
    put(m->title, fr->menu->title);
    for (i = 0; i < SG_UI_MENU_LINES && i < LINES; i++) if (fr->menu->lines[i]) put(m->body[i], fr->menu->lines[i]);
    m->menu_big = fr->menu->big_line;
    m->menu_whole = fr->menu->whole_lines;
    m->menu_count = fr->menu->count > SG_UI_MENU_ITEMS ? SG_UI_MENU_ITEMS : fr->menu->count;
    for (i = 0; i < m->menu_count; i++) put(m->menu_items[i], fr->menu->items[i]);
    m->menu_focus = fr->menu->focus;
    m->menu_pair = round_display && fr->menu->side_by_side; /* a pair row exists on a round display only */
    if (fr->menu->qr) put(m->menu_qr, fr->menu->qr);
    return;
  }
  if (fr->card && v->screen == SG_SCREEN_STATUS && v->status) {
    /* Drawn only over a status screen the flow handed out, never over anything else. */
    m->is_card = 1;
    put(m->top, sg_text_of(lang, SG_T_CARD_LABEL));
    drawable(m->title, TEXT_MAX, fr->card->title);
    drawable(m->big, TEXT_MAX, fr->card->value);
    if (fr->card->note[0]) {
      drawable(m->body[2], TEXT_MAX, fr->card->note);
      m->body_dim[2] = 1;
    }
    m->bar = fr->card->bar;
    return;
  }
  switch (v->screen) {
    case SG_SCREEN_STARTING:
      put(m->title, sg_text_of(lang, SG_T_STARTING));
      break;
    case SG_SCREEN_NO_NETWORK:
      put(m->title, sg_text_of(lang, SG_T_NO_NETWORK));
      put(m->body[0], sg_text_of(lang, fr->no_network_hint < SG_T_COUNT && fr->no_network_hint != 0 ? fr->no_network_hint : SG_T_NO_NETWORK_HOST_HINT));
      m->body_dim[0] = 1;
      break;
    case SG_SCREEN_PAIRING: {
      put(m->title, sg_text_of(lang, SG_T_PAIR_TITLE));
      put(m->body[0], sg_text_of(lang, SG_T_PAIR_STEP1));
      if (v->code && strlen(v->code) == SG_CODE_LEN) snprintf(m->big, TEXT_MAX, "%.4s %.4s", v->code, v->code + 4);
      put(m->body[1], sg_text_of(lang, SG_T_PAIR_STEP2));
      snprintf(m->body[2], TEXT_MAX, "%s: %s", sg_text_of(lang, SG_T_PAIR_FINGERPRINT), fr->fingerprint ? fr->fingerprint : "");
      if (v->remaining_s >= 0) {
        snprintf(m->body[3], TEXT_MAX, "%s: %d:%02d", sg_text_of(lang, SG_T_PAIR_REMAINING), (int)(v->remaining_s / 60), (int)(v->remaining_s % 60));
        m->body_dim[3] = 1;
      }
      if (reason_text(v->reason) != SG_T_COUNT) {
        put(m->body[4], sg_text_of(lang, reason_text(v->reason)));
        m->body_dim[4] = 2; /* a warning: never the least visible line */
      }
      break;
    }
    case SG_SCREEN_CONNECTING:
      put(m->title, sg_text_of(lang, SG_T_PAIRED_TITLE));
      put(m->body[0], sg_text_of(lang, SG_T_READING));
      m->body_dim[0] = 1;
      break;
    case SG_SCREEN_CONFIRM:
      put(m->title, sg_text_of(lang, SG_T_CONFIRM_TITLE));
      put(m->body[0], sg_text_of(lang, SG_T_CONFIRM_BODY));
      m->body_dim[0] = 1;
      drawable(m->big, TEXT_MAX, v->company);
      m->big_is_name = 1;
      snprintf(m->body[1], TEXT_MAX, "%s: %s", sg_text_of(lang, SG_T_PAIR_FINGERPRINT), fr->fingerprint ? fr->fingerprint : "");
      m->body_dim[1] = 1;
      put(m->primary, sg_text_of(lang, SG_T_CONFIRM_NO));
      put(m->secondary, sg_text_of(lang, SG_T_CONFIRM_YES));
      m->secondary_color = COLOR_CALM;
      break;
    case SG_SCREEN_STATUS: {
      const sg_status_body *b = v->status;
      sg_text head = SG_T_HEAD_STALE;
      if (!b) break; /* the flow never hands this out; nothing is drawn rather than something guessed */
      m->face = FACE_NEUTRAL;
      m->face_color = COLOR_CLOSED;
      switch (b->label) {
        case SG_LABEL_ALL_CALM: m->face = FACE_CALM; m->face_color = COLOR_CALM; head = SG_T_HEAD_CALM; break;
        case SG_LABEL_DECISIONS_PENDING: m->face = FACE_ATTENTIVE; m->face_color = COLOR_WARN; head = SG_T_HEAD_DECISIONS; break;
        case SG_LABEL_UNREACHABLE: m->face = FACE_SAD; m->face_color = COLOR_CRITICAL; head = SG_T_HEAD_DOWN; break;
        case SG_LABEL_NO_MONITORING: head = SG_T_HEAD_NO_MONITORING; break;
        case SG_LABEL_MONITORING_PAUSED: head = SG_T_HEAD_PAUSED; break;
        case SG_LABEL_MONITORING_STALE: head = SG_T_HEAD_STALE; break;
      }
      drawable(m->top, TEXT_MAX, b->company);
      /* The texts without a number ignore the argument. */
      snprintf(m->title, TEXT_MAX, sg_text_of(lang, head), (unsigned)b->count);
      if (b->level == SG_LEVEL_CRITICAL) {
        if (b->item_count && v->item_index < b->item_count) {
          const sg_status_item *item = &b->items[v->item_index];
          char since[48];
          how_long(lang, item->since_unix, fr->wall_unix, since, sizeof since);
          if (item->name[0]) {
            snprintf(m->item_head, sizeof m->item_head, "%s: ", sg_text_of(lang, kind_text(item->kind)));
            drawable(m->item_name, sizeof m->item_name, item->name);
            snprintf(m->item_tail, sizeof m->item_tail, ", %s", since);
            snprintf(m->body[0], TEXT_MAX, "%s%s%s", m->item_head, m->item_name, m->item_tail);
          } else {
            snprintf(m->body[0], TEXT_MAX, "%s, %s", sg_text_of(lang, kind_text(item->kind)), since);
          }
        }
        /* "N more" follows an item; with no item listed the headline's own number says it all. */
        if (b->item_count && b->count > b->item_count) {
          snprintf(m->body[1], TEXT_MAX, sg_text_of(lang, SG_T_MORE), (unsigned)(b->count - b->item_count));
          m->body_dim[1] = 1;
        }
        m->frame_on = v->flash_on;
      }
      break;
    }
    case SG_SCREEN_OFFLINE:
      m->face = FACE_OFFLINE;
      m->face_color = COLOR_CLOSED;
      put(m->title, sg_text_of(lang, SG_T_OFFLINE_TITLE));
      if (reason_text(v->reason) != SG_T_COUNT) put(m->body[0], sg_text_of(lang, reason_text(v->reason)));
      m->body_dim[0] = 1;
      put(m->body[1], sg_text_of(lang, SG_T_OFFLINE_NOTE));
      m->body_dim[1] = 1;
      break;
    case SG_SCREEN_REFUSED:
      put(m->title, sg_text_of(lang, SG_T_REVOKED_TITLE));
      put(m->body[0], sg_text_of(lang, SG_T_REVOKED_BODY));
      m->body_dim[0] = 1;
      put(m->primary, sg_text_of(lang, SG_T_REPAIR_BUTTON));
      break;
    case SG_SCREEN_UPDATE_NEEDED:
      put(m->title, sg_text_of(lang, SG_T_UPDATE_TITLE));
      put(m->body[0], sg_text_of(lang, SG_T_UPDATE_BODY));
      m->body_dim[0] = 1;
      break;
    case SG_SCREEN_RESET_CONFIRM:
      put(m->title, sg_text_of(lang, SG_T_RESET_TITLE));
      put(m->body[0], sg_text_of(lang, reset_erases_network ? SG_T_RESET_BODY : SG_T_RESET_BODY_HOST));
      m->body_dim[0] = 1;
      put(m->primary, sg_text_of(lang, SG_T_RESET_NO));
      put(m->secondary, sg_text_of(lang, SG_T_RESET_YES));
      m->secondary_color = COLOR_CRITICAL;
      break;
    case SG_SCREEN_HALT:
      put(m->title, sg_text_of(lang, SG_T_STOPPED));
      if (fr->halt_text < SG_T_COUNT && fr->halt_text != 0) put(m->body[0], sg_text_of(lang, fr->halt_text));
      else if (v->reason == SG_REASON_STORAGE) put(m->body[0], sg_text_of(lang, SG_T_STORAGE_FAULT_HOST));
      else if (reason_text(v->reason) != SG_T_COUNT) put(m->body[0], sg_text_of(lang, reason_text(v->reason)));
      m->body_dim[0] = 1;
      break;
  }
  /* The focus is only ever on a button that is there. */
  m->focus_secondary = fr->focus_secondary && m->secondary[0] ? 1 : 0;
}

/* ---- from a model to objects ---- */

static void plain(lv_obj_t *obj) {
  lv_obj_remove_style_all(obj);
  lv_obj_set_scrollable(obj, false);
  lv_obj_set_clickable(obj, false);
}

static lv_obj_t *text(lv_obj_t *parent, const char *name, const char *value, const lv_font_t *font, uint32_t color) {
  lv_obj_t *label = lv_label_create(parent);
  lv_obj_set_user_data(label, (void *)(uintptr_t)name);
  lv_obj_set_width(label, lv_pct(100));
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_WRAP);
  lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_font(label, font, 0);
  lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
  lv_label_set_text(label, value);
  return label;
}

/* One line; what does not fit ends in "...". */
static lv_obj_t *line(lv_obj_t *parent, const char *name, const char *value, const lv_font_t *font, uint32_t color) {
  lv_obj_t *label = text(parent, name, value, font, color);
  lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_height(label, lv_font_get_line_height(font));
  return label;
}

static lv_obj_t *button(lv_obj_t *parent, const char *name, const char *value, const lv_font_t *font, uint32_t color, int focused) {
  lv_obj_t *box = lv_obj_create(parent), *label;
  plain(box);
  lv_obj_set_user_data(box, (void *)(uintptr_t)name);
  lv_obj_set_size(box, lv_pct(47), LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(box, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(box, px(6), 0);
  lv_obj_set_style_pad_ver(box, px(8), 0);
  lv_obj_set_style_pad_hor(box, px(4), 0);
  /* The focus is a white edge inside the button's own box, so that it changes no size. */
  lv_obj_set_style_border_width(box, px(2), 0);
  lv_obj_set_style_border_color(box, lv_color_hex(focused ? COLOR_TEXT : color), 0);
  label = text(box, name, value, font, COLOR_TEXT);
  lv_obj_center(label);
  return box;
}

static void face(lv_obj_t *parent, int kind, uint32_t color) {
  int32_t d = px(72), eye = px(8);
  lv_obj_t *head = lv_obj_create(parent), *left, *right, *mouth;
  plain(head);
  lv_obj_set_user_data(head, (void *)(uintptr_t) "face");
  lv_obj_set_size(head, d, d);
  lv_obj_set_style_radius(head, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(head, lv_color_hex(color), 0);
  lv_obj_set_style_bg_opa(head, LV_OPA_COVER, 0);
  left = lv_obj_create(head);
  right = lv_obj_create(head);
  plain(left);
  plain(right);
  lv_obj_set_size(left, eye, kind == FACE_OFFLINE ? eye / 3 + 1 : eye);
  lv_obj_set_size(right, eye, kind == FACE_OFFLINE ? eye / 3 + 1 : eye);
  lv_obj_set_style_radius(left, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_radius(right, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(left, lv_color_hex(COLOR_BG), 0);
  lv_obj_set_style_bg_color(right, lv_color_hex(COLOR_BG), 0);
  lv_obj_set_style_bg_opa(left, LV_OPA_COVER, 0);
  lv_obj_set_style_bg_opa(right, LV_OPA_COVER, 0);
  lv_obj_align(left, LV_ALIGN_CENTER, -d / 5, -d / 8);
  lv_obj_align(right, LV_ALIGN_CENTER, d / 5, -d / 8);
  if (kind == FACE_CALM || kind == FACE_SAD) {
    int32_t m = d / 2;
    mouth = lv_arc_create(head);
    lv_obj_remove_style(mouth, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(mouth, false);
    lv_obj_set_size(mouth, m, m);
    lv_obj_set_style_arc_width(mouth, px(4), LV_PART_MAIN);
    lv_obj_set_style_arc_color(mouth, lv_color_hex(COLOR_BG), LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(mouth, true, LV_PART_MAIN);
    lv_obj_set_style_arc_opa(mouth, LV_OPA_TRANSP, LV_PART_INDICATOR);
    if (kind == FACE_CALM) {
      lv_arc_set_bg_angles(mouth, 30, 150);
      lv_obj_align(mouth, LV_ALIGN_CENTER, 0, d / 20);
    } else {
      /* The upper part of a smaller circle, kept inside the head. */
      lv_obj_set_size(mouth, d * 2 / 5, d * 2 / 5);
      lv_arc_set_bg_angles(mouth, 210, 330);
      lv_obj_align(mouth, LV_ALIGN_CENTER, 0, d * 3 / 10 - 1);
    }
  } else {
    mouth = lv_obj_create(head);
    plain(mouth);
    lv_obj_set_size(mouth, d / 3, px(4));
    lv_obj_set_style_radius(mouth, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(mouth, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(mouth, LV_OPA_COVER, 0);
    lv_obj_align(mouth, LV_ALIGN_CENTER, 0, d / 5);
  }
}

static int32_t width_of(const char *value, const lv_font_t *font) {
  lv_point_t size;
  lv_text_get_size(&size, value, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
  return size.x;
}

/* "kind: name, time" in `width`: the name loses characters from its end, and says so with "...". */
static void fit_item(const model *m, const lv_font_t *font, int32_t width, char *out, size_t cap) {
  char name[sizeof m->item_name];
  size_t len;
  snprintf(name, sizeof name, "%s", m->item_name);
  snprintf(out, cap, "%s%s%s", m->item_head, name, m->item_tail);
  len = strlen(name);
  while (len > 0 && width_of(out, font) > width) {
    do len--; while (len > 0 && ((unsigned char)name[len] & 0xC0) == 0x80);
    name[len] = 0;
    snprintf(out, cap, "%s%s...%s", m->item_head, name, m->item_tail);
  }
}

static const char *name_of(lv_obj_t *obj, const char *fallback) {
  return lv_obj_get_user_data(obj) ? (const char *)lv_obj_get_user_data(obj) : fallback;
}

/* A text that is made to give way when it cannot fit, and says so with "...": the company on the status screen, and
 * whatever is named with "-cut" at its end. */
static int may_be_cut(const char *name) {
  size_t len = strlen(name);
  return strcmp(name, "top") == 0 || (len > 4 && strcmp(name + len - 4, "-cut") == 0);
}

/* `own` is `name`, or `name` made to give way. */
static int is_named(const char *own, const char *name) {
  size_t len = strlen(name);
  return own && (strcmp(own, name) == 0 || (strncmp(own, name, len) == 0 && strcmp(own + len, "-cut") == 0));
}

/* Whether everything on the screen is where it can be seen: inside the screen, inside what holds it, and, for a
 * label, showing all of its text. Only the two lines made to give way (the company on the status screen, and a
 * name too long even for the small letters) may be cut. */
static int fits_in(lv_obj_t *obj, const lv_area_t *within, const char **where) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  lv_area_t a;
  lv_obj_get_coords(obj, &a);
  if (a.x1 < within->x1 || a.y1 < within->y1 || a.x2 > within->x2 || a.y2 > within->y2) {
    *where = name_of(obj, "an object");
    return 0;
  }
  if (lv_obj_check_type(obj, &lv_label_class)) {
    const char *name = name_of(obj, "a label");
    lv_point_t size;
    lv_text_get_size(&size, lv_label_get_text(obj), lv_obj_get_style_text_font(obj, 0), 0, lv_obj_get_style_text_line_space(obj, 0),
                     lv_obj_get_content_width(obj), LV_TEXT_FLAG_NONE);
    if (size.y > lv_obj_get_content_height(obj) + 1 && !may_be_cut(name)) {
      *where = name;
      return 0;
    }
  }
  if (lv_obj_check_type(obj, &lv_spangroup_class)) {
    const char *name = name_of(obj, "a span group");
    if (lv_spangroup_get_expand_height(obj, lv_obj_get_content_width(obj)) > lv_obj_get_content_height(obj) + 1 && !may_be_cut(name)) {
      *where = name;
      return 0;
    }
  }
  /* Inside what holds it means inside its room, not its edge: nothing runs into a padding or under the frame. */
  lv_obj_get_content_coords(obj, &a);
  for (i = 0; i < n; i++) if (!fits_in(lv_obj_get_child(obj, (int32_t)i), &a, where)) return 0;
  return 1;
}

/* On a round display: whether everything under `obj` stands inside the circle, its four corners on their outer
 * edges. The root of the screens is the circle itself and is not asked. */
static int in_round(lv_obj_t *obj, const char **where) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  if (obj != ui.root) {
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    if (!in_circle(a.x1, a.y1) || !in_circle(a.x2 + 1, a.y1) || !in_circle(a.x1, a.y2 + 1) || !in_circle(a.x2 + 1, a.y2 + 1)) {
      *where = name_of(obj, "an object");
      return 0;
    }
  }
  for (i = 0; i < n; i++) if (!in_round(lv_obj_get_child(obj, (int32_t)i), where)) return 0;
  return 1;
}

static int fits(const char **where) {
  lv_area_t room = {ui.x, ui.y, ui.x + ui.w - 1, ui.y + ui.h - 1};
  if (!fits_in(ui.root, &room, where)) return 0;
  return !round_display || in_round(ui.root, where);
}

/* Whether every line of a menu that is never broken (and its big line) stands on one line beside the code in `row`:
 * the room the row leaves the code, against the line as wide as its font draws it. */
static int whole_beside(const model *m, lv_obj_t *row, lv_obj_t *code, const lv_font_t *font, const lv_font_t *big) {
  int32_t room;
  int i;
  lv_obj_update_layout(ui.root);
  room = lv_obj_get_content_width(row) - lv_obj_get_width(code) - lv_obj_get_style_pad_column(row, 0);
  for (i = 0; i < SG_UI_MENU_LINES; i++) {
    lv_point_t size;
    if (!m->body[i][0] || (i != m->menu_big && !(m->menu_whole & (1u << i)))) continue;
    lv_text_get_size(&size, m->body[i], i == m->menu_big ? big : font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (size.x > room) return 0;
  }
  return 1;
}

/* On a round display the screen is one centred column whose every line is as wide as the circle is where that line
 * stands: whatever is as wide as the root (a text, a button, a band, a row of buttons) is narrowed to the circle's
 * width at the end of it farther from the middle. A line made narrower may take more lines and move the others, so
 * this is done again until nothing changes, at most ROUND_PASSES times; what still does not fit is fits()'s to say. */
#define ROUND_PASSES 12
#define ROUND_LINES ((uint32_t)(sizeof ui.round_lines / sizeof ui.round_lines[0]))
static void round_fit(void) {
  const int32_t inset = px(6);
  lv_obj_t **wide = ui.round_lines;
  uint32_t i, j, count, n = lv_obj_get_child_count(ui.root);
  int pass;
  /* The lines are the root's children as wide as the root when they were made. The first call gives them widths of
   * their own, so they are kept for the build (sg_ui_clean_root forgets them): a later call, after a line has grown
   * taller or longer, fits every one of them again, not only those made since. */
  for (i = 0; i < n && ui.round_count < ROUND_LINES; i++) {
    lv_obj_t *child = lv_obj_get_child(ui.root, (int32_t)i);
    if (lv_obj_get_style_width(child, 0) != lv_pct(100)) continue;
    for (j = 0; j < ui.round_count; j++) if (wide[j] == child) break;
    if (j == ui.round_count) wide[ui.round_count++] = child;
  }
  count = ui.round_count;
  for (pass = 0; pass < ROUND_PASSES; pass++) {
    int changed = 0;
    lv_obj_update_layout(ui.root);
    for (i = 0; i < count; i++) {
      lv_area_t a;
      int32_t want;
      lv_obj_get_coords(wide[i], &a);
      want = chord(a.y1, a.y2, inset);
      if (want > lv_obj_get_content_width(ui.root)) want = lv_obj_get_content_width(ui.root);
      /* A column too tall for the circle would narrow its ends to nothing and grow without end: no line is made
       * narrower than a third of the circle, and the column is left to fits() to refuse. */
      if (want < ui.side / 3) want = ui.side / 3;
      if (lv_obj_get_width(wide[i]) == want) continue;
      lv_obj_set_width(wide[i], want);
      changed = 1;
    }
    if (!changed) break;
  }
  lv_obj_update_layout(ui.root);
}

/* Room that grows to push what follows it down; a round display's column is centred instead, where the circle is
 * widest. */
static void add_gap(lv_obj_t *parent) {
  lv_obj_t *gap;
  if (round_display) return;
  gap = lv_obj_create(parent);
  plain(gap);
  lv_obj_set_size(gap, 1, 0);
  lv_obj_set_flex_grow(gap, 1);
}

/* The code a phone reads, dark on light with a light border, as a reader expects, whatever the screen's own colours
 * are: four of its squares on every side. The text this code holds always makes 33 squares a side. */
static lv_obj_t *qr_code(lv_obj_t *parent, const char *value, int32_t square, int32_t border) {
  lv_obj_t *code = lv_qrcode_create(parent);
  lv_obj_set_user_data(code, (void *)(uintptr_t) "qr");
  lv_qrcode_set_size(code, square * 33);
  lv_qrcode_set_dark_color(code, lv_color_black());
  lv_qrcode_set_light_color(code, lv_color_white());
  lv_qrcode_update(code, value, (uint32_t)strlen(value));
  lv_obj_set_style_border_color(code, lv_color_white(), 0);
  lv_obj_set_style_border_width(code, square * border, 0);
  return code;
}

/* On a round display the board's warning lines stand under what the screen says, above its buttons, where the circle
 * is wide enough for them: at its top or bottom edge it is narrower than they are long. They may take two lines, and
 * on a screen with more on it the smallest letters. */
static void round_warnings(const model *m, int density) {
  const lv_font_t *warn = density ? ui.font[1][F_TINY] : ui.font[0][F_SMALL];
  if (!round_display) return;
  if (m->banner[0]) text(ui.root, "banner", m->banner, warn, COLOR_WARN);
  if (m->badge[0]) text(ui.root, "badge", m->badge, warn, COLOR_WARN);
}

/* The two buttons of `row` as tall as the taller one. */
static void same_height(lv_obj_t *row) {
  int32_t tall;
  lv_obj_update_layout(row);
  tall = lv_obj_get_height(ui.primary) > lv_obj_get_height(ui.secondary) ? lv_obj_get_height(ui.primary) : lv_obj_get_height(ui.secondary);
  lv_obj_set_height(ui.primary, tall);
  lv_obj_set_height(ui.secondary, tall);
}

/* `density` 0: the usual sizes; 1: smaller letters; 2: smaller letters, a smaller code, and a name cut to what fits;
 * 3 (a round display only): as 2, with the setup network's code at its smallest. */
static void build(const model *m, int density) {
  const int d = density ? 1 : 0;
  const lv_font_t *small = ui.font[d][F_SMALL], *body = ui.font[d][F_TEXT], *title = ui.font[d][F_TITLE], *big = ui.font[d][F_BIG];
  lv_obj_t *root = ui.root, *column, *item = NULL;
  int i;
  sg_ui_clean_root();
  ui.primary = ui.secondary = NULL;
  /* The frame of a fresh alert takes its room whether it is lit or not: lighting it moves nothing. */
  lv_obj_set_style_border_width(root, px(4), 0);
  /* A card has a frame of its own, in no status colour, for as long as it stands. */
  lv_obj_set_style_border_color(root, lv_color_hex(m->is_card ? COLOR_CLOSED : m->frame_on ? COLOR_CRITICAL : COLOR_BG), 0);
  lv_obj_set_style_pad_all(root, px(6), 0);
  /* On a wide display the column stays as wide as on a 4:3 one: a line of 150 letters is not read. */
  if (ui.w > ui.h * 4 / 3) lv_obj_set_style_pad_hor(root, (ui.w - ui.h * 4 / 3) / 2 + px(6), 0);
  lv_obj_set_flex_flow(root, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(root, round_display ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  /* A round display's column, once its letters are the smaller ones, also stands closer. */
  lv_obj_set_style_pad_row(root, px(round_display && density >= 2 ? 1 : density ? 2 : 4), 0);

  if (!round_display) {
    if (m->banner[0]) line(root, "banner", m->banner, small, COLOR_WARN);
    if (m->badge[0]) line(root, "badge", m->badge, small, COLOR_WARN);
  }
  for (i = 0; i < SG_UI_MENU_ITEMS; i++) ui.items[i] = NULL;
  if (m->is_menu) {
    lv_obj_t *list;
    lv_obj_t *lines = root;
    /* On a round display a code takes the top of the circle: what the screen is, the code and its lines say. */
    if (m->title[0] && !(round_display && m->menu_qr[0])) text(root, "title", m->title, title, COLOR_TEXT);
    if (m->menu_qr[0] && round_display) {
      /* The code at the top of the circle, its lines under it, as large as a phone reads from further away than the
       * square's three pixels a square allowed: four pixels to one of its squares on a 360 px circle (as many more as
       * the circle is larger), in a light border of four squares, or of two (as many readers need) when the lines do
       * not fit under it otherwise; three pixels only when even that does not fit. */
      int32_t square = ui.side * (density >= 3 ? 3 : 4) / 360;
      qr_code(root, m->menu_qr, square > 0 ? square : 1, density >= 2 ? 2 : 4);
    } else if (m->menu_qr[0]) {
      /* The code a phone reads, and beside it the same thing in letters for a person who types it. */
      lv_obj_t *row = lv_obj_create(root), *code;
      /* The code and, around it, the light border a reader needs. */
      int32_t whole = ui.h * (density >= 2 ? 42 : 52) / 100;
      int32_t square = whole / 41 > 0 ? whole / 41 : 1;
      plain(row);
      lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
      lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
      lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_column(row, px(8), 0);
      code = qr_code(row, m->menu_qr, square, 4);
      lines = lv_obj_create(row);
      plain(lines);
      lv_obj_set_height(lines, LV_SIZE_CONTENT);
      lv_obj_set_flex_grow(lines, 1);
      lv_obj_set_flex_flow(lines, LV_FLEX_FLOW_COLUMN);
      lv_obj_set_flex_align(lines, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_row(lines, px(density ? 2 : 4), 0);
      if (!whole_beside(m, row, code, density ? small : body, title)) {
        /* A line that is never broken does not fit beside the code (a small display): the lines go below it, across
         * the whole width. */
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_style_pad_row(row, px(density ? 2 : 4), 0);
        lv_obj_set_flex_grow(lines, 0);
        lv_obj_set_width(lines, lv_pct(100));
      }
    }
    int order[SG_UI_MENU_LINES], count = 0;
    if (round_display && m->menu_qr[0] && m->menu_big >= 0 && m->menu_big < SG_UI_MENU_LINES) {
      /* Under a code on a round display the big line comes first, then the others, and the first line (what to do)
       * last. */
      order[count++] = m->menu_big;
      for (i = 1; i < SG_UI_MENU_LINES; i++) if (i != m->menu_big) order[count++] = i;
      if (m->menu_big != 0) order[count++] = 0;
    } else {
      for (i = 0; i < SG_UI_MENU_LINES; i++) order[count++] = i;
    }
    for (i = 0; i < count; i++) {
      const int k = order[i];
      if (!m->body[k][0]) continue;
      /* A secret to be read off the screen is large and never cut; the rest is small print. */
      text(lines, k == m->menu_big ? "secret" : m->menu_whole & (1u << k) ? "whole" : "body", m->body[k], k == m->menu_big ? title : (density ? small : body),
           k == m->menu_big ? COLOR_TEXT : COLOR_DIM);
    }
    round_warnings(m, density);
    add_gap(root);
    if (round_display && m->menu_pair && m->menu_count == 2) {
      /* Two choices the menu asks to stand side by side: on one line of the column, the first on the left half of
       * the circle. Under a code the circle has no room for two lines of choices without making the code smaller than
       * a phone reads from further away. */
      list = lv_obj_create(root);
      plain(list);
      lv_obj_set_user_data(list, (void *)(uintptr_t) "choices");
      lv_obj_set_size(list, lv_pct(100), LV_SIZE_CONTENT);
      lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW);
      lv_obj_set_flex_align(list, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
      lv_obj_set_style_pad_column(list, px(4), 0);
    } else if (round_display) {
      /* Each choice a line of the circle's column, as wide as the circle is where it stands. */
      list = root;
    } else {
      list = lv_obj_create(root);
      plain(list);
      lv_obj_set_user_data(list, (void *)(uintptr_t) "menu");
      lv_obj_set_size(list, lv_pct(100), LV_SIZE_CONTENT);
      lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
      lv_obj_set_style_pad_row(list, px(density ? 2 : 3), 0);
    }
    for (i = 0; i < m->menu_count; i++) {
      ui.items[i] = button(list, "choice", m->menu_items[i], density || (round_display && list != root) ? small : body, COLOR_BUTTON, i == m->menu_focus);
      if (round_display && list != root) {
        lv_obj_set_width(ui.items[i], 1);
        lv_obj_set_flex_grow(ui.items[i], 1);
      } else {
        lv_obj_set_width(ui.items[i], lv_pct(100));
      }
      lv_obj_set_style_pad_ver(ui.items[i], px(density ? 3 : 5), 0);
    }
    if (round_display) round_fit();
    lv_obj_update_layout(root);
    return;
  }
  if (m->top[0] && m->is_card) {
    /* The label of a card is a band across the screen, not a line of small letters where the company's name
     * stands on the status: from across a room a card does not look like a status that lost its face. */
    lv_obj_t *band = lv_obj_create(root), *label;
    plain(band);
    lv_obj_set_user_data(band, (void *)(uintptr_t) "band");
    lv_obj_set_size(band, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(band, lv_color_hex(COLOR_CLOSED), 0);
    lv_obj_set_style_bg_opa(band, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_ver(band, px(3), 0);
    label = line(band, "card-label", m->top, title, COLOR_BG); /* not one of the lines that may be cut */
    (void)label;
  } else if (m->top[0]) line(root, "top", m->top, body, COLOR_DIM);

  /* What the screen says sits in the middle of the room the buttons leave. */
  add_gap(root);
  column = root;
  if (m->face != FACE_NONE) face(column, m->face, m->face_color);
  if (m->title[0]) text(column, "title", m->title, m->is_card ? body : title, m->is_card ? COLOR_DIM : COLOR_TEXT);
  for (i = 0; i < LINES; i++) {
    if (i == 1 && m->big[0] && !m->big_is_name) text(column, m->is_card ? "value" : "code", m->big, (density && m->is_card) || density >= 2 ? title : big, COLOR_TEXT);
    if (i == 1 && m->is_card && m->bar >= 0) {
      /* How full, as a plain bar in no status colour. */
      lv_obj_t *track = lv_obj_create(column), *fill;
      plain(track);
      lv_obj_set_user_data(track, (void *)(uintptr_t) "bar");
      lv_obj_set_size(track, lv_pct(70), px(10));
      lv_obj_set_style_radius(track, px(5), 0);
      lv_obj_set_style_bg_color(track, lv_color_hex(COLOR_BUTTON), 0);
      lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
      fill = lv_obj_create(track);
      plain(fill);
      lv_obj_set_size(fill, lv_pct(m->bar), lv_pct(100));
      lv_obj_set_style_radius(fill, px(5), 0);
      lv_obj_set_style_bg_color(fill, lv_color_hex(COLOR_DIM), 0);
      lv_obj_set_style_bg_opa(fill, m->bar > 0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
    if (i == 1 && m->big[0] && m->big_is_name) {
      lv_obj_t *name = text(column, "name", m->big, density ? body : title, COLOR_TEXT);
      if (density >= 2) {
        /* Too long even for the small letters: three lines of it, visibly cut. */
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_height(name, 3 * lv_font_get_line_height(body));
        lv_obj_set_user_data(name, (void *)(uintptr_t) "name-cut");
      }
    }
    if (!m->body[i][0]) continue;
    /* An item of a critical headline is one line: its name gives way, the screen does not jump. */
    if (m->screen == SG_SCREEN_STATUS && !m->is_card) {
      char fitted[TEXT_MAX];
      snprintf(fitted, sizeof fitted, "%s", m->body[i]);
      if (i == 0 && m->item_name[0]) {
        lv_obj_update_layout(root);
        fit_item(m, body, lv_obj_get_content_width(root), fitted, sizeof fitted);
      }
      /* On a round display "N more" stands where the circle narrows: it takes a second line rather than lose its end. */
      lv_obj_t *made = (round_display && i != 0 ? text : line)(column, i == 0 ? "item" : "more", fitted, body, m->body_dim[i] ? COLOR_DIM : COLOR_TEXT);
      if (i == 0 && m->item_name[0]) item = made;
    }
    /* On a round display every line takes the smaller letters when the screen does. */
    else text(column, "body", m->body[i], m->body_dim[i] ? (density ? small : body) : round_display ? body : ui.font[0][F_TEXT],
              m->body_dim[i] == 2 ? COLOR_WARN : m->body_dim[i] ? COLOR_DIM : COLOR_TEXT);
  }
  add_gap(root);
  round_warnings(m, density);

  if (m->primary[0] || m->secondary[0]) {
    lv_obj_t *row = lv_obj_create(root);
    plain(row);
    lv_obj_set_user_data(row, (void *)(uintptr_t) "buttons");
    lv_obj_set_size(row, lv_pct(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, round_display ? LV_FLEX_ALIGN_SPACE_EVENLY : LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    /* The safe choice is always on the left, and is where the focus starts. */
    if (m->primary[0]) ui.primary = button(row, "primary", m->primary, body, COLOR_BUTTON, !m->focus_secondary);
    if (m->secondary[0]) ui.secondary = button(row, "secondary", m->secondary, body, m->secondary_color, m->focus_secondary);
    /* Both buttons are as tall as the taller one; on a round display once the row is as wide as it will be. */
    if (ui.primary && ui.secondary && !round_display) same_height(row);
  }
  if (round_display) {
    round_fit();
    if (ui.primary && ui.secondary) {
      same_height(lv_obj_get_parent(ui.primary));
      round_fit();
    }
    if (item) {
      /* The item line as wide as the circle let it be: its name gives way to that width. */
      char fitted[TEXT_MAX];
      fit_item(m, body, lv_obj_get_content_width(item), fitted, sizeof fitted);
      lv_label_set_text(item, fitted);
      round_fit();
    }
  }
  lv_obj_update_layout(root);
}

int sg_ui_overflowing(char *where, size_t cap) {
  const char *name = "";
  lv_obj_update_layout(ui.root);
  if (fits(&name)) return 0;
  snprintf(where, cap, "%s", name);
  return 1;
}

void sg_ui_draw(const sg_ui_frame *frame) {
  model m;
  const char *where;
  int density;
  describe(frame, &m);
  if (sg_ui_take(SG_UI_OWNER_SCREENS)) ui.have_shown = 0;
  if (ui.have_shown && memcmp(&m, &ui.shown, sizeof m) == 0) return;
  /* A round display has one step more: the code of the setup network at its smallest. */
  for (density = 0; density < (round_display ? 4 : 3); density++) {
    build(&m, density);
    if (fits(&where)) break;
  }
  ui.shown = m;
  ui.have_shown = 1;
}

int sg_ui_button_at(int32_t x, int32_t y) {
  lv_area_t a;
  if (ui.primary) {
    lv_obj_get_coords(ui.primary, &a);
    if (x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) return 1;
  }
  if (ui.secondary) {
    lv_obj_get_coords(ui.secondary, &a);
    if (x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) return 2;
  }
  return 0;
}

static lv_obj_t *find(lv_obj_t *obj, const char *name) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  const char *own = lv_obj_get_user_data(obj);
  if (is_named(own, name) && (lv_obj_check_type(obj, &lv_label_class) || lv_obj_check_type(obj, &lv_spangroup_class))) return obj;
  for (i = 0; i < n; i++) {
    lv_obj_t *hit = find(lv_obj_get_child(obj, (int32_t)i), name);
    if (hit) return hit;
  }
  return NULL;
}

int sg_ui_text_of(const char *name, char *out, size_t cap) {
  lv_obj_t *label = find(ui.root, name);
  if (cap) out[0] = 0;
  if (!label) return 0;
  if (lv_obj_check_type(label, &lv_spangroup_class)) {
    /* Its spans in their order: the text as it reads. */
    uint32_t i, n = lv_spangroup_get_span_count(label);
    size_t used = 0;
    for (i = 0; i < n && used + 1 < cap; i++) {
      const char *part = lv_span_get_text(lv_spangroup_get_child(label, (int32_t)i));
      snprintf(out + used, cap - used, "%s", part ? part : "");
      used += strlen(out + used);
    }
    return 1;
  }
  snprintf(out, cap, "%s", lv_label_get_text(label));
  return 1;
}

void sg_ui_forget(void) {
  ui.have_shown = 0;
  ui.owner = SG_UI_OWNER_NONE;
  if (ui.root) lv_obj_invalidate(ui.root);
}

int sg_ui_take(sg_ui_owner who) {
  int i;
  if (ui.owner == who) return 0;
  /* What the other one built goes, and with it every object this layer held on to. */
  if (ui.root) lv_obj_clean(ui.root);
  ui.primary = ui.secondary = NULL;
  for (i = 0; i < SG_UI_MENU_ITEMS; i++) ui.items[i] = NULL;
  ui.owner = who;
  return 1;
}

lv_obj_t *sg_ui_root(void) { return ui.root; }

void sg_ui_clean_root(void) {
  lv_obj_t *root = ui.root;
  if (!root) return;
  lv_obj_clean(root);
  ui.round_count = 0;
  plain(root);
  lv_obj_set_clickable(root, true); /* a pointer device reports where the screen was touched */
  lv_obj_set_style_bg_color(root, lv_color_hex(COLOR_BG), 0);
  if (round_display) {
    /* Where the root stands for whoever now draws in it, as it is on every build: nothing of a style survives
     * plain(). Transparent, for whatever the board draws beneath it. For the screens it is the circle itself, and
     * the frame of a fresh alert a ring along its edge. */
    round_room(&ui.x, &ui.y, &ui.w, &ui.h);
    lv_obj_set_pos(root, ui.x, ui.y);
    lv_obj_set_size(root, ui.w, ui.h);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(root, LV_RADIUS_CIRCLE, 0);
  } else {
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
  }
}

void sg_ui_size(int32_t *w, int32_t *h) {
  if (round_display) {
    int32_t x, y;
    round_room(&x, &y, w, h);
    return;
  }
  *w = ui.w;
  *h = ui.h;
}

int32_t sg_ui_px(int32_t n) { return px(n); }

const lv_font_t *sg_ui_font(int density, sg_ui_font_role role) {
  return ui.font[density ? 1 : 0][(unsigned)role < 5u ? (unsigned)role : F_TEXT];
}

const lv_font_t *sg_ui_display_font(int density, sg_ui_font_role role) {
  const int r = (int)role;
  if (r != F_SMALL && r != F_TEXT && r != F_TITLE) return sg_ui_font(density, role);
  return ui.display[density ? 1 : 0][r];
}

const lv_font_t *sg_ui_list_font(unsigned step) { return step < SG_UI_LIST_SIZES ? ui.list[step] : NULL; }

void sg_ui_drawable(char *out, size_t cap, const char *text) { drawable(out, cap, text); }

static int has(lv_obj_t *obj, const char *name) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  const char *own = lv_obj_get_user_data(obj);
  if (obj != ui.root && is_named(own, name)) return 1;
  for (i = 0; i < n; i++) if (has(lv_obj_get_child(obj, (int32_t)i), name)) return 1;
  return 0;
}

int sg_ui_has(const char *name) { return has(ui.root, name); }

int sg_ui_menu_item_at(int32_t x, int32_t y) {
  int i;
  for (i = 0; i < SG_UI_MENU_ITEMS; i++) {
    lv_area_t a;
    if (!ui.items[i]) continue;
    lv_obj_get_coords(ui.items[i], &a);
    if (x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) return i;
  }
  return -1;
}

int sg_ui_secret_text(const char *hex, char out[SG_UI_SECRET_TEXT]) {
  size_t i, n = 0;
  out[0] = 0;
  if (!hex || strlen(hex) != 2 * SG_CARDNET_SECRET_LEN) return 0;
  for (i = 0; hex[i]; i++) {
    if (!((hex[i] >= '0' && hex[i] <= '9') || (hex[i] >= 'a' && hex[i] <= 'f'))) return 0;
  }
  /* 32 digits, 6 spaces, 1 line break and the end: 40 bytes, which is what `out` has. */
  for (i = 0; hex[i]; i++) {
    if (i && i % 16 == 0) out[n++] = '\n';
    else if (i && i % 4 == 0) out[n++] = ' ';
    out[n++] = hex[i];
  }
  out[n] = 0;
  return 1;
}
