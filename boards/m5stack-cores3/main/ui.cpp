/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "ui.h"

#include <M5Unified.h>
#include <string.h>

#include "esp_timer.h"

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

void clear() {
  pairing_drawn = false;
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

extern "C" void sg_ui_tone(sg_tone tone) {
  switch (tone) {
    case SG_TONE_READY: M5.Speaker.tone(880, 120); break;
    case SG_TONE_PAIRED: M5.Speaker.tone(1175, 110); vTaskDelay(pdMS_TO_TICKS(130)); M5.Speaker.tone(1568, 180); break;
    case SG_TONE_ERROR: M5.Speaker.tone(220, 250); break;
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
  button(primary, 10, H - 44, 140, 36, sg_text_of(lang, SG_T_RESET_NO), 0x4208, TFT_WHITE);
  button(secondary, 170, H - 44, 140, 36, sg_text_of(lang, SG_T_RESET_YES), TFT_RED, TFT_WHITE);
  taps_from_us = esp_timer_get_time() + 700000;
}

extern "C" sg_touch sg_ui_poll(void) {
  M5.update();
  auto t = M5.Touch.getDetail();
  if (t.wasHold()) return SG_TOUCH_HOLD;
  if (t.wasClicked() && esp_timer_get_time() >= taps_from_us) {
    if (inside(primary, t.x, t.y)) return SG_TOUCH_PRIMARY;
    if (inside(secondary, t.x, t.y)) return SG_TOUCH_SECONDARY;
  }
  return SG_TOUCH_NONE;
}
