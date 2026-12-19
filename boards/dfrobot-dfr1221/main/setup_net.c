/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "setup_net.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "sg/core.h"
#include "storage.h"

static const char *TAG = "sg_setup";

/* How long a network entered on the form is tried, as on the CoreS3 board. */
#define TRY_MS 30000u

static SemaphoreHandle_t lock;
static sg_setup_net_state shared; /* under the lock */
static volatile bool close_asked;
static char session_name[32];

/* Development only (CONFIG_SG_DEV_INPUT_TRACE, main/Kconfig.projbuild): when the close is asked for and when the
 * session sees it, in milliseconds since start as the log's own stamps. Never the password or the network's name. */
#if CONFIG_SG_DEV_INPUT_TRACE
#define SETUP_TRACE(...) ESP_LOGI(TAG, __VA_ARGS__)
#else
#define SETUP_TRACE(...) ((void)0)
#endif
#define TRACE_MS() ((unsigned long long)(esp_timer_get_time() / 1000))

static void publish(sg_setup_net_phase phase, const char *password, bool failed, uint64_t deadline_s) {
  uint64_t now = sg_uptime_s();
  xSemaphoreTake(lock, portMAX_DELAY);
  shared.phase = phase;
  snprintf(shared.name, sizeof shared.name, "%s", session_name);
  sg_wipe(shared.password, sizeof shared.password);
  if (password) snprintf(shared.password, sizeof shared.password, "%s", password);
  shared.failed = failed;
  shared.left_s = deadline_s > now ? (unsigned)(deadline_s - now) : 0;
  xSemaphoreGive(lock);
}

/* A form was taken and the "saved" page has had its time: the network it names is tried, unless the person closed the
 * session first. Decided under the lock against sg_setup_net_close: either the close came first, and nothing is tried
 * or saved and TRYING is never said, or TRYING is said first, and the close is refused (the loop then shows TRYING). */
static bool begin_trying(bool failed, uint64_t deadline_s) {
  uint64_t now = sg_uptime_s();
  bool closed;
  xSemaphoreTake(lock, portMAX_DELAY);
  closed = close_asked;
  if (!closed) {
    shared.phase = SG_SETUP_NET_TRYING;
    snprintf(shared.name, sizeof shared.name, "%s", session_name);
    sg_wipe(shared.password, sizeof shared.password);
    shared.failed = failed;
    shared.left_s = deadline_s > now ? (unsigned)(deadline_s - now) : 0;
  }
  xSemaphoreGive(lock);
  return !closed;
}

static uint8_t random_byte(void *ctx) {
  uint8_t b;
  (void)ctx;
  esp_fill_random(&b, 1);
  return b;
}

/* A new password each time the network opens, from the pairing code alphabet, never stored: a photo of an earlier
 * setup screen opens nothing later. */
static bool new_password(char out[SG_SETUP_PASS_LEN + 1]) {
  char a[SG_CODE_LEN + 1], b[SG_CODE_LEN + 1];
  if (sg_pairing_code(random_byte, NULL, a) != 0 || sg_pairing_code(random_byte, NULL, b) != 0) return false;
  memcpy(out, a, SG_CODE_LEN);
  memcpy(out + SG_CODE_LEN, b, SG_SETUP_PASS_LEN - SG_CODE_LEN);
  out[SG_SETUP_PASS_LEN] = 0;
  sg_wipe(a, sizeof a);
  sg_wipe(b, sizeof b);
  return true;
}

/* The saved network, as the CoreS3 board reads it: one value, or the earlier firmware's two. 1, 0 or -1 (a fault). */
static int saved_network(char ssid[SG_WIFI_SSID_MAX + 1], char password[SG_WIFI_PASS_MAX + 1]) {
  uint8_t blob[SG_WIFI_PAIR_MAX + 1];
  int len = sg_store_get(SG_KEY_WIFI, blob, sizeof blob), name_len, pass_len;
  bool ok;
  if (len == SG_STORE_FAULT) return -1;
  if (len != SG_STORE_ABSENT) {
    ok = sg_wifi_pair_unpack(blob, (size_t)len, ssid, password);
    sg_wipe(blob, sizeof blob);
    return ok ? 1 : -1;
  }
  name_len = sg_store_get(SG_KEY_SSID, ssid, SG_WIFI_SSID_MAX + 1);
  if (name_len == SG_STORE_FAULT) return -1;
  if (name_len <= 0) return 0;
  pass_len = sg_store_get(SG_KEY_WIFI_PASS, password, SG_WIFI_PASS_MAX + 1);
  if (pass_len == SG_STORE_FAULT) return -1;
  if (pass_len == SG_STORE_ABSENT) {
    /* A name whose password was never written is no network. */
    sg_wipe(ssid, SG_WIFI_SSID_MAX + 1);
    return 0;
  }
  return 1;
}

int sg_setup_net_join_saved(void) {
  char ssid[SG_WIFI_SSID_MAX + 1], password[SG_WIFI_PASS_MAX + 1];
  int saved = saved_network(ssid, password);
  /* No wait: the network layer retries it, one second doubling to thirty, and the loop sees it come up. */
  if (saved == 1) (void)sg_net_join(ssid, password, 0);
  sg_wipe(ssid, sizeof ssid);
  sg_wipe(password, sizeof password);
  return saved;
}

/* A network entered on the form was joined: saved only now, name and password as one value, then the language. */
static bool save_joined(const sg_setup_result *entered) {
  uint8_t blob[SG_WIFI_PAIR_MAX];
  size_t blob_len = sg_wifi_pair_pack(entered->ssid, entered->password, blob, sizeof blob);
  esp_err_t saved = blob_len ? sg_store_set(SG_KEY_WIFI, blob, blob_len) : ESP_FAIL;
  sg_wipe(blob, sizeof blob);
  if (saved != ESP_OK || sg_store_set(SG_KEY_LANG, entered->lang, 2) != ESP_OK) return false;
  /* The earlier firmware's two values go after: the one value above is read first. Per-key erases in our own
   * namespace: never the partition. */
  (void)sg_store_erase(SG_KEY_SSID);
  (void)sg_store_erase(SG_KEY_WIFI_PASS);
  return true;
}

/* Internal memory, said before the network opens and after it closed: both from this task, whose own stack is in both
 * figures, so the two are comparable, and from the second session on they should be within a few hundred bytes. */
static void say_memory(const char *when) {
  ESP_LOGI(TAG, "%s: free internal %u, largest block %u, PSRAM %u bytes", when,
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void end(sg_setup_net_phase phase) {
  xSemaphoreTake(lock, portMAX_DELAY);
  shared.phase = phase;
  sg_wipe(shared.password, sizeof shared.password);
  shared.running = false;
  xSemaphoreGive(lock);
}

static void session(void *arg) {
  char password[SG_SETUP_PASS_LEN + 1] = "";
  sg_setup_result entered;
  uint64_t deadline = sg_uptime_s() + SG_SETUP_WINDOW_S;
  bool failed = false, joined = false, ap_open = false;
  sg_setup_net_phase outcome = SG_SETUP_NET_CLOSED;
  uint32_t no;
  (void)arg;
  xSemaphoreTake(lock, portMAX_DELAY);
  no = shared.session;
  xSemaphoreGive(lock);
  (void)no; /* only the trace names the session */
  say_memory("setup before open");

  while (!joined && !close_asked && sg_uptime_s() < deadline) {
    bool reopen = false;
    /* A new password each time the network opens, also after a network that could not be joined: whoever learned
     * the last one cannot come back with another network. */
    if (!new_password(password)) {
      outcome = SG_SETUP_NET_FAULT;
      xSemaphoreTake(lock, portMAX_DELAY);
      shared.fault_rng = true;
      xSemaphoreGive(lock);
      break;
    }
    sg_net_set_setup(true);
    if (sg_setup_open(session_name, password, failed) != ESP_OK) {
      sg_setup_close();
      sg_net_set_setup(false);
      outcome = SG_SETUP_NET_UNAVAILABLE;
      ESP_LOGW(TAG, "the setup network cannot be opened");
      break;
    }
    ap_open = true;
    /* Closed while the air was scanned: the password is not handed out, the loop says it is closing. */
    if (!close_asked) publish(SG_SETUP_NET_OPEN, password, failed, deadline);
    SETUP_TRACE("trace: session %u open at %llu ms, close already asked %d", (unsigned)no, TRACE_MS(), (int)close_asked);
    while (!reopen && !close_asked && sg_uptime_s() < deadline) {
      if (sg_setup_take(&entered)) {
        /* Let the "saved" page reach the phone before its network goes away. */
        vTaskDelay(pdMS_TO_TICKS(1500));
        sg_setup_close();
        sg_net_set_setup(false);
        ap_open = false;
        if (!begin_trying(failed, deadline)) {
          /* Closed during those 1.5 s: what the form named is neither tried nor saved. */
          sg_wipe(&entered, sizeof entered);
          SETUP_TRACE("trace: session %u: a form was taken, then the close: nothing tried", (unsigned)no);
          break;
        }
        if (sg_net_join(entered.ssid, entered.password, TRY_MS)) {
          if (!save_joined(&entered)) {
            outcome = SG_SETUP_NET_FAULT;
          } else {
            xSemaphoreTake(lock, portMAX_DELAY);
            snprintf(shared.joined, sizeof shared.joined, "%s", entered.ssid);
            snprintf(shared.lang, sizeof shared.lang, "%s", strcmp(entered.lang, "en") == 0 ? "en" : "tr");
            xSemaphoreGive(lock);
            outcome = SG_SETUP_NET_JOINED;
          }
          joined = true;
        } else {
          sg_net_leave();
          failed = true;
          /* Not tried any more: the network opens again, scanning the air first. Said now, so the screen offers
           * Cancel and Reset again and a close is taken (sg_setup_net_close), not refused as if a network were still
           * being tried. A close during that scan is seen before the network is handed out (close_asked, above). */
          publish(SG_SETUP_NET_OPENING, "", failed, deadline);
        }
        sg_wipe(&entered, sizeof entered);
        reopen = true;
      }
      if (!reopen) {
        publish(SG_SETUP_NET_OPEN, password, failed, deadline);
        vTaskDelay(pdMS_TO_TICKS(100));
      }
    }
    SETUP_TRACE("trace: session %u leaves the open network at %llu ms: %s", (unsigned)no, TRACE_MS(),
                reopen ? "a form was taken" : close_asked ? "close asked" : "time is up");
    if (ap_open) {
      sg_setup_close();
      sg_net_set_setup(false);
      ap_open = false;
    }
    if (outcome == SG_SETUP_NET_FAULT) break;
  }
  sg_wipe(password, sizeof password);
  /* The name server's and the web server's tasks end on their own: their stacks are given back by the idle task. */
  vTaskDelay(pdMS_TO_TICKS(200));
  say_memory(joined ? "setup after close (station joined)" : "setup after close");
  ESP_LOGI(TAG, "setup task stack left %u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
  if (outcome != SG_SETUP_NET_JOINED && outcome != SG_SETUP_NET_FAULT) {
    /* Closed, timed out or not opened: the network is closed, and the device goes back to the network it had (if it
     * has one), without waiting for it. The screen is the flow's again once the session ends, just below. */
    xSemaphoreTake(lock, portMAX_DELAY);
    shared.phase = outcome;
    sg_wipe(shared.password, sizeof shared.password);
    xSemaphoreGive(lock);
    if (sg_setup_net_join_saved() < 0) outcome = SG_SETUP_NET_FAULT;
  }
  ESP_LOGI(TAG, "setup session ended (%d)", (int)outcome);
  end(outcome);
  vTaskDelete(NULL);
}

bool sg_setup_net_start(const char *fingerprint) {
  size_t len = strlen(fingerprint);
  if (!lock) lock = xSemaphoreCreateMutex();
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (shared.running) {
    xSemaphoreGive(lock);
    return false;
  }
  /* "SpaceGoat-" and the last four digits of the fingerprint: tells two devices on one desk apart. */
  snprintf(session_name, sizeof session_name, "SpaceGoat-%s", len >= 4 ? fingerprint + len - 4 : "0000");
  {
    uint32_t session_no = shared.session + 1;
    memset(&shared, 0, sizeof shared);
    shared.session = session_no;
  }
  shared.phase = SG_SETUP_NET_OPENING;
  shared.running = true;
  snprintf(shared.name, sizeof shared.name, "%s", session_name);
  close_asked = false;
  xSemaphoreGive(lock);
  /* The httpd and the name server run on tasks of their own; this one opens, waits and joins, on the worker's core
   * (worker.c), away from the loop's. */
  if (xTaskCreatePinnedToCore(session, "sg_setup", 8192, NULL, 2, NULL, 1) != pdPASS) {
    end(SG_SETUP_NET_UNAVAILABLE);
    return false;
  }
  return true;
}

bool sg_setup_net_close(void) {
  bool taken = false;
  if (!lock) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  /* Only while the network is opening or open: once a network is being tried, it is tried to the end (and the loop
   * shows that). Under the lock, against begin_trying. */
  if (shared.running && (shared.phase == SG_SETUP_NET_OPENING || shared.phase == SG_SETUP_NET_OPEN)) {
    close_asked = true;
    taken = true;
  }
  xSemaphoreGive(lock);
  SETUP_TRACE("trace: close asked at %llu ms: %s", TRACE_MS(), taken ? "taken" : "refused, a network is being tried");
  return taken;
}

void sg_setup_net_get(sg_setup_net_state *out) {
  if (!lock) {
    memset(out, 0, sizeof *out);
    return;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  *out = shared;
  xSemaphoreGive(lock);
}
