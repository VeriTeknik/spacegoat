/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* A view on the screen (spec/device.md, "Views"): one cloud of particles in the view's shape, and its texts. */
#ifndef SG_VIEW_DRAW_H
#define SG_VIEW_DRAW_H

#include "sg/core.h"
#include "sg_strings.h"

/* The particles of the cloud, on every screen size: measured on the devices, far above what the loop's 30 frames a
 * second need. */
#define SG_VIEW_PARTICLES 1500u
/* The most turns the progress bar draws; a rotation of 12 views under decision_pending has 24. */
#define SG_VIEW_SEGMENTS_MAX 32u

/*
 * Draws `v` on the screen sg_ui_create was given, in place of whatever is there. `status_level` is the company's level
 * from the status the device read: the dot in the top left corner shows it, whatever the view is. `company` is the
 * company's name beside the dot (NULL: none). `t` is in seconds; the cloud moves with it. `index`, `count` and
 * `progress` are those of sg_rotation_progress: `count` segments at the bottom, segment `index` filled to
 * `progress` thousandths; no bar when `count` is below 2. The texts are built again only when they change; the cloud
 * is drawn on every call, each particle easing from where it stood towards its point, so a new view morphs out of the
 * last. With the same inputs after sg_view_forget, the drawn frame is the same.
 */
void sg_view_draw(const sg_view *v, sg_level status_level, const char *company, float t, unsigned progress, unsigned index, unsigned count);
/* Forgets where the particles stand and what was drawn: the next sg_view_draw builds everything and puts every
 * particle at its point at once. Every copy this layer kept of a view's texts and numbers (the company's name, its
 * services' names, figures) is wiped: a board calls it whenever another screen stands, so that a company whose data
 * the core dropped (spec/device.md 7.5) leaves nothing behind here. */
void sg_view_forget(void);
/* For tests: 1 when `needle` (bytes) is in any of the copies sg_view_forget wipes. */
int sg_view_cache_holds(const char *needle);
/* For tests: 1 when every copy sg_view_forget wipes is all zero bytes (the figures too, which no needle finds). */
int sg_view_cache_empty(void);
/* Up to two lines of the board's own that stand on every view until they are set again, each whole on a line of its
 * own across the top, in the attention colour, as the board's other screens draw them: that storage is not
 * protected (a development build) and that cards from the network are on (spec/device.md, section 9.5, "every
 * screen says so"). NULL or "": none. Copied; at most SG_VIEW_NOTICE_MAX bytes of each are kept. */
#define SG_VIEW_NOTICE_MAX 160
void sg_view_set_notices(const char *first, const char *second);
/* On a round display, where a view is a dial with no room for a sentence across its top: 1 puts a small "!" in the
 * attention colour on every view, across from the status dot, for a development build whose words the board's other
 * screens carry (sg_ui_frame.dev_mode). A notice of section 9.5 is never one of these: it goes to
 * sg_view_set_notices and is said in words. 0 (the default): none. Nothing on a rectangular display. */
void sg_view_set_dev_mark(int on);
/* For tests: where body or node `k` of the view last drawn stands on the screen, as far as its particles reach, as
 * x1, y1, x2, y2; 0 when that view has no such body or node. */
int sg_view_shape_box(unsigned k, int32_t box[4]);
/* For tests: the room the bodies or the constellation of the view last drawn are drawn in, above the list of their
 * names, as x1, y1, x2, y2; 0 when that view has no list. */
int sg_view_shape_room(int32_t box[4]);
/* The language the board writes a number in, in the list of names ("%62" in Turkish, "62%" in English). Turkish until
 * set. */
void sg_view_set_lang(sg_lang lang);

#endif
