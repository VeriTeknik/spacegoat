/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "net.h"

#include <string.h>
#include <time.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "sg/core.h"
#include "wifi_pair.h"
#include "wifi_seek.h"

static const char *TAG = "sg_net";
#define GOT_IP BIT0

/* One task calls the driver to join and leave, and is the only one that writes `seek` and `known`. The event loop and
 * the callers only leave it a message. A caller waits for its answer; the event loop never waits: the driver may itself
 * be waiting for room in the event loop's queue while the task is inside the driver. */
typedef enum { ASK_LOOK, ASK_DROPPED, ASK_JOIN, ASK_KNOWN, ASK_LEAVE } ask_kind;
typedef struct {
  ask_kind kind;
  const sg_wifi_list *list; /* the caller's, until it is answered */
  sg_net_mode_t next;
  bool we_left;                   /* DROPPED: the driver's reason is that the device left */
  char ssid[SG_WIFI_SSID_MAX + 1]; /* DROPPED: the network it speaks of; empty when it does not say */
} ask_t;

static EventGroupHandle_t events; /* GOT_IP: exactly while seek.phase is UP */
static QueueHandle_t asks;
static SemaphoreHandle_t one_caller, answered;
static SemaphoreHandle_t look_lock; /* over `elsewhere`; never held while the driver is called */
static volatile sg_net_mode_t mode = SG_NET_IDLE;
static bool sntp_started = false;
static esp_netif_t *station;

static sg_wifi_list known; /* in RAM only while a network is wanted; wiped when the setup network opens */
static sg_wifi_seek seek;
static struct {
  bool on;
  uint64_t since_ms;
  char ssid[SG_WIFI_SSID_MAX + 1];
} elsewhere; /* on a known network that is not the first */

#define SETTLED_MS 60000u

static uint64_t now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

static bool linked(void) {
  wifi_ap_record_t ap;
  return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
}

static bool addressed(void) {
  esp_netif_ip_info_t ip;
  return esp_netif_is_netif_up(station) && esp_netif_get_ip_info(station, &ip) == ESP_OK && ip.ip.addr != 0;
}

static bool fits(const sg_wifi_net *net) {
  size_t ssid_len = strlen(net->ssid), pass_len = strlen(net->password);
  return ssid_len != 0 && ssid_len <= sizeof((wifi_config_t *)0)->sta.ssid && sg_wifi_password_ok(net->password, pass_len);
}

/* The driver is given the network whose turn it is and told to connect. */
static bool connect_turn(void) {
  wifi_config_t wc;
  const sg_wifi_net *net = &known.net[seek.turn.index];
  size_t pass_len;
  esp_err_t err;
  if (seek.turn.index >= known.count || !fits(net)) return false;
  pass_len = strlen(net->password);
  memset(&wc, 0, sizeof wc);
  /* 64 characters fill the driver's field with no terminator: that is how it takes a raw key in hexadecimal. */
  memcpy(wc.sta.ssid, net->ssid, strlen(net->ssid));
  memcpy(wc.sta.password, net->password, pass_len);
  /* An open network is joined only when the person entered no password; a network with a password must be WPA2. */
  wc.sta.threshold.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  /* A driver that refused the new network would still hold the previous one, and connect to it: the caller would
   * then save a network the device never joined. */
  err = esp_wifi_set_mode(WIFI_MODE_STA);
  if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_STA, &wc);
  sg_wipe(&wc, sizeof wc);
  return err == ESP_OK && esp_wifi_connect() == ESP_OK;
}

static void act(sg_seek_act what) {
  if (what == SG_SEEK_CONNECT && !connect_turn()) what = sg_seek_refused(&seek, now_ms());
  /* One that is not taken is given again at a later look, while the network is still there. */
  if (what == SG_SEEK_DISCONNECT) (void)esp_wifi_disconnect();
}

/* What the other tasks read. */
static void show(void) {
  bool up = seek.phase == SG_SEEK_UP;
  if (up) xEventGroupSetBits(events, GOT_IP);
  else xEventGroupClearBits(events, GOT_IP);
  xSemaphoreTake(look_lock, portMAX_DELAY);
  elsewhere.on = up && seek.turn.index > 0 && seek.turn.index < known.count;
  if (elsewhere.on) {
    elsewhere.since_ms = seek.up_since_ms;
    memcpy(elsewhere.ssid, known.net[seek.turn.index].ssid, sizeof elsewhere.ssid);
  }
  xSemaphoreGive(look_lock);
}

static void take_join(const sg_wifi_list *list) {
  known = *list;
  mode = SG_NET_STATION;
  act(sg_seek_begin(&seek, known.count, now_ms(), linked()));
}

/* The network in use, or being tried, keeps its turn under its new place. */
static void take_known(const sg_wifi_list *list) {
  uint8_t i;
  if (seek.phase == SG_SEEK_IDLE) return;
  for (i = 0; i < list->count && strcmp(list->net[i].ssid, known.net[seek.turn.index].ssid) != 0; i++) {}
  known = *list;
  seek.turn.count = known.count;
  seek.turn.index = i < known.count ? i : 0;
  seek.turn.tried = 0;
}

static bool not_this_one(const ask_t *ask) {
  return ask->we_left || (ask->ssid[0] && seek.turn.index < known.count && strcmp(ask->ssid, known.net[seek.turn.index].ssid) != 0);
}

static void station_task(void *arg) {
  (void)arg;
  for (;;) {
    ask_t ask = {.kind = ASK_LOOK};
    uint32_t wait = sg_seek_wait_ms(&seek, now_ms());
    /* One tick more: a look a moment before the end of a phase would only be made again. */
    (void)xQueueReceive(asks, &ask, wait == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(wait) + 1);
    switch (ask.kind) {
      case ASK_LOOK: break;
      case ASK_DROPPED: act(sg_seek_dropped(&seek, now_ms(), not_this_one(&ask))); break;
      case ASK_JOIN: take_join(ask.list); break;
      case ASK_KNOWN: take_known(ask.list); break;
      case ASK_LEAVE:
        act(sg_seek_end(&seek, linked()));
        sg_wipe(&known, sizeof known);
        mode = ask.next;
        break;
    }
    if (seek.phase != SG_SEEK_IDLE) act(sg_seek_look(&seek, now_ms(), linked(), addressed()));
    show();
    if (ask.kind >= ASK_JOIN) xSemaphoreGive(answered);
  }
}

static void put(ask_t ask) {
  xSemaphoreTake(one_caller, portMAX_DELAY);
  xQueueSend(asks, &ask, portMAX_DELAY);
  xSemaphoreTake(answered, portMAX_DELAY);
  xSemaphoreGive(one_caller);
}

/* The setup network is never opened from here. A message that finds no room is not waited for: the next look, at most
 * SG_SEEK_LOOK_MS away, reads the same thing from the driver. */
static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  ask_t ask = {.kind = ASK_LOOK};
  (void)arg;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    const wifi_event_sta_disconnected_t *said = data;
    ask.kind = ASK_DROPPED;
    ask.we_left = said->reason == WIFI_REASON_ASSOC_LEAVE;
    if (said->ssid_len <= SG_WIFI_SSID_MAX) memcpy(ask.ssid, said->ssid, said->ssid_len);
  } else if (base == WIFI_EVENT && id != WIFI_EVENT_STA_CONNECTED) return;
  (void)xQueueSend(asks, &ask, 0);
}

esp_err_t sg_net_init(void) {
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_err_t err;
  events = xEventGroupCreate();
  asks = xQueueCreate(16, sizeof(ask_t));
  one_caller = xSemaphoreCreateMutex();
  look_lock = xSemaphoreCreateMutex();
  answered = xSemaphoreCreateBinary();
  if (!events || !asks || !one_caller || !look_lock || !answered) return ESP_ERR_NO_MEM;
  /* The radio driver and the address handler print the network's name and the device's address at their
   * information level. Stored data is not written to the console, so they are held to warnings. */
  esp_log_level_set("wifi", ESP_LOG_WARN);
  esp_log_level_set("esp_netif_handlers", ESP_LOG_WARN);
  if ((err = esp_netif_init()) != ESP_OK) return err;
  if ((err = esp_event_loop_create_default()) != ESP_OK) return err;
  station = esp_netif_create_default_wifi_sta();
  esp_netif_create_default_wifi_ap();
  /* The driver would otherwise save the network name and password in its own NVS namespace, in plain text and
   * out of reach of our reset. Both switches are needed: no driver NVS at all, and RAM as its storage. */
  cfg.nvs_enable = 0;
  if ((err = esp_wifi_init(&cfg)) != ESP_OK) return err;
  if ((err = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK) return err;
  esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL);
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL);
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_event, NULL, NULL);
  if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return err;
  /* A desk display is mains powered; power save costs latency and missed beacons. */
  esp_wifi_set_ps(WIFI_PS_NONE);
  if ((err = esp_wifi_start()) != ESP_OK) return err;
  return xTaskCreate(station_task, "sg_station", 3584, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

sg_net_mode_t sg_net_mode(void) { return mode; }

bool sg_net_join_known(const sg_wifi_list *list, uint32_t timeout_ms) {
  bool ok;
  if (list->count == 0 || list->count > SG_WIFI_KNOWN_MAX || (list->count == 1 && !fits(&list->net[0]))) return false;
  /* Answered once the network before was let go of: an address it had is not taken for this one's. */
  put((ask_t){.kind = ASK_JOIN, .list = list});
  ok = (xEventGroupWaitBits(events, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & GOT_IP) != 0;
  ESP_LOGI(TAG, "join: %s", ok ? "address received" : "no address in time");
  return ok;
}

bool sg_net_join(const char *ssid, const char *password, uint32_t timeout_ms) {
  sg_wifi_list one;
  bool ok;
  memset(&one, 0, sizeof one);
  ok = sg_wifi_list_put_first(&one, ssid, password) && sg_net_join_known(&one, timeout_ms);
  sg_wipe(&one, sizeof one);
  return ok;
}

void sg_net_set_known(const sg_wifi_list *list) {
  if (list->count > 0 && list->count <= SG_WIFI_KNOWN_MAX) put((ask_t){.kind = ASK_KNOWN, .list = list});
}

bool sg_net_settled_elsewhere(char ssid[SG_WIFI_SSID_MAX + 1]) {
  bool settled;
  xSemaphoreTake(look_lock, portMAX_DELAY);
  settled = elsewhere.on && now_ms() - elsewhere.since_ms >= SETTLED_MS;
  if (settled) memcpy(ssid, elsewhere.ssid, sizeof elsewhere.ssid);
  xSemaphoreGive(look_lock);
  return settled;
}

bool sg_net_connected(void) { return mode == SG_NET_STATION && (xEventGroupGetBits(events) & GOT_IP) != 0; }

void sg_net_leave(void) { put((ask_t){.kind = ASK_LEAVE, .next = SG_NET_IDLE}); }

void sg_net_set_setup(bool open) {
  if (open) {
    put((ask_t){.kind = ASK_LEAVE, .next = SG_NET_SETUP});
  } else if (mode == SG_NET_SETUP) {
    mode = SG_NET_IDLE;
  }
}

bool sg_net_clock_known(void) {
  /* Any date before this firmware could have been built means the clock was never set. */
  return time(NULL) > 1790000000;
}

bool sg_net_sync_clock(uint32_t timeout_ms) {
  if (!sg_net_connected()) return false;
  if (!sntp_started) {
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_SG_NTP_SERVER);
    if (esp_netif_sntp_init(&cfg) != ESP_OK) return false;
    sntp_started = true;
  } else {
    esp_netif_sntp_start();
  }
  if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(timeout_ms)) != ESP_OK) return false;
  return sg_net_clock_known();
}

uint64_t sg_uptime_s(void) { return (uint64_t)(esp_timer_get_time() / 1000000); }
