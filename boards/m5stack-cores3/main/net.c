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
#include "sdkconfig.h"
#include "wifi_pair.h"

static const char *TAG = "sg_net";
#define GOT_IP BIT0

static EventGroupHandle_t events;
static sg_net_mode_t mode = SG_NET_IDLE;
static volatile bool want_station = false;
static bool sntp_started = false;
static esp_timer_handle_t reconnect_timer;
static uint32_t reconnect_delay_ms = 0;

static void reconnect(void *arg) {
  (void)arg;
  if (want_station) esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
  (void)arg;
  (void)data;
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    xEventGroupClearBits(events, GOT_IP);
    /* The saved network went away: keep trying it. The setup network is never opened from here. */
    /* Not at once and not at a fixed pace: a wrong or changed password must not hammer the access point.
     * One second, doubling to thirty; an address resets it. */
    if (want_station && reconnect_timer) {
      reconnect_delay_ms = reconnect_delay_ms ? (reconnect_delay_ms * 2 > 30000 ? 30000 : reconnect_delay_ms * 2) : 1000;
      esp_timer_stop(reconnect_timer);
      esp_timer_start_once(reconnect_timer, (uint64_t)reconnect_delay_ms * 1000);
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    reconnect_delay_ms = 0;
    xEventGroupSetBits(events, GOT_IP);
  }
}

esp_err_t sg_net_init(void) {
  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  esp_err_t err;
  const esp_timer_create_args_t timer = {.callback = reconnect, .name = "sg_reconnect"};
  events = xEventGroupCreate();
  if (!events) return ESP_ERR_NO_MEM;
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

bool sg_net_join(const char *ssid, const char *password, uint32_t timeout_ms) {
  wifi_config_t wc;
  size_t ssid_len = strlen(ssid), pass_len = strlen(password);
  bool ok;
  /* 64 characters fill the driver's field with no terminator: that is how it takes a raw key in hexadecimal. */
  if (ssid_len == 0 || ssid_len > sizeof wc.sta.ssid || pass_len > sizeof wc.sta.password ||
      !sg_wifi_password_ok(password, pass_len)) return false;
  memset(&wc, 0, sizeof wc);
  memcpy(wc.sta.ssid, ssid, ssid_len);
  memcpy(wc.sta.password, password, pass_len);
  /* An open network is joined only when the person entered no password; a network with a password must be WPA2. */
  wc.sta.threshold.authmode = pass_len ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  /* A driver that refused the new network would still hold the previous one, and connect to it: the caller would
   * then save a network the device never joined. */
  if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK) {
    memset(&wc, 0, sizeof wc);
    return false;
  }
  memset(&wc, 0, sizeof wc);
  xEventGroupClearBits(events, GOT_IP);
  /* A retry left over from an earlier network must not fire into this attempt. */
  esp_timer_stop(reconnect_timer);
  reconnect_delay_ms = 0;
  want_station = true;
  mode = SG_NET_STATION;
  if (esp_wifi_connect() != ESP_OK) {
    /* No event follows a connect that was not started, so nothing would retry it. */
    want_station = false;
    mode = SG_NET_IDLE;
    return false;
  }
  ok = (xEventGroupWaitBits(events, GOT_IP, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & GOT_IP) != 0;
  ESP_LOGI(TAG, "join: %s", ok ? "address received" : "no address in time");
  return ok;
}

bool sg_net_connected(void) { return mode == SG_NET_STATION && (xEventGroupGetBits(events) & GOT_IP) != 0; }

void sg_net_leave(void) {
  want_station = false;
  esp_timer_stop(reconnect_timer);
  esp_wifi_disconnect();
  xEventGroupClearBits(events, GOT_IP);
  mode = SG_NET_IDLE;
}

void sg_net_set_setup(bool open) {
  if (open) {
    want_station = false;
    esp_timer_stop(reconnect_timer);
    esp_wifi_disconnect();
    xEventGroupClearBits(events, GOT_IP);
    mode = SG_NET_SETUP;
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
