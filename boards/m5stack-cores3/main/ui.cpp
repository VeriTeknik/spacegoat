/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

#include <M5Unified.h>
#include <string.h>

#include "esp_timer.h"

#include "sg_glyph.h"
#include "third_party/u8g2_fonts/sg_fonts.h"

namespace {

const int W = 320, H = 240, BANNER_H = 20;
bool dev_mode = false;
sg_lang lang = SG_LANG_TR;

/* The display library's own fonts lack ğ, ı and İ; these two hold all of Latin Extended-A. */
const lgfx::U8g2font font_text(sg_font_helvR10_te), font_title(sg_font_helvB18_te);
const lgfx::IFont *text_font() { return &font_text; }
const lgfx::IFont *title_font() { return &font_title; }

int top() { return dev_mode ? BANNER_H + 4 : 6; }

void banner() {
  if (!dev_mode) return;
  M5.Display.fillRect(0, 0, W, BANNER_H, TFT_ORANGE);
  M5.Display.setFont(text_font());
  M5.Display.setTextColor(TFT_BLACK, TFT_ORANGE);
  M5.Display.setTextDatum(middle_center);
  M5.Display.drawString(sg_text_of(lang, SG_T_DEV_MODE), W / 2, BANNER_H / 2);
  M5.Display.setTextDatum(top_left);
}

struct Button;
void no_buttons();

/* What the pairing screen last drew, so the countdown changes one line and not the whole screen. */
bool pairing_drawn = false;
int64_t taps_from_us = 0; /* 64-bit microseconds since start: does not wrap */
char pairing_code[16], pairing_fp[32];
int pairing_status = -1;

/* What the status screen last drew: the same revision is the same screen, and only the lines that move by
 * themselves (the item in turn, how long, the alert frame) are drawn again. */
bool status_drawn = false;
char status_revision[17];
char status_lines[2][320];
int status_flash = -1;

/* The four colours of the panel's status palette. The device picks none of its own. */
const uint16_t COLOR_CALM = 0x2D0D;     /* 46, 160, 110 */
const uint16_t COLOR_WARN = 0xE503;     /* 230, 160, 30 */
const uint16_t COLOR_CRITICAL = 0xD9E6; /* 220, 60, 50 */
const uint16_t COLOR_CLOSED = 0x7BF0;   /* 120, 125, 135 */
const uint16_t COLOR_DIM = 0xC618;

void clear() {
  pairing_drawn = false;
  status_drawn = false;
  status_flash = -1;
  /* What the status screen said does not outlive it. */
  memset(status_revision, 0, sizeof status_revision);
  memset(status_lines, 0, sizeof status_lines);
  no_buttons();
  M5.Display.fillScreen(TFT_BLACK);
  banner();
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
}

/* Word wrap for the bitmap font; returns the y after the last line. Breaks on spaces only. */
int paragraph(const char *text, int x, int y, int width, const lgfx::IFont *font, uint16_t color) {
  char line[160];
  size_t len = 0;
  const char *p = text;
  M5.Display.setFont(font);
  M5.Display.setTextColor(color, TFT_BLACK);
  const int line_h = M5.Display.fontHeight() + 3;
  while (*p) {
    const char *word = p;
    while (*p && *p != ' ') p++;
    size_t word_len = (size_t)(p - word);
    char trial[160];
    if (len + 1 + word_len >= sizeof trial) break;
    memcpy(trial, line, len);
    size_t t = len;
    if (len) trial[t++] = ' ';
    memcpy(trial + t, word, word_len);
    trial[t + word_len] = 0;
    if (len && M5.Display.textWidth(trial) > width) {
      line[len] = 0;
      M5.Display.drawString(line, x, y);
      y += line_h;
      memcpy(line, word, word_len);
      len = word_len;
    } else {
      memcpy(line, trial, t + word_len);
      len = t + word_len;
    }
    while (*p == ' ') p++;
  }
  if (len) {
    line[len] = 0;
    M5.Display.drawString(line, x, y);
    y += line_h;
  }
  return y;
}

/* Strict UTF-8, one code point; returns the bytes used, or 0. */
int decode(const unsigned char *s, unsigned *cp) {
  if (s[0] < 0x80) { *cp = s[0]; return s[0] ? 1 : 0; }
  if ((s[0] & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) { *cp = (unsigned)(s[0] & 0x1F) << 6 | (s[1] & 0x3F); return 2; }
  if ((s[0] & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
    *cp = (unsigned)(s[0] & 0x0F) << 12 | (unsigned)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    return 3;
  }
  if ((s[0] & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) { *cp = 0x10000; return 4; }
  return 0;
}

/* A name from the hub, made drawable: a character the font has no glyph for becomes '?', so the name keeps its
 * length and nothing is drawn as nothing. `out` holds at most cap - 1 bytes. */
void drawable(const char *name, const uint8_t *font_data, char *out, size_t cap) {
  const unsigned char *p = (const unsigned char *)name;
  size_t n = 0;
  while (*p) {
    unsigned cp = 0;
    int used = decode(p, &cp);
    if (!used) break;
    if (sg_glyph_has(font_data, cp)) {
      if (n + (size_t)used >= cap) break;
      memcpy(out + n, p, (size_t)used);
      n += (size_t)used;
    } else {
      if (n + 1 >= cap) break;
      out[n++] = '?';
    }
    p += used;
  }
  out[n] = 0;
}

/* Cuts `text` (already drawable) so that it fits `width` in the current font, ending in "..." when cut. */
void fit(char *text, int width) {
  size_t n = strlen(text);
  if (M5.Display.textWidth(text) <= width) return;
  while (n > 0) {
    do { n--; } while (n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80);
    memcpy(text + n, "...", 4);
    if (M5.Display.textWidth(text) <= width) return;
  }
}

/* A name in full, over as many lines as it takes: breaks at spaces, and inside a word that is wider than the
 * line. Returns the y after the last line. */
/* With `draw` false nothing is drawn. `*whole` says whether all of the text fits in `max_lines`. */
int name_block(const char *text, int x, int y, int width, const lgfx::IFont *font, uint16_t color, int max_lines,
               int line_h, bool draw, bool *whole) {
  char line[200];
  size_t len = 0;
  const unsigned char *p = (const unsigned char *)text;
  int lines = 0;
  M5.Display.setFont(font);
  /* No background colour: the lines stand closer than the font's cell is tall, and a background box behind each
   * glyph would paint over the tails and cedillas of the line above. The screen was cleared before. */
  M5.Display.setTextColor(color);
  while (*p && lines < max_lines) {
    unsigned cp = 0;
    int used = decode(p, &cp);
    if (!used || len + (size_t)used + 1 >= sizeof line) break;
    memcpy(line + len, p, (size_t)used);
    line[len + (size_t)used] = 0;
    if (M5.Display.textWidth(line) > width && len > 0) {
      /* Back to the last space on this line, if there is one. */
      size_t cut = len;
      while (cut > 0 && line[cut - 1] != ' ') cut--;
      if (cut == 0) cut = len; /* one long word: break it here */
      else p -= (len - cut);
      line[cut] = 0;
      while (cut > 0 && line[cut - 1] == ' ') line[--cut] = 0;
      if (draw) M5.Display.drawString(line, x, y);
      y += line_h;
      lines++;
      len = 0;
      while (*p == ' ') p++;
      continue;
    }
    len += (size_t)used;
    p += used;
  }
  if (len && lines < max_lines) {
    line[len] = 0;
    if (draw) M5.Display.drawString(line, x, y);
    y += line_h;
    len = 0;
  }
  *whole = *p == 0 && len == 0;
  return y;
}

enum Face { FACE_CALM, FACE_ATTENTIVE, FACE_SAD, FACE_NEUTRAL, FACE_OFFLINE };

void face(int cx, int cy, int r, Face kind, uint16_t color) {
  for (int i = 0; i < 3; i++) M5.Display.drawCircle(cx, cy, r - i, color);
  const int ex = r * 2 / 5, ey = cy - r / 5, er = r / 9 + 1;
  if (kind == FACE_OFFLINE) {
    /* Closed eyes and no mouth to read a mood from. */
    M5.Display.fillRect(cx - ex - er, ey, 2 * er, 3, color);
    M5.Display.fillRect(cx + ex - er, ey, 2 * er, 3, color);
    M5.Display.fillRect(cx - r / 4, cy + r * 2 / 5, r / 2, 3, color);
    return;
  }
  M5.Display.fillCircle(cx - ex, ey, er, color);
  M5.Display.fillCircle(cx + ex, ey, er, color);
  switch (kind) {
    case FACE_CALM: M5.Display.fillArc(cx, cy + r / 8, r / 2, r / 2 - 3, 25, 155, color); break;
    case FACE_SAD: M5.Display.fillArc(cx, cy + r * 4 / 5, r / 2, r / 2 - 3, 205, 335, color); break;
    case FACE_ATTENTIVE:
      M5.Display.fillRect(cx - r / 3, cy + r * 2 / 5, r * 2 / 3, 3, color);
      M5.Display.fillRect(cx - ex - er, ey - er - 6, 2 * er, 3, color);
      M5.Display.fillRect(cx + ex - er, ey - er - 6, 2 * er, 3, color);
      break;
    default: M5.Display.fillRect(cx - r / 4, cy + r * 2 / 5, r / 2, 3, color); break;
  }
}

void centered(const char *text, int y, const lgfx::IFont *font, uint16_t color, bool padded) {
  M5.Display.setFont(font);
  M5.Display.setTextColor(color, TFT_BLACK);
  M5.Display.setTextDatum(top_center);
  if (padded) M5.Display.setTextPadding(W - 16);
  M5.Display.drawString(text, W / 2, y);
  M5.Display.setTextPadding(0);
  M5.Display.setTextDatum(top_left);
}

void frame(uint16_t color) {
  const int y = dev_mode ? BANNER_H : 0;
  for (int i = 0; i < 3; i++) M5.Display.drawRect(i, y + i, W - 2 * i, H - y - 2 * i, color);
}

/* How long ago, in the device's language: "just now", minutes, hours and minutes, days. */
void elapsed(uint64_t now_unix, uint64_t since_unix, char *out, size_t cap) {
  const uint64_t s = now_unix > since_unix ? now_unix - since_unix : 0;
  if (s < 60) snprintf(out, cap, "%s", sg_text_of(lang, SG_T_FOR_NOW));
  else if (s < 3600) snprintf(out, cap, sg_text_of(lang, SG_T_FOR_MIN), (unsigned)(s / 60));
  else if (s < 86400) snprintf(out, cap, sg_text_of(lang, SG_T_FOR_HOUR), (unsigned)(s / 3600), (unsigned)(s % 3600 / 60));
  else snprintf(out, cap, sg_text_of(lang, SG_T_FOR_DAY), (unsigned)(s / 86400));
}

sg_text kind_text(sg_kind kind) {
  switch (kind) {
    case SG_KIND_VPS: return SG_T_KIND_VPS;
    case SG_KIND_SERVER: return SG_T_KIND_SERVER;
    case SG_KIND_DOMAIN: return SG_T_KIND_DOMAIN;
    default: return SG_T_KIND_SERVICE;
  }
}

}  // namespace

extern "C" void sg_ui_init(bool dev, sg_lang l) {
  auto cfg = M5.config();
  M5.begin(cfg);
  dev_mode = dev;
  lang = l;
  M5.Display.setBrightness(160);
  M5.Speaker.setVolume(90);
  M5.Touch.setHoldThresh(5000);
  clear();
}

extern "C" void sg_ui_set_lang(sg_lang l) { lang = l; }

extern "C" void sg_ui_message(sg_text title, sg_text body) {
  clear();
  M5.Display.setFont(title_font());
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.drawString(sg_text_of(lang, title), 12, top() + 8);
  if (body != SG_T_COUNT) paragraph(sg_text_of(lang, body), 12, top() + 48, W - 24, text_font(), 0xC618);
}

extern "C" void sg_ui_pairing(const char *code, const char *fingerprint, int32_t remaining_s, sg_text status) {
  char shown[16];
  int y = top();
  const bool same = pairing_drawn && pairing_status == (int)status && strncmp(pairing_code, code, sizeof pairing_code) == 0 &&
                    strncmp(pairing_fp, fingerprint, sizeof pairing_fp) == 0;
  if (same) {
    /* Only the time left moved: redraw that line over itself, padded, with nothing cleared first. */
    if (status == SG_T_COUNT) {
      char line[64] = "";
      if (remaining_s >= 0) snprintf(line, sizeof line, "%s: %d:%02d", sg_text_of(lang, SG_T_PAIR_REMAINING), (int)(remaining_s / 60), (int)(remaining_s % 60));
      M5.Display.setFont(text_font());
      M5.Display.setTextColor(0x8410, TFT_BLACK);
      M5.Display.setTextPadding(W - 20);
      M5.Display.drawString(line, 10, H - 20);
      M5.Display.setTextPadding(0);
    }
    return;
  }
  clear();
  pairing_drawn = true;
  pairing_status = (int)status;
  snprintf(pairing_code, sizeof pairing_code, "%s", code);
  snprintf(pairing_fp, sizeof pairing_fp, "%s", fingerprint);
  M5.Display.setFont(text_font());
  M5.Display.setTextColor(0xC618, TFT_BLACK);
  M5.Display.drawString(sg_text_of(lang, SG_T_PAIR_STEP1), 10, y + 2);
  y += 22;

  /* The code in two groups of four, as large as the screen takes. ASCII only, so a built-in outline font. */
  if (strlen(code) == SG_CODE_LEN) {
    memcpy(shown, code, 4);
    shown[4] = ' ';
    memcpy(shown + 5, code + 4, 4);
    shown[9] = 0;
  } else {
    memcpy(shown, "---- ----", 10);
  }
  M5.Display.setFont(&fonts::FreeMonoBold24pt7b);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextDatum(top_center);
  M5.Display.drawString(shown, W / 2, y);
  M5.Display.setTextDatum(top_left);
  y += 46;

  y = paragraph(sg_text_of(lang, SG_T_PAIR_STEP2), 10, y, W - 20, text_font(), 0xC618);
  y += 2;

  /* The whole fingerprint, never shortened. */
  M5.Display.setFont(&fonts::FreeMonoBold12pt7b);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setTextDatum(top_center);
  M5.Display.drawString(fingerprint, W / 2, y);
  M5.Display.setTextDatum(top_left);
  y += 26;

  M5.Display.setFont(text_font());
  if (status != SG_T_COUNT) {
    paragraph(sg_text_of(lang, status), 10, H - 38, W - 20, text_font(), TFT_YELLOW);
  } else if (remaining_s >= 0) {
    char line[64];
    snprintf(line, sizeof line, "%s: %d:%02d", sg_text_of(lang, SG_T_PAIR_REMAINING), (int)(remaining_s / 60), (int)(remaining_s % 60));
    M5.Display.setTextColor(0x8410, TFT_BLACK);
    M5.Display.drawString(line, 10, H - 20);
  }
}

extern "C" void sg_ui_tone(sg_sound tone) {
  switch (tone) {
    case SG_SOUND_READY: M5.Speaker.tone(880, 120); break;
    case SG_SOUND_PAIRED: M5.Speaker.tone(1175, 110); vTaskDelay(pdMS_TO_TICKS(130)); M5.Speaker.tone(1568, 180); break;
    case SG_SOUND_ERROR: M5.Speaker.tone(220, 250); break;
    case SG_SOUND_CRITICAL:
      for (int i = 0; i < 3; i++) { M5.Speaker.tone(988, 160); vTaskDelay(pdMS_TO_TICKS(240)); }
      break;
    case SG_SOUND_RECOVERED: M5.Speaker.tone(784, 120); vTaskDelay(pdMS_TO_TICKS(140)); M5.Speaker.tone(1047, 200); break;
    case SG_SOUND_REMINDER: M5.Speaker.tone(988, 120); break;
  }
}

namespace {
struct Button { int x, y, w, h; bool on; };
Button primary = {0, 0, 0, 0, false}, secondary = {0, 0, 0, 0, false};

void button(Button &b, int x, int y, int w, int h, const char *label, uint16_t fill, uint16_t ink) {
  b = {x, y, w, h, true};
  M5.Display.fillRoundRect(x, y, w, h, 6, fill);
  M5.Display.setFont(text_font());
  M5.Display.setTextColor(ink, fill);
  M5.Display.setTextDatum(middle_center);
  M5.Display.drawString(label, x + w / 2, y + h / 2);
  M5.Display.setTextDatum(top_left);
}
void no_buttons() { primary.on = false; secondary.on = false; }
bool inside(const Button &b, int x, int y) { return b.on && x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }
}  // namespace

extern "C" void sg_ui_setup(const char *name, const char *password, bool failed) {
  char qr[160], line[96];
  int y = top();
  clear();
  M5.Display.setFont(title_font());
  M5.Display.drawString(sg_text_of(lang, SG_T_SETUP_TITLE), 10, y);
  y += 30;
  /* The QR code a phone camera reads to join; the password has no character that needs escaping in it. */
  snprintf(qr, sizeof qr, "WIFI:T:WPA;S:%s;P:%s;;", name, password);
  M5.Display.qrcode(qr, W - 118, y, 108, 4);
  y = paragraph(sg_text_of(lang, failed ? SG_T_SETUP_FAILED : SG_T_SETUP_STEP), 10, y, W - 136, text_font(), failed ? TFT_YELLOW : 0xC618);
  y += 4;
  snprintf(line, sizeof line, "%s: %s", sg_text_of(lang, SG_T_SETUP_NETWORK), name);
  M5.Display.setFont(text_font());
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.drawString(line, 10, y);
  y += 18;
  M5.Display.drawString(sg_text_of(lang, SG_T_SETUP_PASSWORD), 10, y);
  y += 16;
  M5.Display.setFont(&fonts::FreeMonoBold12pt7b);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.drawString(password, 10, y);
  secondary.on = false;
  button(primary, 10, H - 36, 150, 30, sg_text_of(lang, SG_T_RESET_BUTTON), 0x4208, TFT_WHITE);
}

extern "C" void sg_ui_confirm_reset(void) {
  clear();
  M5.Display.setFont(title_font());
  M5.Display.drawString(sg_text_of(lang, SG_T_RESET_TITLE), 10, top() + 4);
  paragraph(sg_text_of(lang, SG_T_RESET_BODY), 10, top() + 44, W - 20, text_font(), 0xC618);
  /* "Cancel" sits where the button that led here was, and "erase" on the other side: a second tap on the same
   * spot cancels. Taps are also ignored for a moment, so a bounce is not a confirmation. */
  /* "Cancel" covers every button that leads here (the widest ends at x 180); "erase" starts clear of them. */
  button(primary, 10, H - 44, 170, 36, sg_text_of(lang, SG_T_RESET_NO), 0x4208, TFT_WHITE);
  button(secondary, 190, H - 44, 120, 36, sg_text_of(lang, SG_T_RESET_YES), TFT_RED, TFT_WHITE);
  taps_from_us = esp_timer_get_time() + 700000;
}

extern "C" void sg_ui_company_confirm(const char *company, const char *fingerprint) {
  char name[SG_COMPANY_NAME_POINTS * 4 + 1];
  int y = top();
  clear();
  M5.Display.setFont(title_font());
  M5.Display.drawString(sg_text_of(lang, SG_T_CONFIRM_TITLE), 10, y);
  y += 30;
  M5.Display.setFont(text_font());
  M5.Display.setTextColor(COLOR_DIM, TFT_BLACK);
  M5.Display.drawString(sg_text_of(lang, SG_T_CONFIRM_BODY), 10, y);
  y += 20;
  /* The name whole: this is what the person is asked to confirm. A name too long for three lines of the large
   * font is set in the small one, which holds the longest name the hub sends. */
  bool whole = false;
  drawable(company, sg_font_helvB18_te, name, sizeof name);
  name_block(name, 10, y, W - 20, title_font(), TFT_WHITE, 3, 28, false, &whole);
  if (whole) {
    name_block(name, 10, y, W - 20, title_font(), TFT_WHITE, 3, 28, true, &whole);
  } else {
    /* Five lines of the small font hold 64 of its widest letters, and end above the fingerprint. */
    drawable(company, sg_font_helvR10_te, name, sizeof name);
    y = name_block(name, 10, y, W - 20, text_font(), TFT_WHITE, 5, 17, true, &whole);
    /* Five lines hold every name of ordinary letters. One that still does not fit says so. */
    if (!whole) {
      M5.Display.setTextColor(TFT_YELLOW);
      M5.Display.drawString("...", 10, y - 4);
    }
  }
  M5.Display.setFont(&fonts::FreeMonoBold9pt7b);
  M5.Display.setTextColor(TFT_CYAN, TFT_BLACK);
  M5.Display.setTextDatum(top_center);
  M5.Display.drawString(fingerprint, W / 2, H - 66);
  M5.Display.setTextDatum(top_left);
  /* "Not my company" on the left, where the reset confirmation it leads to has "cancel". */
  button(primary, 10, H - 44, 170, 36, sg_text_of(lang, SG_T_CONFIRM_NO), 0x4208, TFT_WHITE);
  button(secondary, 190, H - 44, 120, 36, sg_text_of(lang, SG_T_CONFIRM_YES), COLOR_CALM, TFT_WHITE);
  taps_from_us = esp_timer_get_time() + 700000;
}

extern "C" void sg_ui_status(const sg_status_body *body, unsigned item_index, uint64_t now_unix, bool flash_on) {
  char lines[2][320] = {"", ""};
  const bool critical = body->level == SG_LEVEL_CRITICAL;
  const int y0 = top();

  if (critical && body->item_count > 0) {
    const sg_status_item *item = &body->items[item_index % body->item_count];
    char name[SG_ITEM_NAME_POINTS * 4 + 1], since[40];
    drawable(item->name, sg_font_helvR10_te, name, sizeof name);
    elapsed(now_unix, item->since_unix, since, sizeof since);
    M5.Display.setFont(text_font());
    if (name[0]) {
      /* The name gives way first; the kind and the time are always whole. */
      char head[48], tail[48];
      snprintf(head, sizeof head, "%s: ", sg_text_of(lang, kind_text(item->kind)));
      snprintf(tail, sizeof tail, ", %s", since);
      fit(name, W - 20 - M5.Display.textWidth(head) - M5.Display.textWidth(tail));
      snprintf(lines[0], sizeof lines[0], "%s%s%s", head, name, tail);
    } else {
      snprintf(lines[0], sizeof lines[0], "%s, %s", sg_text_of(lang, kind_text(item->kind)), since);
    }
    if (body->count > body->item_count) snprintf(lines[1], sizeof lines[1], sg_text_of(lang, SG_T_MORE), (unsigned)(body->count - body->item_count));
  }

  if (!status_drawn || strcmp(status_revision, body->revision) != 0) {
    char company[SG_COMPANY_NAME_POINTS * 4 + 1], headline[96];
    uint16_t color = COLOR_CLOSED;
    Face kind = FACE_NEUTRAL;
    sg_text text = SG_T_HEAD_STALE;
    switch (body->label) {
      case SG_LABEL_ALL_CALM: color = COLOR_CALM; kind = FACE_CALM; text = SG_T_HEAD_CALM; break;
      case SG_LABEL_DECISIONS_PENDING: color = COLOR_WARN; kind = FACE_ATTENTIVE; text = SG_T_HEAD_DECISIONS; break;
      case SG_LABEL_UNREACHABLE: color = COLOR_CRITICAL; kind = FACE_SAD; text = SG_T_HEAD_DOWN; break;
      case SG_LABEL_NO_MONITORING: text = SG_T_HEAD_NO_MONITORING; break;
      case SG_LABEL_MONITORING_PAUSED: text = SG_T_HEAD_PAUSED; break;
      case SG_LABEL_MONITORING_STALE: text = SG_T_HEAD_STALE; break;
    }
    clear();
    drawable(body->company, sg_font_helvR10_te, company, sizeof company);
    M5.Display.setFont(text_font());
    fit(company, W - 20);
    M5.Display.setTextColor(COLOR_DIM, TFT_BLACK);
    M5.Display.drawString(company, 10, y0 + 4);
    face(W / 2, y0 + 70, 42, kind, color);
    /* The texts without a number ignore the argument. */
    snprintf(headline, sizeof headline, sg_text_of(lang, text), (unsigned)body->count);
    M5.Display.setFont(title_font());
    centered(headline, y0 + 122, M5.Display.textWidth(headline) <= W - 16 ? title_font() : text_font(), TFT_WHITE, false);
    status_drawn = true;
    memcpy(status_revision, body->revision, sizeof status_revision);
    status_lines[0][0] = status_lines[1][0] = 1; /* not equal to any line: both are drawn below */
  }
  for (int i = 0; i < 2; i++) {
    if (strcmp(status_lines[i], lines[i]) != 0) {
      centered(lines[i], y0 + 156 + 20 * i, text_font(), i == 0 ? TFT_WHITE : COLOR_DIM, true);
      snprintf(status_lines[i], sizeof status_lines[i], "%s", lines[i]);
    }
  }
  if (status_flash != (int)(critical && flash_on)) {
    status_flash = (int)(critical && flash_on);
    frame(status_flash ? COLOR_CRITICAL : TFT_BLACK);
  }
}

extern "C" void sg_ui_offline(sg_text reason) {
  const int y0 = top();
  clear();
  face(W / 2, y0 + 56, 36, FACE_OFFLINE, COLOR_CLOSED);
  centered(sg_text_of(lang, SG_T_OFFLINE_TITLE), y0 + 100, title_font(), COLOR_DIM, false);
  int y = paragraph(sg_text_of(lang, reason), 12, y0 + 136, W - 24, text_font(), COLOR_DIM);
  paragraph(sg_text_of(lang, SG_T_OFFLINE_NOTE), 12, y + 2, W - 24, text_font(), COLOR_CLOSED);
}

extern "C" void sg_ui_refused(void) {
  clear();
  M5.Display.setFont(title_font());
  M5.Display.drawString(sg_text_of(lang, SG_T_REVOKED_TITLE), 10, top() + 4);
  paragraph(sg_text_of(lang, SG_T_REVOKED_BODY), 10, top() + 44, W - 20, text_font(), COLOR_DIM);
  secondary.on = false;
  button(primary, 10, H - 44, 170, 36, sg_text_of(lang, SG_T_REPAIR_BUTTON), 0x4208, TFT_WHITE);
  taps_from_us = esp_timer_get_time() + 700000;
}

extern "C" sg_touch sg_ui_poll(void) {
  M5.update();
  auto t = M5.Touch.getDetail();
  if (t.wasHold()) return SG_TOUCH_HOLD;
  if (t.wasClicked() && esp_timer_get_time() >= taps_from_us) {
    if (inside(primary, t.x, t.y)) return SG_TOUCH_PRIMARY;
    if (inside(secondary, t.x, t.y)) return SG_TOUCH_SECONDARY;
    return SG_TOUCH_TAP;
  }
  return SG_TOUCH_NONE;
}
