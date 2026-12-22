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
#include "freertos/semphr.h"
#include "sdkconfig.h"
#include "sg/core.h"
#include "wifi_pair.h"

static const char *TAG = "sg_net";
#define GOT_IP BIT0

static EventGroupHandle_t events;
static sg_net_mode_t mode = SG_NET_IDLE;
static volatile bool want_station = false;
static bool sntp_started = false;
static esp_timer_handle_t reconnect_timer;
static SemaphoreHandle_t lock; /* known, turn, up_since_us, associated_since_us; held while a network is set and connected to */
static sg_wifi_list known;     /* in RAM only while the device is on the network; wiped when the setup network opens */
static sg_wifi_turn turn;
static int64_t up_since_us = 0;             /* 0: no address */
static int64_t associated_since_us = 0;     /* joined to an access point, with or without an address; 0: not */

/* A network that lets the device in and gives no address must not keep it from the others. */
#define NO_ADDRESS_MS 20000u
#define SETTLED_US (60ll * 1000000ll)

/* Under the lock. The driver is given the network whose turn it is and told to connect. */
static bool connect_turn(void) {
  wifi_config_t wc;
  const sg_wifi_net *net = &known.net[turn.index];
  size_t ssid_len = strlen(net->ssid), pass_len = strlen(net->password);
  esp_err_t err;
  /* 64 characters fill the driver's field with no terminator: that is how it takes a raw key in hexadecimal. */
  if (turn.index >= known.count || ssid_len == 0 || ssid_len > sizeof wc.sta.ssid || pass_len > sizeof wc.sta.password ||
      !sg_wifi_password_ok(net->password, pass_len)) return false;
  memset(&wc, 0, sizeof wc);
  memcpy(wc.sta.ssid, net->ssid, ssid_len);
  memcpy(wc.sta.password, net->password, pass_len);
  /* An open network is joined only when the person entered no password; a network with a password must be WPA2. */
  wc.sta.threshold.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  /* A driver that refused the new network would still hold the previous one, and connect to it: the caller would
   * then save a network the device never joined. */
  err = esp_wifi_set_config(WIFI_IF_STA, &wc);
  sg_wipe(&wc, sizeof wc);
  return err == ESP_OK && esp_wifi_connect() == ESP_OK;
}

/* Under the lock. The current network ended or could not be joined: the next one is tried after a pause. Not at once
 * and not at a fixed pace: a wrong or changed password must not hammer the access point. */
static void next_turn(void) {
  uint32_t pause_ms = sg_wifi_turn_lost(&turn, up_since_us != 0);
  up_since_us = 0;
  esp_timer_stop(reconnect_timer);
  esp_timer_start_once(reconnect_timer, (uint64_t)pause_ms * 1000);
}

static void reconnect(void *arg) {
  (void)arg;
  xSemaphoreTake(lock, portMAX_DELAY);
  if (want_station && !(xEventGroupGetBits(events) & GOT_IP)) {
    if (associated_since_us) {
      /* No address in time: the disconnect event that follows moves on to the next network. A timer that was already
       * on its way when the access point let the device in ends nothing. */
      if (esp_timer_get_time() - associated_since_us >= (int64_t)NO_ADDRESS_MS * 1000) esp_wifi_disconnect();
    } else if (!connect_turn()) {
      /* No event follows a connect that was not started. */
      next_turn();
    }
  }
  xSemaphoreGive(lock);
}

/* Under the lock. */
static void turn_is(const wifi_event_sta_connected_t *joined) {
  uint8_t i;
  for (i = 0; i < known.count; i++) {
    size_t len = strlen(known.net[i].ssid);
    if (len == joined->ssid_len && memcmp(known.net[i].ssid, joined->ssid, len) == 0) turn.index = i;
  }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  (void)arg;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(events, GOT_IP);
    /* The network went away or could not be joined: the known ones are tried in turn. The setup network is never
     * opened from here. */
    xSemaphoreTake(lock, portMAX_DELAY);
    associated_since_us = 0;
    if (want_station) next_turn();
    xSemaphoreGive(lock);
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
    xSemaphoreTake(lock, portMAX_DELAY);
    associated_since_us = esp_timer_get_time();
    esp_timer_stop(reconnect_timer);
    /* The network the driver says it joined is the current one, whatever a late event made of the turn. */
    turn_is(data);
    if (want_station && known.count > 1) {
      esp_timer_start_once(reconnect_timer, (uint64_t)NO_ADDRESS_MS * 1000);
    }
    xSemaphoreGive(lock);
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    xSemaphoreTake(lock, portMAX_DELAY);
    esp_timer_stop(reconnect_timer);
    if (up_since_us == 0) up_since_us = esp_timer_get_time();
    xEventGroupSetBits(events, GOT_IP);
    xSemaphoreGive(lock);
  }
}

esp_err_t sg_net_init(void) {
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_err_t err;
  const esp_timer_create_args_t timer = {.callback = reconnect, .name = "sg_reconnect"};
  events = xEventGroupCreate();
  lock = xSemaphoreCreateMutex();
  if (!events || !lock) return ESP_ERR_NO_MEM;
  if ((err = esp_timer_create(&timer, &reconnect_timer)) != ESP_OK) return err;
  /* The radio driver and the address handler print the network's name and the device's address at their
   * information level. Stored data is not written to the console, so they are held to warnings. */
  esp_log_level_set("wifi", ESP_LOG_WARN);
  esp_log_level_set("esp_netif_handlers", ESP_LOG_WARN);
  if ((err = esp_netif_init()) != ESP_OK) return err;
  if ((err = esp_event_loop_create_default()) != ESP_OK) return err;
  esp_netif_create_default_wifi_sta();
  esp_netif_create_default_wifi_ap();
  /* The driver would otherwise save the network name and password in its own NVS namespace, in plain text and
   * out of reach of our reset. Both switches are needed: no driver NVS at all, and RAM as its storage. */
  cfg.nvs_enable = 0;
  if ((err = esp_wifi_init(&cfg)) != ESP_OK) return err;
  if ((err = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK) return err;
  esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL);
  esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL);
  if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) return err;
  /* A desk display is mains powered; power save costs latency and missed beacons. */
  esp_wifi_set_ps(WIFI_PS_NONE);
  return esp_wifi_start();
}

sg_net_mode_t sg_net_mode(void) { return mode; }

bool sg_net_join_known(const sg_wifi_list *list, uint32_t timeout_ms) {
  bool ok, started = false;
  if (list->count == 0 || list->count > SG_WIFI_KNOWN_MAX || esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  /* A retry left over from an earlier network must not fire into this attempt. */
  esp_timer_stop(reconnect_timer);
  xEventGroupClearBits(events, GOT_IP);
  up_since_us = associated_since_us = 0;
  known = *list;
  sg_wifi_turn_start(&turn, list->count);
  want_station = true;
  mode = SG_NET_STATION;
  started = connect_turn();
  if (!started && known.count > 1) {
    /* No event follows a connect that was not started: the others are tried from here. */
    next_turn();
    started = true;
  }
  if (!started) {
    want_station = false;
    mode = SG_NET_IDLE;
    sg_wipe(&known, sizeof known);
  }
  xSemaphoreGive(lock);
  if (!started) return false;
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
  xSemaphoreTake(lock, portMAX_DELAY);
  if (want_station && list->count > 0 && list->count <= SG_WIFI_KNOWN_MAX) {
    known = *list;
    turn.count = list->count;
    turn.index = 0;
    turn.tried = 0;
  }
  xSemaphoreGive(lock);
}

bool sg_net_settled_elsewhere(char ssid[SG_WIFI_SSID_MAX + 1]) {
  bool settled;
  xSemaphoreTake(lock, portMAX_DELAY);
  settled = want_station && turn.index > 0 && turn.index < known.count && up_since_us != 0 &&
            esp_timer_get_time() - up_since_us >= SETTLED_US;
  if (settled) memcpy(ssid, known.net[turn.index].ssid, SG_WIFI_SSID_MAX + 1);
  xSemaphoreGive(lock);
  return settled;
}

bool sg_net_connected(void) { return mode == SG_NET_STATION && (xEventGroupGetBits(events) & GOT_IP) != 0; }

static void drop_station(sg_net_mode_t next) {
  xSemaphoreTake(lock, portMAX_DELAY);
  want_station = false;
  esp_timer_stop(reconnect_timer);
  esp_wifi_disconnect();
  xEventGroupClearBits(events, GOT_IP);
  up_since_us = associated_since_us = 0;
  sg_wipe(&known, sizeof known);
  mode = next;
  xSemaphoreGive(lock);
}

void sg_net_leave(void) { drop_station(SG_NET_IDLE); }

void sg_net_set_setup(bool open) {
  if (open) {
    drop_station(SG_NET_SETUP);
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
