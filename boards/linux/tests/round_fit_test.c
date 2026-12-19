/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * On a round display every line of a screen is as wide as the circle is where that line stands (ui.c, round_fit), and
 * stays so when a line changes after it was first fitted: build() fits the column more than once (after the buttons
 * are made as tall as each other, after the item line is cut to its width), and each of those calls must fit again
 * every line fitted before, not only those still as wide as the root. A line fitted once has a width of its own.
 *
 * The reset question is drawn by the layer's own code at its largest letters. Its text then grows by a line, which
 * moves the centred column: the lines fitted in the first pass now stand where the circle has another width. Fitting
 * the column again must fit those lines to where they now stand, keep everything inside the circle, and keep the
 * largest letters (a screen that does not fit falls to smaller ones).
 *
 * This file includes ui.c to reach round_fit and the layout it fits.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ui.c"

static int failures;

static void expect(int ok, const char *lang, const char *what) {
  printf("%s %s: %s\n", ok ? "ok  " : "FAIL", lang, what);
  if (!ok) failures++;
}

/* Whether every line round_fit is given is as wide as the circle is where it stands now. */
static int lines_fitted(const char **which) {
  uint32_t i, n = lv_obj_get_child_count(ui.root);
  lv_obj_update_layout(ui.root);
  for (i = 0; i < n; i++) {
    lv_obj_t *line = lv_obj_get_child(ui.root, (int32_t)i);
    const char *name = (const char *)lv_obj_get_user_data(line);
    lv_area_t a;
    int32_t want;
    if (!name || (strcmp(name, "title") && strcmp(name, "body") && strcmp(name, "buttons"))) continue;
    lv_obj_get_coords(line, &a);
    want = chord(a.y1, a.y2, px(6));
    if (want > lv_obj_get_content_width(ui.root)) want = lv_obj_get_content_width(ui.root);
    if (want < ui.side / 3) want = ui.side / 3;
    if (lv_obj_get_width(line) != want) {
      *which = name;
      return 0;
    }
  }
  return 1;
}

static lv_obj_t *child_named(const char *name) {
  uint32_t i, n = lv_obj_get_child_count(ui.root);
  for (i = 0; i < n; i++) {
    lv_obj_t *c = lv_obj_get_child(ui.root, (int32_t)i);
    const char *mine = (const char *)lv_obj_get_user_data(c);
    if (mine && strcmp(mine, name) == 0) return c;
  }
  return NULL;
}

int main(void) {
  static const sg_lang langs[] = {SG_LANG_TR, SG_LANG_EN};
  const int32_t side = 360;
  size_t k;
  uint8_t *rgb = calloc((size_t)(side * side), 3);
  lv_display_t *disp;
  lv_init();
  disp = sg_backend_headless(side, side, rgb);
  sg_ui_set_round(1);
  if (!rgb || !disp || sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
    printf("cannot make a %dx%d round display\n", (int)side, (int)side);
    return 2;
  }
  for (k = 0; k < sizeof langs / sizeof langs[0]; k++) {
    const char *lang = langs[k] == SG_LANG_EN ? "en" : "tr", *which = "", *where = "";
    sg_flow_view fv;
    sg_ui_frame frame;
    lv_obj_t *body, *buttons;
    lv_area_t before, after;
    char longer[TEXT_MAX];
    memset(&fv, 0, sizeof fv);
    memset(&frame, 0, sizeof frame);
    fv.screen = SG_SCREEN_RESET_CONFIRM;
    fv.remaining_s = -1;
    frame.view = &fv;
    frame.lang = langs[k];
    frame.fingerprint = "";
    sg_ui_draw(&frame);
    body = child_named("body");
    buttons = child_named("buttons");
    if (!body || !buttons) {
      expect(0, lang, "the reset question has its text and its buttons");
      continue;
    }
    expect(lv_obj_get_style_text_font(body, 0) == ui.font[0][F_TEXT], lang, "the question is drawn at the largest letters");
    expect(lines_fitted(&which), lang, "each line is as wide as the circle where it stands");
    lv_obj_get_coords(buttons, &before);

    /* A later change to a line fitted in the first pass: the text takes one line more. */
    snprintf(longer, sizeof longer, "%s\n%s", lv_label_get_text(body), langs[k] == SG_LANG_EN ? "One more line." : "Bir satır daha.");
    lv_label_set_text(body, longer);
    round_fit();
    lv_obj_get_coords(buttons, &after);
    expect(after.y1 != before.y1, lang, "the buttons moved: the column was laid out again");
    which = "";
    expect(lines_fitted(&which), lang, "after it, the lines fitted before are fitted again where they now stand");
    if (*which) printf("     the line not fitted again: %s\n", which);
    /* What sg_ui_draw asks of each density: a screen that does not fit here is drawn again with smaller letters. */
    expect(fits(&where), lang, "everything stands inside the circle at the largest letters");
    if (*where) printf("     what stands outside: %s\n", where);
  }
  printf("round_fit_test: %d failed\n", failures);
  return failures ? 1 : 0;
}
