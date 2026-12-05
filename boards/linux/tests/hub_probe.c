/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * For tests/silent_lookup_test.py only, not installed: the board's status and views requests (hub.c), made one at a
 * time as the worker makes them, each timed on this side from the call to its return.
 *   hub_probe ORIGIN CA_FILE
 * It prints "ready", then reads one command a line: `s` makes the status request, `v` the views request; each is
 * answered with "<s|v> <transport> <http status> <seconds>". It ends at the end of its input.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "hub.h"

static double now_s(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

int main(int argc, char **argv) {
  static char status_body[SG_STATUS_BODY_MAX + 2], views_body[SG_HUBVIEWS_BODY_MAX + 2];
  static const char device_id[] = "6f1c1f2e-3d4b-4a5c-8d7e-9f0a1b2c3d4e";
  sg_hub_config cfg;
  sg_identity id;
  uint8_t seed[32];
  char line[16], path[sizeof SG_HUBVIEWS_PATH + 2];
  if (argc != 3 || strlen(argv[1]) >= sizeof cfg.origin || strlen(argv[2]) >= sizeof cfg.ca_file) {
    fprintf(stderr, "usage: %s ORIGIN CA_FILE\n", argv[0]);
    return 2;
  }
  memset(&cfg, 0, sizeof cfg);
  memcpy(cfg.origin, argv[1], strlen(argv[1]) + 1);
  memcpy(cfg.ca_file, argv[2], strlen(argv[2]) + 1);
  memset(seed, 7, sizeof seed); /* the test knows this key: 32 bytes of 7 */
  sg_identity_from_seed(&id, seed);
  snprintf(path, sizeof path, "%sen", SG_HUBVIEWS_PATH);
  if (sg_hub_global_init() != 0) return 2;
  printf("ready\n");
  fflush(stdout);
  while (fgets(line, sizeof line, stdin)) {
    double start = now_s();
    int transport = 0, http = 0;
    if (line[0] == 's') {
      sg_status_reply r;
      sg_hub_status(&cfg, &id, device_id, &r, status_body);
      transport = (int)r.transport;
      http = r.http_status;
    } else if (line[0] == 'v') {
      sg_hubviews_reply r;
      sg_hub_views(&cfg, &id, device_id, path, &r, views_body);
      http = r.http_status;
    } else {
      continue;
    }
    printf("%c %d %d %.3f\n", line[0], transport, http, now_s() - start);
    fflush(stdout);
  }
  return 0;
}
