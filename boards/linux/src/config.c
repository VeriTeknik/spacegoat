/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "config.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "press.h"

static char *trim(char *s) {
  char *end;
  while (*s == ' ' || *s == '\t') s++;
  end = s + strlen(s);
  while (end > s && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\n' || end[-1] == '\r')) *--end = 0;
  return s;
}

/* The `len` bytes at `line` start with `key`, as a key: spaces or tabs before it, and only spaces or tabs, then `=`,
 * after it. Read in the line itself, however long: a key behind more spaces than a line can hold is still the key. */
static int is_key(const char *line, size_t len, const char *key) {
  size_t n = strlen(key), i = 0;
  while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
  if (len - i < n || memcmp(line + i, key, n) != 0) return 0;
  for (i += n; i < len && (line[i] == ' ' || line[i] == '\t'); i++) {}
  return i < len && line[i] == '=';
}

int sg_config_parse(const char *text, size_t len, sg_settings *config) {
  /* Room for the longest views line the core reads, its key and the spaces around it. */
  char line[1024];
  size_t at = 0;
  int have_hub = 0;
  if (!text || len > SG_CONFIG_MAX) return -1;
  /* A byte 0 makes it something other than a text file: refused whole, as a value too long for its place is. Read
   * line by line it would also have ended the line it is in early and made the next one look like that line's
   * tail, which is dropped: a views line could go without a word. */
  if (memchr(text, 0, len)) {
    fprintf(stderr, "sg: the configuration file holds a byte 0; it is not used\n");
    return -1;
  }
  while (at < len) {
    const char *end = memchr(text + at, '\n', len - at);
    size_t n = (end ? (size_t)(end - text) : len) - at;
    char *eq, *key, *value;
    if (n >= sizeof line) {
      /* A line longer than a line can be is dropped whole, and only it. A views line dropped is still a views line
       * that the device does not read: it is kept empty, and the loop says so. */
      if (is_key(text + at, n, "views")) {
        config->views[0] = 0;
        config->have_views = 1;
      }
      at += n + 1;
      continue;
    }
    memcpy(line, text + at, n);
    line[n] = 0;
    at += n + 1;
    eq = strchr(line, '=');
    if (!eq || trim(line)[0] == '#') continue;
    *eq = 0;
    key = trim(line);
    value = trim(eq + 1);
    if (strcmp(key, "hub") == 0) {
      /* An address too long for its place is refused, never cut: a cut address is another address. */
      if (strlen(value) >= sizeof config->hub.origin) return -1;
      snprintf(config->hub.origin, sizeof config->hub.origin, "%s", value);
      have_hub = 1;
    } else if (strcmp(key, "lang") == 0) {
      if (strcasecmp(value, "en") == 0) config->lang = SG_LANG_EN;
      else if (strcasecmp(value, "tr") == 0) config->lang = SG_LANG_TR;
      else fprintf(stderr, "sg: lang must be tr or en; tr is used\n");
    } else if (strcmp(key, "sound") == 0) {
      if (strlen(value) >= sizeof config->sound) return -1;
      memcpy(config->sound, value, strlen(value) + 1);
    } else if (strcmp(key, "button") == 0) {
      if (strlen(value) >= sizeof config->button) return -1;
      memcpy(config->button, value, strlen(value) + 1);
    } else if (strcmp(key, "touch") == 0) {
      if (strlen(value) >= sizeof config->touch) return -1;
      memcpy(config->touch, value, strlen(value) + 1);
    } else if (strcmp(key, "views") == 0) {
      /* Never cut: a cut line is another line. One that is too long is kept empty, which the loop refuses and says. */
      config->have_views = 1;
      if (strlen(value) > SG_ROTATION_LINE_MAX) config->views[0] = 0;
      else memcpy(config->views, value, strlen(value) + 1);
    } else if (strcmp(key, "touch_range") == 0) {
      /* A range that is not four numbers is not half used: the panel's own range stands, and it is said. */
      config->have_touch_range = sg_touch_range_parse(value, config->touch_range) == 0;
      if (!config->have_touch_range) fprintf(stderr, "sg: touch_range must be four numbers (left right top bottom); it is not used\n");
    }
  }
  return have_hub ? 0 : -1;
}
