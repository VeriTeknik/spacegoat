/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A view is left for every other screen the device has and entered again, many times, at two sizes: LVGL says nothing
 * at error level. A canvas (the view's cloud, the setup network's QR code) is deleted on every such change, and LVGL
 * 9.6.0 reads the first byte of its draw buffer field as an image source when it does: one canvas address in sixteen
 * gave "invalid magic" (boards/common/lvgl/cmake/lvgl-canvas-cache-drop.cmake). The heap is shifted between rounds so
 * that the canvases land at many addresses. The test says how many landed where the unpatched library logs, goes on
 * past its rounds until a view canvas and a QR code have (at most ROUNDS_MAX), and fails when none did rather than pass
 * untried. That takes the allocator of the C library the device runs (glibc, Linux): elsewhere (macOS) the blocks may
 * never land there, and the test then says SKIPPED on one line, loudly, instead of failing; on Linux it fails.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lvgl_log.h"
#include "lvgl_private.h" /* the size of a canvas object and of a draw buffer, for the blocks put in their way */
#include "ui.h"
#include "view_draw.h"

/* Under AddressSanitizer every view canvas lands at the same place in its block, never one LVGL misreads: the run is
 * then for the sanitizer, and the count of addresses tried is not asked for. */
#if defined(__SANITIZE_ADDRESS__)
#define SG_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SG_ASAN 1
#endif
#endif
#ifndef SG_ASAN
#define SG_ASAN 0
#endif
#ifdef __linux__
#define ON_LINUX 1
#else
#define ON_LINUX 0
#endif

#define FP "1234-5678-9ABC-DEF0"
#define ROUNDS 80 /* each round leaves the view once for each screen below and comes back */
#define ROUNDS_MAX 2000 /* more, at most this many, until a canvas and a QR code have landed where LVGL misreads */
#define PADS 23   /* the most blocks of a canvas's size put in the way, in a round */

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

typedef enum { MENU, SETUP, REFUSED, OFFLINE, CRITICAL, SCREENS } screen;
static const char *const screen_names[SCREENS] = {"menu", "setup network (QR code)", "refused", "offline",
                                                  "critical status"};

static lv_obj_t *find(lv_obj_t *obj, const char *name) {
  uint32_t i, n = lv_obj_get_child_count(obj);
  const char *own = lv_obj_get_user_data(obj);
  if (own && strcmp(own, name) == 0) return obj;
  for (i = 0; i < n; i++) {
    lv_obj_t *found = find(lv_obj_get_child(obj, (int32_t)i), name);
    if (found) return found;
  }
  return NULL;
}

/* The byte LVGL 9.6.0 reads when this canvas is deleted: the first of its draw buffer field, the low byte of the
 * pointer it holds. 1 when that byte is one it logs "invalid magic" for. */
static int misread(lv_obj_t *canvas) {
  uint8_t b = (uint8_t)(uintptr_t)lv_canvas_get_draw_buf(canvas);
  return b < 0x20 && b != LV_IMAGE_HEADER_MAGIC && b != LV_IMAGE_HEADER_LEGACY;
}

static sg_view quota(void) {
  sg_view v;
  memset(&v, 0, sizeof v);
  snprintf(v.id, sizeof v.id, "a");
  v.source = SG_VIEW_LOCAL;
  v.tone = SG_TONE_CALM;
  v.shape.kind = SG_SHAPE_RING;
  v.shape.fill = 62;
  snprintf(v.eyebrow, sizeof v.eyebrow, "Quota");
  snprintf(v.line, sizeof v.line, "62%% of the week used");
  return v;
}

static void draw_screen(screen which, sg_lang lang) {
  static sg_flow_view fv;
  static sg_status_body body;
  static sg_ui_menu menu;
  sg_ui_frame frame;
  memset(&fv, 0, sizeof fv);
  memset(&body, 0, sizeof body);
  memset(&menu, 0, sizeof menu);
  memset(&frame, 0, sizeof frame);
  fv.remaining_s = -1;
  fv.screen = SG_SCREEN_STATUS;
  snprintf(body.company, sizeof body.company, "Example Ltd");
  body.level = which == CRITICAL ? SG_LEVEL_CRITICAL : SG_LEVEL_CALM;
  body.label = which == CRITICAL ? SG_LABEL_UNREACHABLE : SG_LABEL_ALL_CALM;
  body.count = 3;
  body.fresh = 1;
  body.show_names = 1;
  if (which == CRITICAL) {
    body.item_count = 1;
    body.items[0].kind = (sg_kind)1;
    snprintf(body.items[0].name, sizeof body.items[0].name, "web-1");
    body.items[0].since_unix = 1796116500u;
  }
  fv.status = &body;
  if (which == REFUSED) {
    fv.screen = SG_SCREEN_REFUSED;
    fv.status = NULL;
    fv.has_primary = 1;
  } else if (which == OFFLINE) {
    fv.screen = SG_SCREEN_OFFLINE;
    fv.reason = SG_REASON_UNREACHABLE;
    fv.status = NULL;
  }
  menu.big_line = -1;
  if (which == MENU) {
    menu.title = sg_text_of(lang, SG_T_MENU_TITLE);
    menu.items[0] = sg_text_of(lang, SG_T_MENU_SETUP);
    menu.items[1] = sg_text_of(lang, SG_T_MENU_CLOSE);
    menu.count = 2;
    frame.menu = &menu;
  } else if (which == SETUP) {
    menu.title = sg_text_of(lang, SG_T_MENU_SETUP);
    menu.lines[0] = sg_text_of(lang, SG_T_SETUP_STEP);
    menu.lines[1] = "wmw8wmw8wmw8";
    menu.big_line = 1;
    menu.qr = "WIFI:T:WPA;S:SpaceGoat-W8MW;P:wmw8wmw8wmw8;;";
    menu.items[0] = sg_text_of(lang, SG_T_RESET_NO);
    menu.count = 1;
    frame.menu = &menu;
  }
  frame.view = &fv;
  frame.fingerprint = FP;
  frame.lang = lang;
  frame.wall_unix = 1796116530u;
  sg_ui_draw(&frame);
}

int main(void) {
  static const int sizes[][2] = {{320, 240}, {800, 480}};
  size_t k;
  unsigned left = 0, qr_seen = 0, untried = 0;
  const size_t pad_size = sizeof(lv_canvas_t), buf_pad_size = sizeof(lv_draw_buf_t);
  lv_init();
  for (k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
    int w = sizes[k][0], h = sizes[k][1], r;
    uint8_t *rgb = calloc((size_t)(w * h), 3);
    lv_display_t *disp = sg_backend_headless(w, h, rgb);
    sg_view v = quota();
    unsigned before = sg_lvgl_errors(), kept = 0, misplaced = 0, qr_misplaced = 0;
    static void *keep[2 * ROUNDS_MAX * SCREENS];
    if (!rgb || !disp || sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
      printf("cannot make a %dx%d display\n", w, h);
      return 2;
    }
    for (r = 0; r < ROUNDS || (r < ROUNDS_MAX && ((!misplaced && !SG_ASAN) || !qr_misplaced)); r++) {
      screen s;
      for (s = 0; s < SCREENS; s++) {
        /* Blocks the size of a canvas, a different number each time, taken before the view is drawn: its canvas
         * cannot take the place the last one had. */
        void *pads[PADS], *buf_pads[PADS];
        int i, n = (r * SCREENS + (int)s) % (PADS + 1), m = (r + 3 * (int)s) % (PADS + 1);
        lv_obj_t *canvas, *qr;
        unsigned errors;
        for (i = 0; i < n; i++) pads[i] = malloc(pad_size);
        /* And one small block kept until the size is done, of a different size each time: what is carved from the
         * heap next starts somewhere else. */
        keep[kept] = malloc((size_t)(16 * (1 + kept * 7 % 31)));
        kept++;
        sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", (float)r / 7.0f, 300, 0, 2);
        lv_refr_now(disp);
        canvas = find(lv_display_get_screen_active(disp), "cloud");
        CHECK(canvas != NULL);
        if (canvas) misplaced += (unsigned)misread(canvas);
        errors = sg_lvgl_errors();
        /* The same for the QR code's draw buffer, a block of its own: when a QR code goes, LVGL misreads the low byte
         * of that block's address. */
        for (i = 0; i < m; i++) buf_pads[i] = malloc(buf_pad_size);
        keep[kept++] = malloc(buf_pad_size * (size_t)(1 + r % 3));
        draw_screen(s, (sg_lang)(r % SG_LANG_COUNT)); /* takes the display: the view's canvas is deleted */
        lv_refr_now(disp);
        left++;
        if (sg_lvgl_errors() != errors)
          printf("LVGL ERROR %dx%d round %d: leaving the view for the %s\n", w, h, r, screen_names[s]);
        qr = find(lv_display_get_screen_active(disp), "qr");
        CHECK((qr != NULL) == (s == SETUP));
        if (qr) {
          qr_seen++;
          qr_misplaced += (unsigned)misread(qr);
        }
        errors = sg_lvgl_errors();
        sg_view_draw(&v, SG_LEVEL_CALM, "Example Ltd", (float)r / 7.0f, 300, 0, 2); /* and back: the QR code goes */
        lv_refr_now(disp);
        if (sg_lvgl_errors() != errors)
          printf("LVGL ERROR %dx%d round %d: entering the view from the %s\n", w, h, r, screen_names[s]);
        for (i = 0; i < n; i++) free(pads[i]);
        for (i = 0; i < m; i++) free(buf_pads[i]);
      }
    }
    while (kept) free(keep[--kept]);
    printf("%dx%d: %d rounds, %u error lines; %u view canvases and %u QR codes were where LVGL 9.6.0 misreads\n", w,
           h, r, sg_lvgl_errors() - before, misplaced, qr_misplaced);
    /* Not one canvas where the unpatched library logs: the run would prove nothing at this size. A failure on Linux;
     * elsewhere the allocator may simply never put one there. */
    if (ON_LINUX) {
      if (!SG_ASAN) CHECK(misplaced > 0);
      CHECK(qr_misplaced > 0);
    } else if ((!SG_ASAN && !misplaced) || !qr_misplaced) {
      untried++;
    }
    lv_display_delete(disp);
    free(rgb);
  }
  printf("the view was left %u times, %u of them for the QR code\n", left, qr_seen);
  if (SG_ASAN) printf("under AddressSanitizer: no view canvas can land where LVGL misreads; the run checks memory\n");
  CHECK(left >= 64);
  CHECK(qr_seen >= 64);
  CHECK(sg_lvgl_errors() == 0);
  printf("%d checks, %d failed\n", checked, failed);
  if (untried)
    printf("SKIPPED view_leave_test: on this system no canvas landed where LVGL 9.6.0 misreads, at %u of 2 sizes; the "
           "canvas fix was NOT tested here (run it on Linux)\n", untried);
  return failed ? 1 : 0;
}
