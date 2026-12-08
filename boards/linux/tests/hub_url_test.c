/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The URL of a request holds the longest origin a configuration takes and the longest path a request names (the
 * artifact's), and one that does not fit is refused, never cut short. */
#include <stdio.h>
#include <string.h>

#include "hub.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

int main(void) {
  char origin[SG_HUB_URL_MAX], path[SG_HUB_PATH_MAX + 1], url[SG_HUB_REQUEST_URL_MAX], want[512], small[40];
  /* The longest origin sg_hub_origin_ok takes in a configuration's buffer: https://, a host, :65535. */
  memset(origin, 0, sizeof origin);
  memcpy(origin, "https://", 8);
  memset(origin + 8, 'a', sizeof origin - 1 - 8 - 6);
  memcpy(origin + sizeof origin - 1 - 6, ":65535", 6);
  CHECK(strlen(origin) == SG_HUB_URL_MAX - 1);
  CHECK(sg_hub_origin_ok(origin) == 0);
  /* The artifact path: 90 characters. */
  snprintf(path, sizeof path, "/api/ops/devices/artifact/%064d", 0);
  CHECK(strlen(path) == 90);
  CHECK(sg_hub_url(url, sizeof url, origin, path) == 0);
  snprintf(want, sizeof want, "%s%s", origin, path);
  CHECK(strcmp(url, want) == 0);
  /* The longest path any request may name still fits. */
  memset(path, 'p', SG_HUB_PATH_MAX);
  path[0] = '/';
  path[SG_HUB_PATH_MAX] = 0;
  CHECK(sg_hub_url(url, sizeof url, origin, path) == 0 && strlen(url) == SG_HUB_URL_MAX - 1 + SG_HUB_PATH_MAX);
  /* One that does not fit is refused and leaves nothing. */
  CHECK(sg_hub_url(small, sizeof small, origin, "/api/ops/devices/status") == -1 && small[0] == 0);
  printf("%d/%d checks passed\n", checked - failed, checked);
  return failed ? 1 : 0;
}
