/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * SpaceGoat display device on the M5Stack CoreS3. This file is the board's loop: it gives the core a clock, random
 * bytes, storage and a network, does the jobs the core's screen flow hands it and draws the screen the flow names
 * (spec/device.md, "Screen flow"). It decides nothing about pairing, about when the status is asked for, about
 * what of it may be shown, or about what a button means. What is this board's own is the setup network, which the
 * 5-second hold opens.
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
#include "known_networks.h"
#include "net.h"
#include "sdkconfig.h"
#include "setup_ap.h"
#include "screen_light.h"
#include "sg/core.h"
#include "storage.h"
#include "ui.h"

static const char *TAG = "sg";
#define JOIN_TIMEOUT_MS 45000u
#define SAVED_NETWORK_WAIT_S 300u

/* The screen flow, at file scope so that the board's own sounds (a stop, a setup network that cannot open) pass the
 * same sound gate as the flow's. Before sg_flow_init it holds no settings: the defaults, sound on (spec/device.md 7.8). */
static sg_flow flow;

/* When the screen is dark (spec/device.md 8.5, screen_light.h). Read and changed by the loop only. */
static sg_light light;

static uint64_t mono_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

/* A sound the board makes by itself, not one the flow hands out: under the same gate and loudness (7.8). */
static void board_tone(sg_sound sound) { sg_ui_tone(sound, sg_flow_sound(&flow, mono_ms() / 1000u)); }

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
        /* What takes the old status off also lights the screen, drawn first (spec/device.md 8.5). The loop learns it
         * from screen_blanked and judges that turn as not calm. */
        sg_ui_light(true);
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

static void play_tones(unsigned tones, sg_loudness loudness);

/* The loudness the settings gave at the start of this turn, before the flow stepped. A flow that stops wipes its status,
 * and its settings with it, after it raised the stop's sound under them: that sound is made at this loudness, not at
 * the defaults the wiped flow gives (spec/device.md 7.8). */
static sg_loudness turn_loudness = SG_LOUDNESS_NORMAL;

/* Stops with `reason` on the screen and the sounds `tones` (SG_FLOW_TONE_* bits) at `loudness`. Never returns. */
static void halt_with(sg_text reason, unsigned tones, sg_loudness loudness) {
  sg_ui_message(SG_T_STARTING, reason);
  /* A stopped device is never dark (8.5): its screen is drawn, then lit. */
  sg_ui_light(true);
  play_tones(tones, loudness);
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}

/* The board stops by itself (storage, the radio, the random generator): its own "stopped" sound, through the gate. */
static void halt(sg_text reason) { halt_with(reason, SG_FLOW_TONE_ERROR, sg_flow_sound(&flow, mono_ms() / 1000u)); }

/* The device key: loaded, or made once. The radio is on, so the hardware generator has entropy. */
static void load_identity(sg_identity *id) {
  uint8_t seed[33];
  int stored = sg_store_get(SG_KEY_SEED, seed, sizeof seed);
  /* A key is made only when there is none. A key that cannot be read stops the device: making a new one over it
   * would turn a passing storage error into a different device. */
  if (stored != 32 && stored != SG_STORE_ABSENT) halt(SG_T_STORAGE_FAULT);
  if (stored == SG_STORE_ABSENT) {
    uint8_t check[33];
    /* A new key is a new device: what belonged to the last owner goes first, its saved network included, so that a
     * power cut between the steps cannot leave an old device id beside a new key, and a reset cut short after its key
     * went is finished before the network is used. */
    if (sg_store_forget_owner() != ESP_OK) halt(SG_T_STORAGE_FAULT);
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

/* Joins whichever saved network is found. A value that cannot be read stops the device: a password that cannot be read
 * is not an empty password, and the network is never tried as an open one. */
static bool join_saved_network(void) {
  bool joined = false;
  int saved = sg_known_join(JOIN_TIMEOUT_MS, &joined);
  if (saved < 0) halt(SG_T_STORAGE_FAULT);
#if defined(CONFIG_SG_DEV_WIFI_SSID)
  if (saved == 0 && CONFIG_SG_DEV_WIFI_SSID[0]) {
    joined = sg_net_join(CONFIG_SG_DEV_WIFI_SSID, CONFIG_SG_DEV_WIFI_PASSWORD, JOIN_TIMEOUT_MS);
  }
#endif
  return joined;
}

static bool have_saved_network(void) {
  sg_wifi_list list;
  int saved = sg_known_load(&list);
  sg_wipe(&list, sizeof list);
  if (saved < 0) halt(SG_T_STORAGE_FAULT);
  if (saved) return true;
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
  /* "Erased" is said only when it was: a failed erase stops here. If the key had gone by then, the next start
   * finishes the wipe; if it had not, nothing was touched. */
  esp_err_t err = sg_store_wipe();
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  if (err == ESP_ERR_NOT_ALLOWED) ESP_LOGE(TAG, "reset refused: this build keeps NVS (SG_DEV_KEEP_NVS)");
#endif
  if (err != ESP_OK) halt(SG_T_STORAGE_FAULT);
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

  /* "SpaceGoat-" and the last four digits of the fingerprint: tells two devices on one desk apart. */
  snprintf(name, sizeof name, "SpaceGoat-%s", fingerprint + SG_FINGERPRINT_LEN - 4);

  while (!joined && sg_uptime_s() < deadline) {
    bool confirming = false, reopen = false;
    /* A new password each time the network opens, also when it opens again after a network that could not be
     * joined (spec/device.md section 5): whoever learned the last one cannot come back with another network. */
    if (!setup_password(password)) halt(SG_T_RNG_FAULT);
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
      board_tone(SG_SOUND_ERROR);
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
          /* Saved only now, beside the ones already known: a network that could not be joined leaves nothing behind. */
          if (!sg_known_save_joined(entered.ssid, entered.password) || sg_store_set(SG_KEY_LANG, entered.lang, 2) != ESP_OK) {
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

/* The flow's reason as this board's text; SG_T_COUNT: none. */
static sg_text reason_text(sg_reason reason) {
  switch (reason) {
    case SG_REASON_NO_NETWORK: return SG_T_NO_NETWORK;
    case SG_REASON_NO_CLOCK: return SG_T_NO_CLOCK;
    case SG_REASON_NOT_OPEN: return SG_T_NOT_OPEN;
    case SG_REASON_BUSY: return SG_T_BUSY;
    case SG_REASON_UNREACHABLE: return SG_T_UNREACHABLE;
    case SG_REASON_TLS: return SG_T_TLS;
    case SG_REASON_UNEXPECTED: return SG_T_UNEXPECTED;
    case SG_REASON_REFUSED: return SG_T_REFUSED;
    case SG_REASON_PAIR_WAITING: return SG_T_PAIR_WAITING;
    case SG_REASON_STORAGE: return SG_T_STORAGE_FAULT;
    case SG_REASON_RNG: return SG_T_RNG_FAULT;
    default: return SG_T_COUNT;
  }
}

static sg_input to_flow_input(sg_touch touch) {
  switch (touch) {
    case SG_TOUCH_PRIMARY: return SG_IN_PRIMARY;
    case SG_TOUCH_SECONDARY: return SG_IN_SECONDARY;
    case SG_TOUCH_TAP: return SG_IN_TAP;
    default: return SG_IN_NONE; /* the hold is this board's own: it opens the setup network */
  }
}

static void fill_tick(sg_flow_tick *tick, sg_input input) {
  memset(tick, 0, sizeof *tick);
  tick->mono_ms = (uint64_t)(esp_timer_get_time() / 1000);
  tick->now_s = tick->mono_ms / 1000u;
  tick->clock_known = sg_net_clock_known();
  tick->wall_unix = tick->clock_known ? (uint64_t)time(NULL) : 0;
  tick->net_up = sg_net_connected();
  tick->input = input;
  tick->jitter = esp_random();
  tick->input_down_ms = input != SG_IN_NONE ? sg_ui_last_down_ms() : 0;
}

/* The flow's sounds (none while sound is off: sg_flow_take_tones holds them back), at the loudness of the settings. */
static void play_tones(unsigned tones, sg_loudness loudness) {
  if (tones & SG_FLOW_TONE_READY) sg_ui_tone(SG_SOUND_READY, loudness);
  if (tones & SG_FLOW_TONE_PAIRED) sg_ui_tone(SG_SOUND_PAIRED, loudness);
  if (tones & SG_FLOW_TONE_CRITICAL) sg_ui_tone(SG_SOUND_CRITICAL, loudness);
  if (tones & SG_FLOW_TONE_RECOVERED) sg_ui_tone(SG_SOUND_RECOVERED, loudness);
  if (tones & SG_FLOW_TONE_REMINDER) sg_ui_tone(SG_SOUND_REMINDER, loudness);
  if (tones & SG_FLOW_TONE_ERROR) sg_ui_tone(SG_SOUND_ERROR, loudness);
}

/* What the screen last showed, so that it is drawn again only when something on it changes. */
static struct {
  int screen, reason;
  int32_t remaining;
  char code[SG_CODE_LEN + 1];
  char company[SG_COMPANY_NAME_POINTS * 4 + 1];
} drawn = {-1, -1, -2, "", ""};

/* What is on the glass is not what was drawn (the setup screens, or the guard that took an old status off):
 * the next view is drawn whole. The name that was asked about is not kept past its screen. */
static void forget_drawn(void) {
  drawn.screen = -1;
  sg_wipe(drawn.code, sizeof drawn.code);
  sg_wipe(drawn.company, sizeof drawn.company);
}

/* Draws the screen the flow names. Decides nothing: every word of what may be shown is the flow's. */
static void draw(const sg_flow_view *view, const char *fingerprint, uint64_t wall_unix) {
  const char *code = view->code ? view->code : "", *company = view->company ? view->company : "";
  bool same = drawn.screen == (int)view->screen && drawn.reason == (int)view->reason;
  if (view->screen == SG_SCREEN_HALT) {
    /* The flow stopped. Its sound is the one the core raised as it stopped, already gated there (none while sound was
     * off), made at the loudness of the settings it stopped under. Does not return. */
    halt_with(reason_text(view->reason), sg_flow_take_tones(&flow),
              turn_loudness != SG_LOUDNESS_OFF ? turn_loudness : SG_LOUDNESS_NORMAL);
  }
  if (view->screen != SG_SCREEN_PAIRING) sg_wipe(drawn.code, sizeof drawn.code);
  if (view->screen != SG_SCREEN_CONFIRM) sg_wipe(drawn.company, sizeof drawn.company);
  switch (view->screen) {
    case SG_SCREEN_STATUS:
      /* Called on every turn: it redraws only what changed, the items of a critical headline take turns, and the
       * face's eyes move. */
      sg_ui_status(view->status, view->item_index, wall_unix, view->flash_on != 0);
      break;
    case SG_SCREEN_PAIRING:
      if (!same || drawn.remaining != view->remaining_s || strcmp(drawn.code, code) != 0) {
        sg_ui_pairing(code, fingerprint, view->remaining_s, reason_text(view->reason));
        drawn.remaining = view->remaining_s;
        snprintf(drawn.code, sizeof drawn.code, "%s", code);
      }
      break;
    case SG_SCREEN_CONFIRM:
      if (!same || strcmp(drawn.company, company) != 0) {
        sg_ui_company_confirm(company, fingerprint);
        snprintf(drawn.company, sizeof drawn.company, "%s", company);
      }
      break;
    case SG_SCREEN_STARTING: if (!same) sg_ui_message(SG_T_STARTING, SG_T_COUNT); break;
    case SG_SCREEN_NO_NETWORK: if (!same) sg_ui_message(SG_T_NO_NETWORK, SG_T_NO_NETWORK_HINT); break;
    case SG_SCREEN_CONNECTING: if (!same) sg_ui_message(SG_T_PAIRED_TITLE, SG_T_READING); break;
    case SG_SCREEN_OFFLINE: if (!same) sg_ui_offline(reason_text(view->reason) == SG_T_COUNT ? SG_T_UNREACHABLE : reason_text(view->reason)); break;
    case SG_SCREEN_REFUSED: if (!same) sg_ui_refused(); break;
    case SG_SCREEN_UPDATE_NEEDED: if (!same) sg_ui_message(SG_T_UPDATE_TITLE, SG_T_UPDATE_BODY); break;
    case SG_SCREEN_RESET_CONFIRM: if (!same) sg_ui_confirm_reset(); break;
    case SG_SCREEN_HALT: break;
  }
  drawn.screen = (int)view->screen;
  drawn.reason = (int)view->reason;
}

/* The screen lights again (spec/device.md 8.5): what it has to say now is drawn whole, and only then the light comes
 * on; the frame that stood when it went dark is never shown. The screen is new to the person (sg_flow_shown_anew).
 * This board shows only the status view (it reads no hub views and no cards), so the turning of views has nothing
 * to start again from: the status view is the only one. */
static void light_up(const sg_flow_tick *tick, sg_flow_view *view, const char *fingerprint) {
  forget_drawn();
  sg_ui_forget();
  /* New to the person in this very turn: the view is handed out again with it, so the flow's new screen is the one on
   * the glass when the light comes on and presented with it, not a turn later (which would drop an input begun on the
   * lit screen in between). */
  sg_flow_shown_anew(&flow);
  sg_flow_view_get(&flow, tick, view);
  draw(view, fingerprint, sg_net_clock_known() ? (uint64_t)time(NULL) : 0);
  sg_ui_light(true);
}

/* Does one job of the flow and tells it how it went. A job that waits on the network gives the screen to the
 * guard while it waits. */
static void do_job(sg_flow *flow, sg_job job, const sg_identity *id) {
  static char body_buf[SG_HUB_BODY_BUF], status_buf[SG_HUB_STATUS_BUF];
  static sg_enroll_reply enroll_reply;
  static sg_status_reply status_reply;
  sg_flow_result result = {0};
  sg_flow_tick after;
  switch (job) {
    case SG_JOB_NONE: return;
    case SG_JOB_CLOCK:
      screen_release();
      result.ok = sg_net_sync_clock(15000);
      screen_take();
      break;
    case SG_JOB_ENROLL:
      screen_release();
      sg_hub_enroll(id, sg_flow_code(flow), &enroll_reply, body_buf);
      screen_take();
      result.ok = 1;
      result.enroll = &enroll_reply;
      break;
    case SG_JOB_STATUS:
      screen_release();
      sg_hub_status(id, sg_flow_device_id(flow), &status_reply, status_buf);
      screen_take();
      result.ok = 1;
      result.status = &status_reply;
      break;
    case SG_JOB_VIEWS:
      /* This board reads no hub views: it never calls sg_flow_views, so the flow never hands this out. Should it,
       * the request did not get through (no reply), which changes nothing on the screen. */
      result.ok = 1;
      break;
    case SG_JOB_STORE_CODE: result.ok = sg_store_set(SG_KEY_CODE, sg_flow_code(flow), SG_CODE_LEN) == ESP_OK; break;
    case SG_JOB_ERASE_CODE: result.ok = sg_store_erase(SG_KEY_CODE) == ESP_OK; break;
    case SG_JOB_ERASE_CONFIRMED: result.ok = sg_store_erase(SG_KEY_CONFIRMED) == ESP_OK; break;
    case SG_JOB_STORE_DEVICE_ID: result.ok = sg_store_set(SG_KEY_DEVICE_ID, sg_flow_device_id(flow), 36) == ESP_OK; break;
    case SG_JOB_STORE_CONFIRMED: result.ok = sg_store_set(SG_KEY_CONFIRMED, sg_flow_device_id(flow), 36) == ESP_OK; break;
    case SG_JOB_ERASE_PAIRING:
      /* A spent code an earlier erase left behind goes first, so that a restart before the new code is stored does
       * not send it again. Then the confirmation: a power cut in between leaves a pairing that is asked about again,
       * never one that is taken as confirmed. */
      result.ok = sg_store_erase(SG_KEY_CODE) == ESP_OK && sg_store_erase(SG_KEY_CONFIRMED) == ESP_OK &&
                  sg_store_erase(SG_KEY_DEVICE_ID) == ESP_OK;
      break;
    case SG_JOB_WIPE_ALL:
      /* "Erased" is said only when it was: a failed erase is told to the flow. If the key had gone by then, the next
       * start finishes the wipe; if it had not, nothing was touched. */
      result.ok = sg_store_wipe() == ESP_OK;
      if (result.ok) esp_restart();
      break;
  }
  fill_tick(&after, SG_IN_NONE);
  sg_flow_done(flow, job, &result, &after);
  /* The flow keeps no pointer to a reply; what the hub said does not stay in memory. */
  sg_wipe(body_buf, sizeof body_buf);
  sg_wipe(status_buf, sizeof status_buf);
  sg_wipe(&enroll_reply, sizeof enroll_reply);
  sg_wipe(&status_reply, sizeof status_reply);
}

void app_main(void) {
  sg_identity id;
  char code[SG_CODE_LEN + 2] = "", device_id[38] = "", confirmed_id[38] = "", fingerprint[SG_FINGERPRINT_LEN + 1], lang_text[4];
  int code_len, device_len, confirmed_len;
  sg_lang lang = SG_LANG_TR;
  bool dev_mode, storage_ok;
  esp_err_t store_err;

  store_err = sg_store_init();
  storage_ok = store_err == ESP_OK;
  if (storage_ok && sg_store_get(SG_KEY_LANG, lang_text, sizeof lang_text) > 0 && strcmp(lang_text, "en") == 0) lang = SG_LANG_EN;
  dev_mode = !sg_store_is_secure();
#if defined(CONFIG_SG_DEV_EXTRA_CA) || defined(CONFIG_SG_DEV_WIFI_SSID) || defined(CONFIG_SG_DEV_KEEP_NVS)
  dev_mode = true;
#endif
  sg_ui_init(dev_mode, lang);
  sg_light_init(&light);
  if (dev_mode) ESP_LOGW(TAG, "development mode: stored secrets are not encrypted");
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  if (store_err == ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "storage cannot be read without erasing it, and this build keeps NVS (SG_DEV_KEEP_NVS)");
#endif
  if (!storage_ok) halt(SG_T_STORAGE_FAULT);
  sg_ui_message(SG_T_STARTING, SG_T_COUNT);

  screen_lock = xSemaphoreCreateMutex();
  if (!screen_lock || xSemaphoreTake(screen_lock, portMAX_DELAY) != pdTRUE ||
      xTaskCreate(screen_guard, "sg_screen", 6144, NULL, 5, NULL) != pdPASS) halt(SG_T_RADIO_FAULT);

  if (sg_net_init() != ESP_OK) halt(SG_T_RADIO_FAULT);
  load_identity(&id);
  sg_fingerprint(id.public_key, fingerprint);

  /* Absent is normal; unreadable is not, and is never taken for "not paired" or "not confirmed": the device would
   * ask to be paired again under a key that already is, or guess at a confirmation. */
  code_len = sg_store_get(SG_KEY_CODE, code, sizeof code);
  device_len = sg_store_get(SG_KEY_DEVICE_ID, device_id, sizeof device_id);
  confirmed_len = sg_store_get(SG_KEY_CONFIRMED, confirmed_id, sizeof confirmed_id);
  if (code_len == SG_STORE_FAULT || device_len == SG_STORE_FAULT || confirmed_len == SG_STORE_FAULT) halt(SG_T_STORAGE_FAULT);
  /* A value that is there but is not what was stored (cut short, or not a code or an id at all) is a fault too. */
  if ((code_len != SG_STORE_ABSENT && !sg_is_pairing_code(code)) || (device_len != SG_STORE_ABSENT && !sg_is_device_id(device_id)) ||
      (confirmed_len != SG_STORE_ABSENT && !sg_is_device_id(confirmed_id))) halt(SG_T_STORAGE_FAULT);
  /* The hold is not the flow's on this board: it opens the setup network, where the reset button is. */
  sg_flow_init(&flow, code_len != SG_STORE_ABSENT ? code : NULL, device_len != SG_STORE_ABSENT ? device_id : NULL,
               confirmed_len != SG_STORE_ABSENT ? confirmed_id : NULL, random_byte, NULL, 0);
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
        sg_known_keep_order();
        vTaskDelay(pdMS_TO_TICKS(100));
      }
      if (sg_net_connected()) break;
    }
    if (run_setup(fingerprint, &lang)) break;
    sg_ui_message(SG_T_JOINING, SG_T_COUNT);
  }
  /* A finger still on the glass from the setup screens answers nothing on the first screen of the flow. */
  sg_ui_drop_held_touch();

  for (;;) {
    sg_flow_tick tick;
    sg_flow_view view;
    sg_device_settings settings;
    uint64_t until, began = 0;
    sg_touch touch;
    bool blanked = false, woke = false, dark;
    if (screen_blanked) {
      /* The guard's offline screen is on the glass in place of the flow's (it can only be drawn while a job waits,
       * and that turn redraws below; this is the same rule wherever the flag is met). Nothing made on it answers
       * the flow: this turn takes no input, and a finger still on the glass answers nothing until it lifts. */
      screen_blanked = false;
      blanked = true;
      forget_drawn();
      sg_ui_drop_held_touch();
      sg_flow_shown_anew(&flow);
      touch = SG_TOUCH_NONE;
    } else {
      touch = sg_ui_poll();
    }
    /* Every touch is an input (spec/device.md 8.5), from when it began, whatever it answers. A new press on a dark
     * screen only lights it: what it would answer is dropped until it lifts (sg_ui_drop_held_touch). A finger that
     * stays down is no new input and lights nothing. The screen lights in this turn, which therefore does no job that
     * could wait on the network first, and from a view taken now (never the last turn's, whose status may have aged
     * since). A turn whose glass the guard took over reads no touch: the guard lit it, and this turn draws what is
     * true now. */
    if (!blanked && sg_ui_take_press(&began)) {
      if (sg_light_touch(&light, began)) {
        woke = true;
        sg_ui_drop_held_touch();
      }
    }
    /* Nothing made on a dark glass answers the flow. */
    if (light.dark) touch = SG_TOUCH_NONE;
    /* A hold that began on another screen than the one on the glass (a reset question a critical alert closed under
     * the finger) opens nothing over it (spec/device.md 8.1). */
    if (touch == SG_TOUCH_HOLD && !sg_flow_input_began_on_shown(&flow, sg_ui_last_down_ms())) touch = SG_TOUCH_NONE;
    if (touch == SG_TOUCH_HOLD) {
      /* A person at the device asked for the setup screen (5 seconds on the glass). Nothing ages behind it: the
       * setup screens are on the glass, not a status. */
      screen_until_us = 0;
      /* The setup screens are not calm: the count of 8.5 starts again once the status screen is back. */
      (void)sg_light_judge(&light, 0, NULL, mono_ms());
      /* The setup screen stands in front of the flow's: a reset question that stood is over, and the flow's screen is
       * new to the person when it comes back (sg_flow_cover; spec/device.md 8.2). */
      sg_flow_cover(&flow, 1);
      if (!run_setup(fingerprint, &lang)) join_saved_network();
      /* A touch on the setup screens is an input too (8.5): the last one counts, so the quiet time does not darken the
       * status screen the moment it is back, nor does that touch light it again on the next turn as a waking one. */
      if (sg_ui_take_press(&began)) (void)sg_light_touch(&light, began);
      sg_flow_cover(&flow, 0);
      forget_drawn();
      /* The flow still holds the screen it showed before the hold, and the glass holds a setup screen. This turn
       * takes no input and draws; a finger that was still down on a setup button is not an answer to anything,
       * however long after the flow's screen is back it leaves the glass. */
      touch = SG_TOUCH_NONE;
      sg_ui_drop_held_touch();
    }
    sg_known_keep_order();
    turn_loudness = sg_flow_sound(&flow, mono_ms() / 1000u);
    if (!woke) {
      fill_tick(&tick, to_flow_input(touch));
      do_job(&flow, sg_flow_step(&flow, &tick), &id);
    }
    if (screen_blanked) {
      /* The guard took an old status off the screen while a job waited: draw whatever is true now. */
      screen_blanked = false;
      blanked = true;
      forget_drawn();
      sg_ui_drop_held_touch(); /* a finger put down on the offline screen answers nothing behind it */
      sg_flow_shown_anew(&flow);
    }
    fill_tick(&tick, SG_IN_NONE);
    sg_flow_view_get(&flow, &tick, &view);
    /* Dark or lit, judged on the screen just handed out and the settings of the status the flow holds now, after this
     * turn stepped it: an answer's settings apply to the screen that answer leads to (7.8). A turn whose glass the
     * guard took over is not calm (the status aged). Not calm lights the screen in this very turn. */
    settings = sg_flow_settings(&flow, tick.now_s);
    dark = false;
    switch (sg_light_judge(&light, sg_light_calm(&view, blanked), &settings, tick.mono_ms)) {
      case SG_LIGHT_GOES_DARK: sg_ui_light(false); dark = true; break;
      case SG_LIGHT_DARK: dark = true; break;
      case SG_LIGHT_LIGHTS:
        /* Whatever lit it, a finger that came down while it was dark (perhaps while a request waited and no touch was
         * read) is the waking touch: nothing it does is taken until it lifts (8.5). */
        sg_ui_drop_held_touch();
        light_up(&tick, &view, fingerprint);
        /* The panel is read once now that the light is on, before a sound of this turn (a critical one plays for most
         * of a second, and no touch is read meanwhile): a finger that came down in the dark is found down and stays
         * the waking touch, and with none on the glass the drop ends here, so a tap made during the sound is a real
         * press. */
        (void)sg_ui_poll();
        break;
      case SG_LIGHT_LIT: draw(&view, fingerprint, tick.wall_unix); break;
    }
    /* Nothing is drawn while it is dark, and no screen counts as presented: the light coming on is that moment.
     * Otherwise drawn straight to the glass: the guard of a committing button counts from now (spec/device.md 8.1). */
    if (!dark) sg_flow_presented(&flow, mono_ms());
    play_tones(sg_flow_take_tones(&flow), sg_flow_sound(&flow, tick.now_s));
    /* What is on the screen ages even while the loop waits in a job. */
    until = sg_flow_shown_until(&flow);
    screen_until_us = until ? (int64_t)until * 1000000 : 0;
    /* While the status screen is on the loop turns faster, so that its eyes, drawn at most every 70 ms, move about
     * 13 times a second. A turn that waits on the hub still waits as long as it did. */
    vTaskDelay(pdMS_TO_TICKS(view.screen == SG_SCREEN_STATUS ? 25 : 50));
  }
}
