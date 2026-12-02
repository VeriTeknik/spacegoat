/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * SpaceGoat display device on the M5Stack CoreS3. This file is the board's loop: it gives the core a clock, random
 * bytes, storage and a network, and does what the core says (spec/device.md). It decides nothing about pairing,
 * about when the status is asked for, or about what of it may be shown.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub_client.h"
#include "net.h"
#include "sdkconfig.h"
#include "setup_ap.h"
#include "sg/core.h"
#include "storage.h"
#include "ui.h"

static const char *TAG = "sg";
#define JOIN_TIMEOUT_MS 45000u
#define SAVED_NETWORK_WAIT_S 300u
/* A critical headline shows its items in turn, and its frame flashes for a while when it is new. */
#define ITEM_TURN_MS 4000
#define FLASH_S 10u
#define FLASH_HALF_MS 400

/*
 * A request to the hub, or a clock sync, can hold the loop for longer than a status may stand on the screen. The
 * loop owns the screen except while it waits in one of those; a small task takes the screen then, and only to take
 * a status off it once it is too old.
 */
static SemaphoreHandle_t screen_lock;
static volatile int64_t screen_until_us; /* when what is on the screen is too old to stand; 0: nothing that ages */
static volatile bool screen_blanked;

static void screen_guard(void *arg) {
  (void)arg;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(250));
    if (screen_until_us && esp_timer_get_time() >= screen_until_us && xSemaphoreTake(screen_lock, 0) == pdTRUE) {
      if (screen_until_us && esp_timer_get_time() >= screen_until_us) {
        sg_ui_offline(SG_T_UNREACHABLE);
        screen_until_us = 0;
        screen_blanked = true;
      }
      xSemaphoreGive(screen_lock);
    }
  }
}

/* Around a call that may wait on the network. */
static void screen_release(void) { xSemaphoreGive(screen_lock); }
static void screen_take(void) { xSemaphoreTake(screen_lock, portMAX_DELAY); }

static uint8_t random_byte(void *ctx) {
  uint8_t b;
  (void)ctx;
  esp_fill_random(&b, 1);
  return b;
}

static void halt(sg_text reason) {
  sg_ui_message(SG_T_STARTING, reason);
  sg_ui_tone(SG_TONE_ERROR);
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

/* The device key: loaded, or made once. The radio is on, so the hardware generator has entropy. */
static void load_identity(sg_identity *id) {
  uint8_t seed[33];
  int stored = sg_store_get(SG_KEY_SEED, seed, sizeof seed);
  /* A key is made only when there is none. A key that cannot be read stops the device: making a new one over it
   * would turn a passing storage error into a different device. */
  if (stored != 32 && stored != SG_STORE_ABSENT) halt(SG_T_STORAGE_FAULT);
  if (stored == SG_STORE_ABSENT) {
    uint8_t check[33];
    /* A new key is a new device: what belonged to an earlier pairing goes first, so that a power cut between the
     * steps cannot leave an old device id beside a new key. */
    if (sg_store_erase(SG_KEY_CONFIRMED) != ESP_OK || sg_store_erase(SG_KEY_DEVICE_ID) != ESP_OK ||
        sg_store_erase(SG_KEY_CODE) != ESP_OK) halt(SG_T_STORAGE_FAULT);
    esp_fill_random(seed, 32);
    if (sg_store_set(SG_KEY_SEED, seed, 32) != ESP_OK || sg_store_get(SG_KEY_SEED, check, sizeof check) != 32 ||
        memcmp(seed, check, 32) != 0) {
      sg_wipe(seed, sizeof seed);
      sg_wipe(check, sizeof check);
      halt(SG_T_STORAGE_FAULT);
    }
    sg_wipe(check, sizeof check);
    ESP_LOGI(TAG, "a new device key was made");
  }
  sg_identity_from_seed(id, seed);
  sg_wipe(seed, sizeof seed);
}

static bool join_saved_network(void) {
  char ssid[33], password[65];
  bool joined = false;
  if (sg_store_get(SG_KEY_SSID, ssid, sizeof ssid) > 0) {
    int pass_len = sg_store_get(SG_KEY_WIFI_PASS, password, sizeof password);
    /* A password that cannot be read is not an empty password: the network is not tried as an open one. A name
     * without a password was never saved (the two are written together), so absent is a fault as well. */
    if (pass_len < 0) halt(SG_T_STORAGE_FAULT);
    joined = sg_net_join(ssid, password, JOIN_TIMEOUT_MS);
  }
#if defined(CONFIG_SG_DEV_WIFI_SSID)
  else if (CONFIG_SG_DEV_WIFI_SSID[0]) {
    joined = sg_net_join(CONFIG_SG_DEV_WIFI_SSID, CONFIG_SG_DEV_WIFI_PASSWORD, JOIN_TIMEOUT_MS);
  }
#endif
  sg_wipe(password, sizeof password);
  return joined;
}

static bool have_saved_network(void) {
  char ssid[33];
  int len = sg_store_get(SG_KEY_SSID, ssid, sizeof ssid);
  if (len == SG_STORE_FAULT) halt(SG_T_STORAGE_FAULT);
  if (len > 0) return true;
#if defined(CONFIG_SG_DEV_WIFI_SSID)
  if (CONFIG_SG_DEV_WIFI_SSID[0]) return true;
#endif
  return false;
}

/* The setup network's password: a new one each time setup opens, from the pairing code alphabet, never stored.
 * A photo of an earlier setup screen opens nothing later. */
static bool setup_password(char out[SG_SETUP_PASS_LEN + 1]) {
  char a[SG_CODE_LEN + 1], b[SG_CODE_LEN + 1];
  if (sg_pairing_code(random_byte, NULL, a) != 0 || sg_pairing_code(random_byte, NULL, b) != 0) return false;
  memcpy(out, a, SG_CODE_LEN);
  memcpy(out + SG_CODE_LEN, b, SG_SETUP_PASS_LEN - SG_CODE_LEN);
  out[SG_SETUP_PASS_LEN] = 0;
  sg_wipe(a, sizeof a);
  sg_wipe(b, sizeof b);
  return true;
}

static void reset_device(void) {
  /* "Erased" is said only when it was: a failed erase stops here, with the old data still in place. */
  if (sg_store_wipe() != ESP_OK) halt(SG_T_STORAGE_FAULT);
  esp_restart();
}

/*
 * The setup network, until a network was joined and saved or 15 minutes passed. While it is open the device is
 * joined to nothing, so nothing reaches the hub service. Returns true when a network was joined.
 */
static bool run_setup(const char *fingerprint, sg_lang *lang) {
  char name[32], password[SG_SETUP_PASS_LEN + 1];
  uint64_t deadline = sg_uptime_s() + SG_SETUP_WINDOW_S;
  bool failed = false, joined = false;

  if (!setup_password(password)) halt(SG_T_RNG_FAULT);
  /* "SpaceGoat-" and the last four digits of the fingerprint: tells two devices on one desk apart. */
  snprintf(name, sizeof name, "SpaceGoat-%s", fingerprint + SG_FINGERPRINT_LEN - 4);

  while (!joined && sg_uptime_s() < deadline) {
    bool confirming = false, reopen = false;
    sg_net_set_setup(true);
    if (sg_setup_open(name, password, failed) != ESP_OK) {
      sg_setup_close();
      sg_net_set_setup(false);
      sg_wipe(password, sizeof password);
      /* Without its setup network a device with no saved network can do nothing: it says so and stops, instead
       * of retrying behind a "joining" screen. A device that has a network (setup was asked for with the hold)
       * says so and goes back to it. */
      if (!have_saved_network()) halt(SG_T_RADIO_FAULT);
      sg_ui_message(SG_T_STARTING, SG_T_RADIO_FAULT);
      sg_ui_tone(SG_TONE_ERROR);
      vTaskDelay(pdMS_TO_TICKS(4000));
      return false;
    }
    sg_ui_setup(name, password, failed);
    while (!reopen && sg_uptime_s() < deadline) {
      sg_setup_result entered;
      sg_touch touch = sg_ui_poll();
      if (confirming) {
        /* "Erase" is the secondary button, on the other side of the screen from the button that led here. */
        if (touch == SG_TOUCH_SECONDARY) reset_device();
        if (touch == SG_TOUCH_PRIMARY) { confirming = false; sg_ui_setup(name, password, failed); }
      } else if (touch == SG_TOUCH_PRIMARY) {
        confirming = true;
        sg_ui_confirm_reset();
      }
      if (sg_setup_take(&entered)) {
        /* Let the "saved" page reach the phone before its network goes away. */
        vTaskDelay(pdMS_TO_TICKS(1500));
        sg_setup_close();
        sg_net_set_setup(false);
        sg_ui_message(SG_T_SETUP_TRYING, SG_T_COUNT);
        if (sg_net_join(entered.ssid, entered.password, 30000)) {
          /* Saved only now: a network that could not be joined leaves nothing behind. */
          if (sg_store_set(SG_KEY_SSID, entered.ssid, strlen(entered.ssid)) != ESP_OK ||
              sg_store_set(SG_KEY_WIFI_PASS, entered.password, strlen(entered.password)) != ESP_OK ||
              sg_store_set(SG_KEY_LANG, entered.lang, 2) != ESP_OK) {
            /* Half a network (a new name with an old password) is worse than none. */
            sg_store_erase(SG_KEY_SSID);
            sg_store_erase(SG_KEY_WIFI_PASS);
            sg_wipe(&entered, sizeof entered);
            halt(SG_T_STORAGE_FAULT);
          }
          *lang = strcmp(entered.lang, "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
          sg_ui_set_lang(*lang);
          joined = true;
        } else {
          sg_net_leave();
          failed = true;
        }
        sg_wipe(&entered, sizeof entered);
        reopen = true;
      }
      vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!reopen) {
      sg_setup_close();
      sg_net_set_setup(false);
    }
  }
  sg_wipe(password, sizeof password);
  return joined;
}

/* Why the status cannot be shown. */
static sg_text offline_text(sg_status_view view) {
  if (!sg_net_connected()) return SG_T_NO_NETWORK;
  switch (view) {
    case SG_SVIEW_NO_CLOCK: return SG_T_NO_CLOCK;
    case SG_SVIEW_NOT_OPEN: return SG_T_NOT_OPEN;
    case SG_SVIEW_BUSY: return SG_T_BUSY;
    case SG_SVIEW_TLS: return SG_T_TLS;
    case SG_SVIEW_UNEXPECTED: return SG_T_UNEXPECTED;
    default: return SG_T_UNREACHABLE;
  }
}

static sg_text status_text(sg_enroll_view view) {
  switch (view) {
    case SG_VIEW_NO_CLOCK: return SG_T_NO_CLOCK;
    case SG_VIEW_NOT_OPEN: return SG_T_NOT_OPEN;
    case SG_VIEW_BUSY: return SG_T_BUSY;
    case SG_VIEW_UNREACHABLE: return SG_T_UNREACHABLE;
    case SG_VIEW_TLS: return SG_T_TLS;
    case SG_VIEW_REFUSED: return SG_T_REFUSED;
    case SG_VIEW_UNEXPECTED: return SG_T_UNEXPECTED;
    case SG_VIEW_STARTING: return SG_T_PAIR_WAITING;
    default: return SG_T_COUNT;
  }
}

void app_main(void) {
  static char body_buf[SG_HUB_BODY_BUF], status_buf[SG_HUB_STATUS_BUF];
  static sg_status status;
  sg_identity id;
  sg_enroll enroll;
  /* Status mode: whether `status` belongs to the stored device id, and what its screen last showed. */
  bool status_ready = false, asking_reset = false;
  int status_shown = -1, status_reason = -1;
  char shown_company[sizeof status.body.company] = "";
  uint64_t flash_until = 0;
  char code[SG_CODE_LEN + 2], device_id[38], fingerprint[SG_FINGERPRINT_LEN + 1], lang_text[4];
  sg_lang lang = SG_LANG_TR;
  bool dev_mode, storage_ok;
  uint64_t clock_retry_at = 0;
  uint32_t clock_backoff_s = 0;
  /* What the screen last showed, so that it is redrawn only when something on it changes. */
  int shown_view = -1, shown_status = -1;
  int32_t shown_remaining = -2;
  char shown_code[SG_CODE_LEN + 1] = "";

  storage_ok = sg_store_init() == ESP_OK;
  if (storage_ok && sg_store_get(SG_KEY_LANG, lang_text, sizeof lang_text) > 0 && strcmp(lang_text, "en") == 0) lang = SG_LANG_EN;
  dev_mode = !sg_store_is_secure();
#if defined(CONFIG_SG_DEV_EXTRA_CA) || defined(CONFIG_SG_DEV_WIFI_SSID)
  dev_mode = true;
#endif
  sg_ui_init(dev_mode, lang);
  if (dev_mode) ESP_LOGW(TAG, "development mode: stored secrets are not encrypted");
  if (!storage_ok) halt(SG_T_STORAGE_FAULT);
  sg_ui_message(SG_T_STARTING, SG_T_COUNT);

  screen_lock = xSemaphoreCreateMutex();
  if (!screen_lock || xSemaphoreTake(screen_lock, portMAX_DELAY) != pdTRUE ||
      xTaskCreate(screen_guard, "sg_screen", 6144, NULL, 5, NULL) != pdPASS) halt(SG_T_RADIO_FAULT);

  if (sg_net_init() != ESP_OK) halt(SG_T_RADIO_FAULT);
  load_identity(&id);
  sg_fingerprint(id.public_key, fingerprint);

  /* Absent is normal; unreadable is not, and is never taken for "not paired": the device would ask to be paired
   * again under a key that already is. */
  if (sg_store_get(SG_KEY_CODE, code, sizeof code) == SG_STORE_FAULT) halt(SG_T_STORAGE_FAULT);
  if (sg_store_get(SG_KEY_DEVICE_ID, device_id, sizeof device_id) == SG_STORE_FAULT) halt(SG_T_STORAGE_FAULT);
  sg_enroll_init(&enroll, code, device_id);
  sg_wipe(code, sizeof code);

  /* The setup network opens by itself only here: no saved network, or the saved one is not found at start. */
  sg_ui_message(SG_T_JOINING, SG_T_COUNT);
  while (!(have_saved_network() && join_saved_network())) {
    /* A saved network that does not answer yet (a router that starts slower than this device after a power cut)
     * is waited for, five minutes, before the setup network is offered in its place. A person at the device can
     * ask for setup at once with the 5-second hold. */
    if (have_saved_network()) {
      uint64_t until = sg_uptime_s() + SAVED_NETWORK_WAIT_S;
      bool asked = false;
      while (!sg_net_connected() && !asked && sg_uptime_s() < until) {
        asked = sg_ui_poll() == SG_TOUCH_HOLD;
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      if (sg_net_connected()) break;
    }
    if (run_setup(fingerprint, &lang)) break;
    sg_ui_message(SG_T_JOINING, SG_T_COUNT);
  }

  for (;;) {
    uint64_t now = sg_uptime_s();
    sg_enroll_action action;
    sg_touch touch = sg_ui_poll();
    if (touch == SG_TOUCH_HOLD) {
      /* A person at the device asked for the setup screen (5 seconds on the glass). */
      if (!run_setup(fingerprint, &lang)) join_saved_network();
      shown_view = -1;
      status_shown = -1;
      asking_reset = false;
      continue;
    }

    if (enroll.device_id[0]) {
      /* Paired: read the company's status. A network that drops is the core's to judge (it keeps what it has
       * for a minute), so there is no "no network" screen in front of it. */
      if (!status_ready) {
        char confirmed_id[38];
        int stored = sg_store_get(SG_KEY_CONFIRMED, confirmed_id, sizeof confirmed_id);
        /* Unreadable is not "not confirmed" and not "confirmed": the device stops instead of guessing. */
        if (stored == SG_STORE_FAULT) halt(SG_T_STORAGE_FAULT);
        /* The confirmation holds the device id it was given for: a new pairing is asked about again. */
        sg_status_init(&status, stored == 36 && strcmp(confirmed_id, enroll.device_id) == 0);
        status_ready = true;
        status_shown = -1;
        asking_reset = false;
      }
      /* What is on the screen ages even while the loop waits below. */
      screen_until_us = (status_shown == SG_SVIEW_STATUS || status_shown == SG_SVIEW_CONFIRM) && !asking_reset
                            ? (int64_t)sg_status_shown_until(&status) * 1000000 : 0;
      switch (sg_status_next(&status, now, sg_net_clock_known())) {
        case SG_STATUS_NEED_CLOCK:
          if (now >= clock_retry_at) {
            bool synced;
            screen_release();
            synced = sg_net_sync_clock(15000);
            screen_take();
            if (synced) {
              sg_status_clock_synced(&status);
              clock_backoff_s = 0;
            } else {
              clock_backoff_s = clock_backoff_s ? (clock_backoff_s * 2 > 300 ? 300 : clock_backoff_s * 2) : 15;
              clock_retry_at = sg_uptime_s() + clock_backoff_s;
            }
          }
          break;
        case SG_STATUS_POLL: {
          sg_status_reply reply;
          unsigned events;
          screen_release();
          sg_hub_status(&id, enroll.device_id, &reply, status_buf);
          screen_take();
          events = sg_status_on_reply(&status, &reply, sg_uptime_s(), esp_random());
          sg_wipe(status_buf, sizeof status_buf);
          if (events & SG_EV_ALERT_CRITICAL) {
            sg_ui_tone(SG_TONE_CRITICAL);
            flash_until = sg_uptime_s() + FLASH_S;
          }
          if (events & SG_EV_ALERT_RECOVERED) sg_ui_tone(SG_TONE_RECOVERED);
          break;
        }
        case SG_STATUS_WAIT:
          break;
      }
      if (sg_status_reminder_due(&status, sg_uptime_s())) sg_ui_tone(SG_TONE_REMINDER);
      if (screen_blanked) {
        /* The guard took an old status off the screen while the loop waited: draw whatever is true now. */
        screen_blanked = false;
        status_shown = -1;
      }
      /* The name asked about is kept only while it is asked about. */
      if (status.view != SG_SVIEW_CONFIRM) sg_wipe(shown_company, sizeof shown_company);

      if (asking_reset) {
        /* "Not my company" led here. "Erase" is the secondary button, "cancel" the primary. */
        if (touch == SG_TOUCH_SECONDARY) reset_device();
        if (touch == SG_TOUCH_PRIMARY) { asking_reset = false; status_shown = -1; }
      } else {
        switch (status.view) {
          case SG_SVIEW_CONFIRM:
            if (!status.have) {
              if (status_shown != -2) sg_ui_offline(SG_T_UNREACHABLE);
              status_shown = -2;
              status_reason = SG_T_UNREACHABLE;
              break;
            }
            if (status_shown != SG_SVIEW_CONFIRM || strcmp(shown_company, status.body.company) != 0) {
              sg_ui_company_confirm(status.body.company, fingerprint);
              memcpy(shown_company, status.body.company, sizeof shown_company);
              status_shown = SG_SVIEW_CONFIRM;
            } else if (touch == SG_TOUCH_SECONDARY) {
              /* "Correct". Stored first: a confirmation that could not be kept is not acted on. */
              if (sg_store_set(SG_KEY_CONFIRMED, enroll.device_id, 36) != ESP_OK) halt(SG_T_STORAGE_FAULT);
              sg_status_confirm(&status);
              sg_wipe(shown_company, sizeof shown_company);
            } else if (touch == SG_TOUCH_PRIMARY) {
              /* "Not my company": the reset confirmation, whose cancel is under the same finger. */
              asking_reset = true;
              sg_ui_confirm_reset();
            }
            break;
          case SG_SVIEW_STATUS: {
            int64_t ms;
            /* Never a status screen over data that is gone, whatever the view says: the screen says so instead. */
            if (!status.have) {
              if (status_shown != -2) sg_ui_offline(SG_T_UNREACHABLE);
              status_shown = -2;
              status_reason = SG_T_UNREACHABLE;
              break;
            }
            ms = esp_timer_get_time() / 1000;
            bool flash = sg_uptime_s() < flash_until && (ms / FLASH_HALF_MS) % 2 == 0;
            sg_ui_status(&status.body, (unsigned)(ms / ITEM_TURN_MS), (uint64_t)time(NULL), flash);
            status_shown = SG_SVIEW_STATUS;
            /* A touch silences the reminders of this outage; nothing is sent anywhere. */
            if (touch == SG_TOUCH_TAP) sg_status_mute(&status);
            break;
          }
          case SG_SVIEW_REFUSED:
            if (status_shown != SG_SVIEW_REFUSED) {
              sg_ui_refused();
              status_shown = SG_SVIEW_REFUSED;
            } else if (touch == SG_TOUCH_PRIMARY) {
              /* Pair again, by the person's hand: the key stays, the pairing goes. The confirmation goes first,
               * so that a power cut in between leaves a pairing that is asked about again, never one that is
               * taken as confirmed. */
              if (sg_store_erase(SG_KEY_CONFIRMED) != ESP_OK || sg_store_erase(SG_KEY_DEVICE_ID) != ESP_OK) halt(SG_T_STORAGE_FAULT);
              sg_enroll_init(&enroll, NULL, NULL);
              sg_wipe(&status, sizeof status);
              status_ready = false;
              shown_view = -1;
            }
            break;
          case SG_SVIEW_UPDATE_NEEDED:
            if (status_shown != SG_SVIEW_UPDATE_NEEDED) {
              sg_ui_message(SG_T_UPDATE_TITLE, SG_T_UPDATE_BODY);
              status_shown = SG_SVIEW_UPDATE_NEEDED;
            }
            break;
          case SG_SVIEW_CONNECTING:
            if (status_shown != SG_SVIEW_CONNECTING) {
              sg_ui_message(SG_T_PAIRED_TITLE, SG_T_READING);
              status_shown = SG_SVIEW_CONNECTING;
            }
            break;
          default: {
            /* Every other view is "the hub cannot be read", with its reason. */
            sg_text reason = offline_text(status.view);
            if (status_shown != -2 || status_reason != (int)reason) {
              sg_ui_offline(reason);
              status_shown = -2;
              status_reason = (int)reason;
            }
            break;
          }
        }
      }
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }

    if (!sg_net_connected()) {
      if (shown_view != -3) {
        sg_ui_message(SG_T_NO_NETWORK, SG_T_NO_NETWORK_HINT);
        shown_view = -3;
      }
      vTaskDelay(pdMS_TO_TICKS(200));
      continue;
    }

    action = sg_enroll_next(&enroll, now, sg_net_clock_known());
    switch (action) {
      case SG_ENROLL_NEED_CODE: {
        char fresh[SG_CODE_LEN + 1];
        if (sg_pairing_code(random_byte, NULL, fresh) != 0) halt(SG_T_RNG_FAULT);
        if (sg_store_set(SG_KEY_CODE, fresh, SG_CODE_LEN) != ESP_OK) halt(SG_T_STORAGE_FAULT);
        sg_enroll_set_code(&enroll, fresh);
        sg_wipe(fresh, sizeof fresh);
        sg_ui_tone(SG_TONE_READY);
        break;
      }
      case SG_ENROLL_NEED_CLOCK:
        /* The core does not pace this: 15 seconds, doubling to 5 minutes, while the time service is silent. */
        if (now >= clock_retry_at) {
          if (sg_net_sync_clock(15000)) {
            sg_enroll_clock_synced(&enroll);
            clock_backoff_s = 0;
          } else {
            clock_backoff_s = clock_backoff_s ? (clock_backoff_s * 2 > 300 ? 300 : clock_backoff_s * 2) : 15;
            clock_retry_at = sg_uptime_s() + clock_backoff_s;
            enroll.view = SG_VIEW_NO_CLOCK;
          }
        }
        break;
      case SG_ENROLL_POLL: {
        sg_enroll_reply reply;
        sg_hub_enroll(&id, enroll.code, &reply, body_buf);
        switch (sg_enroll_on_reply(&enroll, &reply, sg_uptime_s(), esp_random())) {
          case SG_ENROLL_PAIRED:
            if (sg_store_set(SG_KEY_DEVICE_ID, enroll.device_id, 36) != ESP_OK) halt(SG_T_STORAGE_FAULT);
            sg_store_erase(SG_KEY_CODE);
            sg_ui_tone(SG_TONE_PAIRED);
            break;
          case SG_ENROLL_NEW_CODE:
            sg_store_erase(SG_KEY_CODE);
            break;
          case SG_ENROLL_KEEP:
            break;
        }
        sg_wipe(body_buf, sizeof body_buf);
        break;
      }
      case SG_ENROLL_WAIT:
      case SG_ENROLL_DONE:
        break;
    }

    if (enroll.view != SG_VIEW_PAIRED) {
      sg_text status_line = status_text(enroll.view);
      int32_t remaining = -1;
      if (enroll.view == SG_VIEW_PAIRING && enroll.expires_unix && sg_net_clock_known()) {
        int64_t left = (int64_t)enroll.expires_unix - (int64_t)time(NULL);
        remaining = left > 0 ? (int32_t)left : 0;
      }
      if (shown_view != (int)enroll.view || shown_status != (int)status_line || shown_remaining != remaining ||
          strcmp(shown_code, enroll.code) != 0) {
        sg_ui_pairing(enroll.code, fingerprint, remaining, status_line);
        shown_view = (int)enroll.view;
        shown_status = (int)status_line;
        shown_remaining = remaining;
        memcpy(shown_code, enroll.code, sizeof shown_code);
      }
    }
    vTaskDelay(pdMS_TO_TICKS(100));
  }
}
