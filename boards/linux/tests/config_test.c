/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "config.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static int parse(const char *text, size_t len, sg_settings *out) {
  memset(out, 0, sizeof *out);
  return sg_config_parse(text, len, out);
}

#define PARSE(lit, out) parse((lit), sizeof(lit) - 1, (out))

int main(void) {
  sg_settings c;
  static char big[8192];
  size_t n;

  /* A file as the example writes it. */
  CHECK(PARSE("# a comment\nhub = https://hub.example\nlang = en\n  views =  b a:5 \t\r\ntouch_range = 200 3900 470 3900\n", &c) == 0);
  CHECK(strcmp(c.hub.origin, "https://hub.example") == 0 && c.lang == SG_LANG_EN);
  CHECK(c.have_views && strcmp(c.views, "b a:5") == 0);
  CHECK(c.have_touch_range && c.touch_range[1] == 3900);
  /* The last line needs no line feed. */
  CHECK(PARSE("hub = https://hub.example\nviews = a", &c) == 0 && c.have_views && strcmp(c.views, "a") == 0);
  /* No views line: none. */
  CHECK(PARSE("hub = https://hub.example\n", &c) == 0 && !c.have_views);
  /* No hub: refused. */
  CHECK(PARSE("views = a\n", &c) != 0);

  /* A NUL byte anywhere is not a text file: the whole file is refused, as a value too long for its place is, and
   * nothing after it is read as a line of its own or skipped as the tail of one. */
  CHECK(PARSE("hub = https://hub.example\nlang = e\0n\nviews = b a\n", &c) != 0);
  CHECK(PARSE("hub = https://hub.example\n# a comm\0ent\nviews = b a\n", &c) != 0);
  CHECK(PARSE("hub = https://hub.example\nviews = b a\n\0", &c) != 0);
  CHECK(PARSE("\0hub = https://hub.example\n", &c) != 0);

  /* A line longer than a line can be is dropped whole, and only it: the next line is read. A views line that is
   * dropped is still a views line, kept empty so that the loop refuses it and says so. */
  n = 0;
  n += (size_t)snprintf(big + n, sizeof big - n, "views = ");
  memset(big + n, 'a', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "\nhub = https://hub.example\nlang = en\n");
  CHECK(parse(big, n, &c) == 0 && c.have_views && c.views[0] == 0 && c.lang == SG_LANG_EN);
  n = 0;
  n += (size_t)snprintf(big + n, sizeof big - n, "sound = ");
  memset(big + n, 'a', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "\nhub = https://hub.example\nviews = b a\n");
  CHECK(parse(big, n, &c) == 0 && c.have_views && strcmp(c.views, "b a") == 0 && c.sound[0] == 0);
  /* Wherever the key stands in a line too long to read, it is seen: after more spaces than a line can hold, and with
   * more spaces than that between it and its `=`. Another key so placed is not taken for it. */
  n = 0;
  n += (size_t)snprintf(big + n, sizeof big - n, "hub = https://hub.example\nviews = b a\n");
  memset(big + n, ' ', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "views = c d\n");
  CHECK(parse(big, n, &c) == 0 && c.have_views && c.views[0] == 0);
  n = 0;
  n += (size_t)snprintf(big + n, sizeof big - n, "hub = https://hub.example\n\tviews");
  memset(big + n, '\t', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "= c d\n");
  CHECK(parse(big, n, &c) == 0 && c.have_views && c.views[0] == 0);
  n = 0;
  n += (size_t)snprintf(big + n, sizeof big - n, "hub = https://hub.example\n");
  memset(big + n, ' ', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "viewsx = c d\n");
  memset(big + n, ' ', 1100);
  n += 1100;
  n += (size_t)snprintf(big + n, sizeof big - n, "sound = views\n");
  CHECK(parse(big, n, &c) == 0 && !c.have_views);
  /* A views value of the longest line the core reads is kept whole; one byte more is kept empty, never cut. */
  n = (size_t)snprintf(big, sizeof big, "hub = https://hub.example\nviews = ");
  memset(big + n, 'b', SG_ROTATION_LINE_MAX);
  n += SG_ROTATION_LINE_MAX;
  big[n++] = '\n';
  CHECK(parse(big, n, &c) == 0 && c.have_views && strlen(c.views) == SG_ROTATION_LINE_MAX);
  n = (size_t)snprintf(big, sizeof big, "hub = https://hub.example\nviews = ");
  memset(big + n, 'b', SG_ROTATION_LINE_MAX + 1);
  n += SG_ROTATION_LINE_MAX + 1;
  big[n++] = '\n';
  CHECK(parse(big, n, &c) == 0 && c.have_views && c.views[0] == 0);
  /* A file larger than a configuration file is refused. */
  CHECK(sg_config_parse(big, SG_CONFIG_MAX + 1, &c) != 0);

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
