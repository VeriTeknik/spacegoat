/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The screens of the display device, drawn with LVGL from what the core's screen flow hands out. This layer decides
 * nothing: which screen, which buttons, which name and whether a status may be shown all come in sg_flow_view. */
#ifndef SG_UI_H
#define SG_UI_H
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"
#include "sg/core.h"
#include "sg_strings.h"

/* The device's own menu: a title, a few lines, and a list to choose from. Drawn in place of everything else: nothing
 * of the company is on a menu. The strings must stay valid until the next sg_ui_draw. */
#define SG_UI_MENU_ITEMS 7
#define SG_UI_MENU_LINES 4
typedef struct {
  const char *title;
  const char *lines[SG_UI_MENU_LINES]; /* NULL: none. lines[big_line] is drawn large (a secret to be read off) */
  int big_line;                        /* -1: none */
  /* Bit i: lines[i] holds a name a person types (the setup network's) and is never broken across lines. The big line
   * never is either. */
  unsigned whole_lines;
  const char *items[SG_UI_MENU_ITEMS];
  int count, focus;
  const char *qr; /* not NULL: this text as a QR code beside the lines (the setup network, for a phone to read) */
  /* On a round display, a menu of two items: the two on one line, the first on the left half of the circle and the
   * second on the right, in the small letters. Elsewhere nothing. */
  int side_by_side;
} sg_ui_menu;

typedef struct {
  const sg_flow_view *view;
  const char *fingerprint;
  sg_lang lang;
  uint64_t wall_unix;  /* for "for how long"; read only on the status screen */
  int dev_mode;        /* a line that says stored secrets are not protected by hardware */
  int focus_secondary; /* which button has the focus; the primary one unless the person moved it */
  const sg_card *card; /* not NULL: this card is drawn in place of the status screen. Only the loop decides that,
                          with sg_cards_showing; the screen layer draws it so that it cannot be taken for the status */
  const sg_ui_menu *menu; /* not NULL: the menu is on the screen */
  int net_open;           /* cards from the network are on: said on every screen */
  sg_text halt_text;   /* on the "stopped" screen: a text of the board's own in place of the reason; 0: none */
  sg_text no_network_hint; /* on the "no network" screen: how this board gets a network; 0: the host's (its
                              operating system sets the network up) */
} sg_ui_frame;

/* A round display (called before sg_ui_create; 0, the default: a rectangular one). Everything is then drawn inside the
 * circle, centred on the screen, with letters sized by the circle's diameter. The screens take the whole circle:
 * sg_ui_root is the circle's square, and every line of their column is as wide as the circle is where that line
 * stands. The views take the circle as well and are drawn as dials (view_draw.c, "a round display: the dial"): sg_ui_root
 * is the same square while they draw. The root and the screen around it are transparent, so that a board may draw
 * beneath them on LVGL's bottom layer. */
void sg_ui_set_round(int round);
int sg_ui_is_round(void);
/* Whether "erase everything" also erases the network the device saved for itself: the reset question then says so
 * (SG_T_RESET_BODY, the DFR1221); otherwise it names the key and the pairing (SG_T_RESET_BODY_HOST: Linux, whose
 * network is the machine's). */
void sg_ui_set_reset_erases_network(int on);
/* `ttf` must stay valid for as long as the display does. Returns 0, or -1 when the font cannot be used. */
int sg_ui_create(lv_display_t *disp, const void *ttf, size_t ttf_len);
/* Builds the screen again only when something on it changed. */
void sg_ui_draw(const sg_ui_frame *frame);
/* What is on the screen is not what was drawn (something else blanked it): the next sg_ui_draw draws it all. */
void sg_ui_forget(void);
/* For tests: the name of the first thing on the screen that does not fit where it is; 0 when everything fits. */
int sg_ui_overflowing(char *where, size_t cap);
/* For tests: the text of the label of that name as it stands on the screen (after cutting); 0 when there is none. */
int sg_ui_text_of(const char *name, char *out, size_t cap);
/* For tests: 1 when something of that name is on the screen. */
int sg_ui_has(const char *name);
/* A sender's secret as it is read off the screen: its hex digits in groups of four, on two lines. `out` has
 * SG_UI_SECRET_TEXT bytes. 1, or 0 with `out` empty when `hex` is not exactly the digits of one secret. */
#define SG_UI_SECRET_TEXT (2 * SG_CARDNET_SECRET_LEN + 8)
int sg_ui_secret_text(const char *hex, char out[SG_UI_SECRET_TEXT]);
/* For a touch screen on a menu: the item at the point, or -1. */
int sg_ui_menu_item_at(int32_t x, int32_t y);
/* For a touch screen: 1 when the point is on the primary button, 2 on the secondary, 0 elsewhere. */
int sg_ui_button_at(int32_t x, int32_t y);

/* ---- for the view drawer (view_draw.c), which builds on the same screen ---- */

/* The palette. Placeholders until the panel's palette is published; the same values as the first board. */
#define SG_UI_COLOR_BG 0x000000
#define SG_UI_COLOR_TEXT 0xFFFFFF
#define SG_UI_COLOR_DIM 0xC6C3C6
#define SG_UI_COLOR_CALM 0x2EA06E
#define SG_UI_COLOR_WARN 0xE6A01E
#define SG_UI_COLOR_CRITICAL 0xDC3C32
/* No level: a grey with no colour in it, so that it is never taken for the owner's blue (spec/device.md 10.3). */
#define SG_UI_COLOR_CLOSED 0x8C8C8C
#define SG_UI_COLOR_BUTTON 0x39414D

/* The screen is built by one drawer at a time: the screens above or the views. */
typedef enum { SG_UI_OWNER_NONE, SG_UI_OWNER_SCREENS, SG_UI_OWNER_VIEWS } sg_ui_owner;
/* Takes the screen for `who`. 1 when it was not `who`'s: it is empty now, and everything is to be built again. */
int sg_ui_take(sg_ui_owner who);
lv_obj_t *sg_ui_root(void);
/* Empties the root and gives it its own look again (black; on a round display transparent, and where it stands for
 * whoever now draws: the circle for the screens, the views' rectangle in it for the views): what a drawer does first
 * on every build. */
void sg_ui_clean_root(void);
/* The root's size for whoever now draws (on a round display the views' room is not the screens'). */
void sg_ui_size(int32_t *w, int32_t *h);
/* `n` pixels of a 320x240 display, at this display's size. */
int32_t sg_ui_px(int32_t n);
/* On a round display: how wide a box centred on the circle may be from row y1 to row y2 of the root and still stand
 * inside the circle, less `inset` on each side; 0 on a rectangular one. */
int32_t sg_ui_round_chord(int32_t y1, int32_t y2, int32_t inset);
typedef enum { SG_UI_FONT_SMALL, SG_UI_FONT_TEXT, SG_UI_FONT_TITLE, SG_UI_FONT_BIG, SG_UI_FONT_TINY } sg_ui_font_role;
/* `density` 0: the usual sizes; anything else: the smaller ones. */
const lv_font_t *sg_ui_font(int density, sg_ui_font_role role);
/* The display face (boards/common/lvgl/fonts), for the eyebrow and the line of a view: the same sizes as sg_ui_font for
 * SG_UI_FONT_SMALL, _TEXT and _TITLE (any other role: sg_ui_font's). A letter it does not have is drawn in the plain
 * face, so whatever sg_ui_drawable lets through is drawn. */
const lv_font_t *sg_ui_display_font(int density, sg_ui_font_role role);
/* The plain face at the sizes a list of names may take, from the largest (step 0, the size of SG_UI_FONT_SMALL) down
 * by one pixel of a 320x240 display a step; NULL past the smallest. Its digits are all as wide: numbers stand in
 * columns. */
#define SG_UI_LIST_SIZES 7
const lv_font_t *sg_ui_list_font(unsigned step);
/* A text made drawable as a name is: one code point for each code point, a letter the font lacks a question mark. */
void sg_ui_drawable(char *out, size_t cap, const char *text);

/* The font, built into the program (boards/common/lvgl/fonts): no file to find on the device. */
extern const unsigned char sg_font_ttf[];
extern const size_t sg_font_ttf_len;
extern const unsigned char sg_display_ttf[];
extern const size_t sg_display_ttf_len;

/* The largest width or height a runner takes for a display in memory or a window: every product of the two (and four
 * bytes a pixel) then fits in 32 bits. */
#define SG_UI_SIDE_MAX 4096
/* A display that draws into memory: `rgb` receives width*height*3 bytes after every lv_refr_now. NULL for a side
 * outside 1 to SG_UI_SIDE_MAX. */
lv_display_t *sg_backend_headless(int32_t width, int32_t height, uint8_t *rgb);
/* The machine's own screen (Linux, DRM/KMS). NULL when there is none to be had. Never waits for the kernel. */
lv_display_t *sg_backend_drm(void);
/* Blanks the screen and gives it back. */
void sg_backend_drm_close(void);
/* Black, at once, from any thread: for a watcher that finds the loop not turning. */
void sg_backend_drm_blank(void);
/* After a blank: the screen is drawn anew whole from the next frame, which may be shown again. Until this is called,
 * no frame finished after the blank is shown. */
void sg_backend_drm_redrawn(void);
/* The serial the next finished frame will have: the first frame of a screen that is new from now. */
uint64_t sg_backend_drm_next_frame(void);
/* Whether frame `want` or a later one is on the glass, after waiting for a flip that is out (100 ms at most): 1 it
 * is; 0 not yet, a flip that is out shows one; -1 not, and the screen must be drawn again (display_flip.h). */
int sg_backend_drm_presented(uint64_t want);
/* What sg_backend_drm_tend found. */
#define SG_DRM_LATE_FLIP 1 /* a flip given up on came after all: what was counted as presented may not have been on
                            * the glass, so the screen is new again and drawn again (sg_flip_take_revoked) */
#define SG_DRM_GAVE_UP 2   /* a flip out for FLIP_LOST_MS was given up on: what it was to show is drawn again */
/* Reads what the kernel has to say, without waiting, and gives up on a flip out too long: called on every turn, also
 * while nothing waits to be presented, so that neither a late flip nor a lost one goes unseen on a screen that stands
 * still or shows only a moved focus. A mask of SG_DRM_*; 0 when nothing happened. */
int sg_backend_drm_tend(void);
#endif
