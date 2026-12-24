/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Host check of the setup session's phases (../main/setup_net.c) after a network entered on the form could not be
 * joined (CodeRabbit on 37, setup_net.c:217): while the network opens again (the air is scanned first, seconds) the
 * session says OPENING, not TRYING, so the screen offers Cancel and Reset again and a close is taken, not refused as
 * if a network were still being tried. A close asked during that scan ends the session without handing out the new
 * password. The session task runs to its end inside the call that makes it (tests/stubs/freertos); the radio, the
 * setup access point and storage are stand-ins defined here.
 * Build: from boards/dfrobot-dfr1221,
 *   cc -std=c11 -Wall -Wextra -Werror -I tests/stubs -I main -I ../esp-common/sg_esp -I ../esp-common/sg_esp/tests/stubs \
 *     -I ../../core/include -I ../../core/third_party/monocypher tests/setup_net_test.c main/setup_net.c \
 *     ../esp-common/sg_esp/known_networks.c ../esp-common/sg_esp/wifi_list.c ../esp-common/sg_esp/wifi_pair.c, every ../../core/src .c and ../../core/third_party/monocypher .c, -lm \
 *     -o /tmp/setup_net_test && /tmp/setup_net_test
 */
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "setup_net.h"
#include "storage.h"

static int failures, checks;

#define CHECK(name, cond)                                                \
  do {                                                                   \
    checks++;                                                            \
    if (!(cond)) {                                                       \
      printf("FAIL %s (%s:%d): %s\n", name, __FILE__, __LINE__, #cond); \
      failures++;                                                        \
    }                                                                    \
  } while (0)

/* ---- the stand-ins ---- */

static uint64_t clock_ms = 1000;
static unsigned opens, takes, joins, published_open_after_close;
static bool close_in_second_open;
static sg_setup_net_phase phase_in_second_open;
static bool close_taken_in_second_open;
static bool closed_asked;

static int lock_token;
SemaphoreHandle_t xSemaphoreCreateMutex(void) { return &lock_token; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait) {
  (void)s;
  (void)wait;
  return pdPASS;
}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
  (void)s;
  return pdPASS;
}
BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name, uint32_t stack, void *arg, UBaseType_t prio,
                                   TaskHandle_t *out, BaseType_t core) {
  (void)name;
  (void)stack;
  (void)prio;
  (void)out;
  (void)core;
  fn(arg);
  return pdPASS;
}
void vTaskDelay(TickType_t ticks) {
  sg_setup_net_state st;
  clock_ms += ticks;
  /* Once the person closed it, the network is never said OPEN again. */
  if (closed_asked) {
    sg_setup_net_get(&st);
    if (st.phase == SG_SETUP_NET_OPEN) published_open_after_close++;
  }
}
void vTaskDelete(TaskHandle_t t) { (void)t; }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) {
  (void)t;
  return 0;
}
size_t heap_caps_get_free_size(uint32_t caps) {
  (void)caps;
  return 0;
}
size_t heap_caps_get_largest_free_block(uint32_t caps) {
  (void)caps;
  return 0;
}
void esp_fill_random(void *buf, size_t len) {
  static uint8_t n;
  uint8_t *p = buf;
  while (len--) *p++ = n++;
}
int64_t esp_timer_get_time(void) { return (int64_t)clock_ms * 1000; }
uint64_t sg_uptime_s(void) { return clock_ms / 1000u; }
bool sg_net_join(const char *ssid, const char *password, uint32_t timeout_ms) {
  (void)ssid;
  (void)password;
  joins++;
  clock_ms += timeout_ms; /* tried to the end, and not joined */
  return false;
}
bool sg_net_join_known(const sg_wifi_list *list, uint32_t timeout_ms) {
  (void)list;
  (void)timeout_ms;
  return false;
}
void sg_net_set_known(const sg_wifi_list *list) { (void)list; }
bool sg_net_settled_elsewhere(char ssid[SG_WIFI_SSID_MAX + 1]) {
  (void)ssid;
  return false;
}
void sg_net_leave(void) {}
void sg_net_set_setup(bool open) { (void)open; }

esp_err_t sg_setup_open(const char *name, const char *password, bool failed) {
  (void)name;
  (void)password;
  (void)failed;
  opens++;
  if (opens == 2) {
    /* Opening again after the network the form named could not be joined: the air is being scanned. What the screen
     * reads now, and a close the person asks for now. */
    sg_setup_net_state st;
    sg_setup_net_get(&st);
    phase_in_second_open = st.phase;
    if (close_in_second_open) {
      close_taken_in_second_open = sg_setup_net_close();
      closed_asked = close_taken_in_second_open;
    }
  }
  clock_ms += 3000; /* the scan */
  return ESP_OK;
}
bool sg_setup_take(sg_setup_result *out) {
  if (opens != 1 || takes) return false;
  takes++;
  memset(out, 0, sizeof *out);
  snprintf(out->ssid, sizeof out->ssid, "office");
  snprintf(out->password, sizeof out->password, "a-wrong-one");
  snprintf(out->lang, sizeof out->lang, "en");
  return true;
}
void sg_setup_close(void) {}

int sg_store_get(sg_store_key key, void *out, size_t cap) {
  (void)key;
  (void)out;
  (void)cap;
  return SG_STORE_ABSENT;
}
esp_err_t sg_store_set(sg_store_key key, const void *value, size_t len) {
  (void)key;
  (void)value;
  (void)len;
  return ESP_OK;
}
esp_err_t sg_store_erase(sg_store_key key) {
  (void)key;
  return ESP_OK;
}

/* ---- the checks ---- */

static void reset_rig(bool close_then) {
  opens = takes = joins = published_open_after_close = 0;
  close_in_second_open = close_then;
  close_taken_in_second_open = closed_asked = false;
  phase_in_second_open = SG_SETUP_NET_CLOSED;
}

int main(void) {
  sg_setup_net_state st;

  /* A form that names a network that cannot be joined, then the network opens again; the person closes the screen
   * while the air is scanned. */
  reset_rig(true);
  CHECK("failed join: the session starts", sg_setup_net_start("SHA256:abcd1234"));
  CHECK("failed join: the form was taken and its network tried", takes == 1 && joins == 1);
  CHECK("failed join: the network opens again", opens == 2);
  CHECK("failed join: while it opens again the session says OPENING, not TRYING",
        phase_in_second_open == SG_SETUP_NET_OPENING);
  CHECK("failed join: a close then is taken", close_taken_in_second_open);
  CHECK("failed join: and the new network is never said open after it", published_open_after_close == 0);
  sg_setup_net_get(&st);
  CHECK("failed join: the session ended, closed by the person", !st.running && st.phase == SG_SETUP_NET_CLOSED);
  CHECK("failed join: no password is left to show", st.password[0] == 0);

  /* The same without a close: the network opens again and is said OPEN, with the failure, until the window ends. */
  reset_rig(false);
  CHECK("failed join, no close: the session starts", sg_setup_net_start("SHA256:abcd1234"));
  CHECK("failed join, no close: OPENING while it opens again", phase_in_second_open == SG_SETUP_NET_OPENING);
  sg_setup_net_get(&st);
  CHECK("failed join, no close: the session ended when its time was up", !st.running);

  printf("setup_net_test: %d checks, %d failures\n", checks, failures);
  return failures ? 1 : 0;
}
