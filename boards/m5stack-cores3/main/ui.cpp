/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"
#include "touch_pick.h"

#include <M5Unified.h>
#include <string.h>

#include "esp_timer.h"

#include "face_layout.h"
#include "sg_glyph.h"
#include "sg_status_view.h"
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

/* A tone's colour. This board shows no card, so it never draws the owner's blue: a local tone is grey here. */
uint16_t tone_color(sg_tone tone) {
  switch (tone) {
    case SG_TONE_CALM: return COLOR_CALM;
    case SG_TONE_ATTENTION: return COLOR_WARN;
    case SG_TONE_CRITICAL: return COLOR_CRITICAL;
    default: return COLOR_CLOSED;
  }
}

/* The face on the status screen. Its eyes blink and look about, so they are drawn again on their own, at most every
 * FACE_FRAME_US and only when a dot, the colour or the look moved by a whole pixel; the texts around them are not
 * touched. What was drawn last is kept to compare with; nothing is allocated. */
const int64_t FACE_FRAME_US = 70000; /* about 14 frames a second at most */
bool face_on = false;
sg_tone face_tone = SG_TONE_NONE;
int face_top = 0;
int64_t face_at_us = 0;
struct {
  uint16_t rows[2][SG_FACE_H];
  sg_tone tone;
  int px, py;
  bool valid;
} face_drawn;

/* The status the screen draws, as the view the core's texts make of it; kept off the loop's stack, and wiped as soon
 * as the screen is drawn. */
sg_status view_status;
sg_view status_view;

/* The backlight of a lit screen; 0 is a dark one (spec/device.md 8.5). */
const uint8_t LIT_BRIGHTNESS = 160;
bool lit = false;

/* The speaker's volume for a loudness of the settings (spec/device.md 7.8). `normal` is the board's sound as it always
 * was; `low` a third of it and `high` twice it, as on the DFR1221 (its tone.c). */
uint8_t volume_of(sg_loudness loudness) {
  switch (loudness) {
    case SG_LOUDNESS_LOW: return 30;
    case SG_LOUDNESS_HIGH: return 180;
    case SG_LOUDNESS_OFF: return 0;
    case SG_LOUDNESS_NORMAL:
    default: return 90;
  }
}

void clear() {
  pairing_drawn = false;
  status_drawn = false;
  status_flash = -1;
  face_on = false;
  face_drawn.valid = false;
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

/* One rectangle of the face's band; `ctx` is the colour of a lit dot. */
void band_rect(void *ctx, int x, int y, int w, int h, int lit) {
  M5.Display.fillRect(x, y, w, h, lit ? *(const uint16_t *)ctx : (uint16_t)TFT_BLACK);
}

/* The whole band at `top`, every pixel once, in one write to the panel. */
void paint_face(const sg_face *f, int top) {
  uint16_t color = tone_color(f->tone);
  M5.Display.startWrite();
  sg_band_paint(f, top, band_rect, &color);
  M5.Display.endWrite();
}

/* The status screen's eyes as they are now. `force`: draw them whatever was drawn last and whenever. */
void status_eyes(bool force) {
  const int64_t now = esp_timer_get_time();
  sg_face f;
  int px, py;
  if (!face_on || (!force && now - face_at_us < FACE_FRAME_US)) return;
  face_at_us = now;
  /* The face repeats within its period: the time is taken within it, so a float holds it to a few microseconds after
   * months of running as on the first day. */
  sg_face_dots(SG_VIEW_SERVICE, face_tone, 1, (float)(now % ((int64_t)SG_FACE_PERIOD_S * 1000000)) / 1e6f, &f);
  sg_band_shift(&f, &px, &py);
  if (!force && face_drawn.valid && face_drawn.tone == f.tone && face_drawn.px == px && face_drawn.py == py &&
      memcmp(face_drawn.rows, f.rows, sizeof f.rows) == 0) return;
  paint_face(&f, face_top);
  memcpy(face_drawn.rows, f.rows, sizeof f.rows);
  face_drawn.tone = f.tone;
  face_drawn.px = px;
  face_drawn.py = py;
  face_drawn.valid = true;
}

/* Where code point `index` of `text` starts, in bytes; its length when there are fewer. */
size_t byte_of(const char *text, unsigned index) {
  size_t i = 0;
  unsigned cp = 0;
  for (; text[i]; i++)
    if (((unsigned char)text[i] & 0xC0) != 0x80 && cp++ == index) return i;
  return i;
}

/* Bytes `from` to `to` of `line`, centred at `y` in the current font: what lies between `mark_from` and `mark_to` in
 * `mark`, the rest in white. No background: the screen was cleared, and the cells of two lines overlap. */
void sentence_part(const char *line, size_t from, size_t to, size_t mark_from, size_t mark_to, int y, uint16_t mark) {
  char part[SG_VIEW_LINE_POINTS * 4 + 1];
  const size_t cut[4] = {from, mark_from < from ? from : mark_from > to ? to : mark_from,
                         mark_to < from ? from : mark_to > to ? to : mark_to, to};
  int x;
  memcpy(part, line + from, to - from);
  part[to - from] = 0;
  x = (W - M5.Display.textWidth(part)) / 2;
  for (int i = 0; i < 3; i++) {
    if (cut[i + 1] <= cut[i]) continue;
    memcpy(part, line + cut[i], cut[i + 1] - cut[i]);
    part[cut[i + 1] - cut[i]] = 0;
    M5.Display.setTextColor(i == 1 ? mark : (uint16_t)TFT_WHITE);
    M5.Display.drawString(part, x, y);
    x += M5.Display.textWidth(part);
  }
}

/*
 * The view's line under the face, whole: in the large font when it fits on one line, else in the small font on one
 * line, else in the small font on two, broken at a space (inside a word only when a word is wider than the line). Its
 * emphasised part is drawn in `mark`.
 */
void sentence(const sg_view *v, int y, uint16_t mark) {
  const int width = W - 16;
  const char *line = v->line;
  const size_t len = strlen(line);
  const size_t mark_from = v->mark_len ? byte_of(line, v->mark_start) : 0;
  const size_t mark_to = v->mark_len ? byte_of(line, v->mark_start + v->mark_len) : 0;
  char trial[SG_VIEW_LINE_POINTS * 4 + 1];
  size_t at_space = 0, at_point = 0, i, rest;
  M5.Display.setFont(title_font());
  if (M5.Display.textWidth(line) <= width) {
    sentence_part(line, 0, len, mark_from, mark_to, y, mark);
    return;
  }
  M5.Display.setFont(text_font());
  if (M5.Display.textWidth(line) <= width) {
    sentence_part(line, 0, len, mark_from, mark_to, y + (SG_CELL_LARGE - SG_CELL_SMALL) / 2, mark);
    return;
  }
  /* The longest first line that fits: up to a space when there is one, else up to a code point. */
  for (i = 1; i <= len; i++) {
    if (i < len && ((unsigned char)line[i] & 0xC0) == 0x80) continue;
    memcpy(trial, line, i);
    trial[i] = 0;
    if (M5.Display.textWidth(trial) > width) break;
    at_point = i;
    if (i < len && line[i] == ' ') at_space = i;
  }
  if (at_space == 0) at_space = at_point;
  rest = at_space;
  while (rest < len && line[rest] == ' ') rest++;
  sentence_part(line, 0, at_space, mark_from, mark_to, y, mark);
  sentence_part(line, rest, len, mark_from, mark_to, y + SG_LINE_STEP, mark);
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
  M5.Display.setBrightness(LIT_BRIGHTNESS);
  lit = true;
  M5.Speaker.setVolume(volume_of(SG_LOUDNESS_NORMAL));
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

extern "C" void sg_ui_light(bool on) {
  if (on == lit) return;
  M5.Display.setBrightness(on ? LIT_BRIGHTNESS : 0);
  lit = on;
}

extern "C" void sg_ui_forget(void) {
  status_drawn = false;
  status_flash = -1;
  pairing_drawn = false;
  face_drawn.valid = false;
}

extern "C" void sg_ui_tone(sg_sound tone, sg_loudness loudness) {
  /* Sound is off (the quiet time, or `sound` off): this sound is not made, now or later. */
  if (loudness == SG_LOUDNESS_OFF) return;
  M5.Speaker.setVolume(volume_of(loudness));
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
/* `commits`: the button stores, erases or pairs again, and waits out its screen's guard (touch_pick.h). */
struct Button { int x, y, w, h; bool on; bool commits; };
Button primary = {0, 0, 0, 0, false, false}, secondary = {0, 0, 0, 0, false, false};

void button(Button &b, int x, int y, int w, int h, const char *label, uint16_t fill, uint16_t ink) {
  b = {x, y, w, h, true, false};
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
  secondary.commits = true;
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
  secondary.commits = true;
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
    char company[SG_COMPANY_NAME_POINTS * 4 + 1];
    uint16_t color;
    /* The same sentences as every other board: the view the core's texts make of the status (spec 10.7). */
    memset(&view_status, 0, sizeof view_status);
    view_status.body = *body;
    view_status.have = 1;
    view_status.confirmed = 1;
    view_status.view = SG_SVIEW_STATUS;
    sg_view_from_status(&view_status, lang, &status_view);
    sg_wipe(&view_status, sizeof view_status);
    color = tone_color(status_view.tone);
    clear();
    /* The level's dot and the company's name, at the top; then the face; then the eyebrow and the line. */
    M5.Display.fillCircle(14, y0 + SG_ROW_COMPANY + 12, 4, color);
    drawable(body->company, sg_font_helvR10_te, company, sizeof company);
    M5.Display.setFont(text_font());
    fit(company, W - 34);
    M5.Display.setTextColor(COLOR_DIM, TFT_BLACK);
    M5.Display.drawString(company, 24, y0 + SG_ROW_COMPANY);
    centered(status_view.eyebrow, y0 + SG_ROW_EYEBROW, text_font(), COLOR_DIM, false);
    /* Grey is no emphasis: an unknown level's line is white throughout. */
    sentence(&status_view, y0 + SG_ROW_LINE, status_view.tone == SG_TONE_NONE ? (uint16_t)TFT_WHITE : color);
    face_on = true;
    face_tone = status_view.tone;
    face_top = y0 + SG_ROW_BAND;
    sg_wipe(&status_view, sizeof status_view);
    status_eyes(true);
    status_drawn = true;
    memcpy(status_revision, body->revision, sizeof status_revision);
    status_lines[0][0] = status_lines[1][0] = 1; /* not equal to any line: both are drawn below */
  } else {
    status_eyes(false);
  }
  for (int i = 0; i < 2; i++) {
    if (strcmp(status_lines[i], lines[i]) != 0) {
      centered(lines[i], y0 + SG_ROW_ITEMS + SG_ITEM_STEP * i, text_font(), i == 0 ? TFT_WHITE : COLOR_DIM, true);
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
  sg_face closed;
  clear();
  /* The face's eyes nearly closed, in grey: they do not move, so they are drawn once. */
  sg_face_dots(SG_VIEW_SERVICE, SG_TONE_NONE, 0, 0.0f, &closed);
  paint_face(&closed, y0 + SG_ROW_OFFLINE_BAND);
  centered(sg_text_of(lang, SG_T_OFFLINE_TITLE), y0 + SG_ROW_OFFLINE_TITLE, title_font(), COLOR_DIM, false);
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
  primary.commits = true;
  taps_from_us = esp_timer_get_time() + 700000;
}

/* A finger that was already on the glass when the screen under it was replaced (by the setup screens, or by the
 * guard's offline screen while a job waited): nothing it does is taken until it has left the glass. */
static bool held_over = false;

extern "C" void sg_ui_drop_held_touch(void) { held_over = true; }

/* When the press that ends in the next click began (spec/device.md 8.1: what counts is when a press began, not when
 * it was lifted), and when the one last returned began, in milliseconds since start. */
static int64_t began_us = 0;
static bool began_seen = false;
static uint64_t last_down_ms = 0;
/* A press that began and was not taken yet by sg_ui_take_press, and whether a finger was down at the last poll. */
static bool press_new = false, finger_down = false;
static uint64_t press_ms = 0;

extern "C" uint64_t sg_ui_last_down_ms(void) { return last_down_ms; }

extern "C" bool sg_ui_take_press(uint64_t *began_ms) {
  if (!press_new) return false;
  press_new = false;
  if (began_ms) *began_ms = press_ms;
  return true;
}

extern "C" bool sg_ui_finger_down(void) { return finger_down; }

/* A press began at `us` (an input of spec/device.md 8.5, whatever it answers). */
static void note_press(int64_t us) {
  press_new = true;
  press_ms = (uint64_t)(us / 1000);
}

extern "C" sg_touch sg_ui_poll(void) {
  M5.update();
  auto t = M5.Touch.getDetail();
  finger_down = t.isPressed();
  if (t.wasPressed()) {
    began_us = esp_timer_get_time();
    began_seen = true;
    note_press(began_us);
  }
  if (held_over) {
    /* Its release (a click) or its five seconds (a hold) answer a screen that is not there any more. */
    if (!t.isPressed()) held_over = false;
    began_seen = false;
    return SG_TOUCH_NONE;
  }
  if ((t.wasHold() || t.wasClicked()) && !began_seen) note_press(esp_timer_get_time());
  if (t.wasHold()) {
    /* As for a click: a beginning this loop did not see is taken as now. */
    last_down_ms = (uint64_t)((began_seen ? began_us : esp_timer_get_time()) / 1000);
    began_seen = false;
    return SG_TOUCH_HOLD;
  }
  if (t.wasClicked()) {
    /* A beginning this loop did not see (it waited in a job meanwhile) is taken as now: never earlier. */
    int64_t from = began_seen ? began_us : esp_timer_get_time();
    began_seen = false;
    /* A press that began before the screen's moment does not reach a button that commits, however late it was
     * lifted; cancel and "not my company?" take it at once (touch_pick.h). */
    sg_touch picked = sg_touch_pick(inside(primary, t.x, t.y), primary.commits, inside(secondary, t.x, t.y),
                                    secondary.commits, from, taps_from_us);
    if (picked != SG_TOUCH_NONE) last_down_ms = (uint64_t)(from / 1000);
    return picked;
  }
  return SG_TOUCH_NONE;
}
