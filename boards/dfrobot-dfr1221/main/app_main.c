/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * SpaceGoat display device on the DFRobot DFR1221. This file is the board's loop: it gives the core a clock, random
 * bytes, storage and a network, does the jobs the core's screen flow hands it and draws the screen the flow names,
 * with the hub views in their turn (spec/device.md, "Screen flow" and "Views"). It is the Linux board's turn
 * (boards/linux/src/app.c, sg_app_turn and draw_views) without cards and without a menu of its own; what is this
 * board's own is the setup network, which the 5-second hold opens, as on the CoreS3.
 *
 * The loop never waits on the network: the hub requests and the clock run on the worker (worker.h), the setup
 * network on a task of its own (setup_net.h). It turns every 20 ms whatever they do, so the screen, the flash of a
 * new alert and the touch go on while a request hangs.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dial.h"
#include "esp_err.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "known_networks.h"
#include "net.h"
#include "panel.h"
#include "press.h"
#include "sdkconfig.h"
#include "setup_menu.h"
#include "setup_net.h"
#include "sg/core.h"
#include "sg_status_view.h"
#include "sleep_rule.h"
#include "storage.h"
#include "tone.h"
#include "touch.h"
#include "turn_rule.h"
#include "ui.h"
#include "view_draw.h"
#include "worker.h"

/* LVGL read the shared configuration (boards/common/lvgl/lv_conf.h), not a default of its own: only that one turns
 * TinyTTF on, and the screens need it. */
_Static_assert(LV_USE_TINY_TTF == 1, "LVGL is not built with boards/common/lvgl/lv_conf.h");

static const char *TAG = "sg";

#define TURN_MS 20u
/* A flick (press.h): the finger is read about every 22 ms, so of a fast swipe only 10 to 47 pixels were seen (10 and 13
 * in 46 and 69 ms); plain taps drifted at most 3 pixels within 150 ms, and one of 190 ms 8 (measured on the board,
 * 24.12.2026). */
#define FLICK_PX 15
#define FLICK_QUICK_PX 8
/* How long the setup network waits for a saved network, says how a session ended and waits for a late views call:
 * turn_rule.h. */
/* How long the boot screen stands (Maylo's splash). */
#define BOOT_MS 950u

/* The hub views the flow holds: its memory, given to it once, and written by it alone. In PSRAM, as are the status
 * and the view below: none is touched with the cache off. `app` stays internal: it holds the device's identity. */
static EXT_RAM_BSS_ATTR sg_hubviews hub_views;

static struct {
  sg_identity id;
  sg_flow flow;
  char fingerprint[SG_FINGERPRINT_LEN + 1];
  sg_lang lang;
  sg_reason fatal; /* SG_REASON_NONE: the flow runs */
  sg_text fatal_text;
  bool fatal_said; /* the stop's sound was played (spec/device.md 8.4: one when the device stops) */
  int focus_secondary, covered;
  char focus_company[SG_COMPANY_NAME_POINTS * 4 + 1];
  sg_screen last_screen;
  sg_flow_view view;
  /* Views: the rotation and where its turn is, the view the last frame drew ("" when it drew another screen). */
  sg_rotation rotation;
  char view_id[SG_VIEW_ID_MAX + 1];
  bool status_turns; /* the critical status screen was the last frame: a swipe shows a view from it (10.5) */
  char drawn[SG_VIEW_ID_MAX + 16];
  uint64_t started_ms; /* the views' clock starts here, so that it stays small enough for a float */
  /* The setup network: what the turn decides of it (turn_rule.h: asked for, closing, the note, the start's wait for
   * the saved network), whether it was on the screen in the last turn, and how the session stands (a copy, its
   * password wiped after each turn). */
  sg_setup_gate gate;
  bool setup_shown;
  sg_setup_net_state setup;
  /* The finger, and what it did, until a turn takes it. */
  sg_press finger;
  sg_press_queue queue;
  sg_touch_silence silence; /* an unanswered reading ended the press; nothing until the glass is found free */
  sg_touch_keeper touch_keeper; /* the controller kept awake while the screen is lit (sleep_rule.h) */
  sg_touch_starter touch_starter; /* the controller opened, or tried again until it is (sleep_rule.h) */
  /* Sleep: whether the screen is dark and the finger that lit it is still down (sleep_rule.h), and whether the
   * backlight was last set off. */
  sg_sleep sleep;
  bool backlight_off;
  /* The turn's one sleep decision (sleep_decide): taken once per turn, by the turn or after it, never twice. */
  bool sleep_decided, dark_now;
  uint64_t turn_ms; /* the turn's clock (tick.mono_ms): the view and the sleep decision are read at the same moment */
  char screen_key[SG_VIEW_ID_MAX + 16 + SG_COMPANY_NAME_POINTS * 4 + 32];
} app;

static uint32_t tick_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint64_t mono_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

/*
 * Development only (CONFIG_SG_DEV_INPUT_TRACE, set in sdkconfig.dev): the way from the finger to the setup session,
 * written to the console link by link, so that a tap the device did not take shows where it was lost. A finger that
 * comes down and lifts, each touch reading that failed while it was down, each input the queue drops, each input a
 * turn takes and where it sends it (with the setup phase, whether the item was closable and where the item is), and
 * each change in how the setup session stands. Once a minute: touch readings that worked and that failed, and the
 * slowest turn. Kinds, positions, phases and times only: never the setup state itself, its password, its name or a
 * menu line.
 */
#if CONFIG_SG_DEV_INPUT_TRACE
static struct {
  unsigned reads_ok, reads_failed, failed_down, slow_turns, unavailable;
  uint64_t worst_turn_ms;
  bool last_read_ok, have, running, wanted, closing, on, note;
  int phase;
  uint32_t session;
} trace;

static const char *trace_kind(sg_raw_kind kind) {
  static const char *const names[] = {"none", "focus", "select", "tap", "hold", "touch", "short", "long", "swipe-next", "swipe-prev"};
  return (unsigned)kind < sizeof names / sizeof names[0] ? names[kind] : "?";
}

/* The first object the screen layer named `name`, depth first: for a menu, "choice" is its first item, the one the
 * hit test asks about. Every object the screen layers make is named with a string (ui.c, view_draw.c). */
static lv_obj_t *trace_find(lv_obj_t *obj, const char *name) {
  uint32_t i, n;
  const char *own;
  if (!obj) return NULL;
  own = lv_obj_get_user_data(obj);
  if (own && strcmp(own, name) == 0) return obj;
  n = lv_obj_get_child_count(obj);
  for (i = 0; i < n; i++) {
    lv_obj_t *hit = trace_find(lv_obj_get_child(obj, (int32_t)i), name);
    if (hit) return hit;
  }
  return NULL;
}

static void trace_route(const sg_raw_input *in, const char *route, int closable, int hit) {
  lv_obj_t *item = trace_find(sg_ui_root(), "choice");
  lv_area_t a = {0, 0, -1, -1};
  if (item) lv_obj_get_coords(item, &a);
  ESP_LOGI(TAG, "trace: input %s at %d,%d -> %s (setup phase %d, running %d, wanted %d, closing %d, note %d, closable %d, "
                "hit %d, item %d,%d-%d,%d, drawn \"%s\")",
           trace_kind(in->kind), (int)in->x, (int)in->y, route, (int)app.setup.phase, (int)app.setup.running,
           (int)app.gate.wanted, (int)app.gate.closing, app.gate.note_until_ms != 0, closable, hit, (int)a.x1, (int)a.y1,
           (int)a.x2, (int)a.y2, app.drawn);
}

static void trace_setup(bool on) {
  bool running = app.setup.running, note = app.gate.note_until_ms != 0;
  if (trace.have && trace.phase == (int)app.setup.phase && trace.running == running && trace.session == app.setup.session &&
      trace.wanted == app.gate.wanted && trace.closing == app.gate.closing && trace.on == on && trace.note == note)
    return;
  trace.have = true;
  trace.phase = (int)app.setup.phase;
  trace.running = running;
  trace.session = app.setup.session;
  trace.wanted = app.gate.wanted;
  trace.closing = app.gate.closing;
  trace.on = on;
  trace.note = note;
  ESP_LOGI(TAG, "trace: setup session %u phase %d, running %d, wanted %d, closing %d, note %d, has the screen %d",
           (unsigned)app.setup.session, (int)app.setup.phase, (int)running, (int)app.gate.wanted, (int)app.gate.closing,
           (int)note, (int)on);
}

/* One reading of the controller, and what it made of the finger. */
static void trace_finger(bool touch_ok, bool read_ok, bool down, bool was_down, uint64_t since_ms, sg_raw_input made,
                         uint64_t now) {
  /* A turn with the controller not open read nothing: counted apart, not as a failed reading. */
  if (!touch_ok) trace.unavailable++;
  else if (read_ok) trace.reads_ok++;
  else trace.reads_failed++;
  /* A controller asleep fails every reading, so failures alone say nothing: the first after a reading that worked does. */
  if (touch_ok && !read_ok && trace.last_read_ok)
    ESP_LOGI(TAG, "trace: touch readings fail from here (%s)", esp_err_to_name(sg_touch_trace_last()));
  if (touch_ok) trace.last_read_ok = read_ok;
  /* A press the controller did not answer for does nothing (sg_finger_reading): it is cancelled, not lifted. */
  if (!read_ok && was_down) {
    trace.failed_down++;
    ESP_LOGI(TAG, "trace: a touch reading failed while the finger was down: cancelled, waiting for release");
  }
  if (!was_down && app.finger.down)
    ESP_LOGI(TAG, "trace: finger down at %d,%d (setup shown %d, phase %d)", (int)app.finger.x, (int)app.finger.y,
             (int)app.setup_shown, (int)app.setup.phase);
  /* Up only for a reading that found no finger. */
  if (was_down && read_ok && !down)
    ESP_LOGI(TAG, "trace: finger up after %u ms, made %s at %d,%d", (unsigned)(now - since_ms), trace_kind(made.kind),
             (int)made.x, (int)made.y);
}

/* What the queue let go of without a turn taking it: made before the screen that is up now. */
static void trace_popped(unsigned before, const sg_raw_input *in) {
  unsigned taken = in->kind != SG_RAW_NONE ? 1u : 0u, gone = before - app.queue.count;
  if (gone > taken)
    ESP_LOGI(TAG, "trace: the queue dropped %u input(s) made before the screen up since %llu ms", gone - taken,
             (unsigned long long)app.queue.shown_ms);
}

static void trace_turn(uint64_t took_ms) {
  if (took_ms > trace.worst_turn_ms) trace.worst_turn_ms = took_ms;
  if (took_ms > 100u) trace.slow_turns++;
  if (took_ms > 500u) ESP_LOGI(TAG, "trace: a turn took %llu ms (drawn \"%s\")", (unsigned long long)took_ms, app.drawn);
}

static void trace_minute(void) {
  unsigned bus, outside;
  esp_err_t last_bus;
  sg_touch_trace_take(&bus, &last_bus, &outside);
  ESP_LOGI(TAG, "trace: touch readings %u ok, %u failed (%u I2C, last %s; %u outside the panel; %u with the finger down), "
                "%u turns with the controller not open; slowest turn %llu ms, %u over 100 ms",
           trace.reads_ok, trace.reads_failed, bus, esp_err_to_name(last_bus), outside, trace.failed_down, trace.unavailable,
           (unsigned long long)trace.worst_turn_ms, trace.slow_turns);
  trace.reads_ok = trace.reads_failed = trace.failed_down = trace.slow_turns = trace.unavailable = 0;
  trace.worst_turn_ms = 0;
}
#define TRACE(call) call
#else
#define TRACE(call) ((void)0)
#endif

static uint8_t random_byte(void *ctx) {
  uint8_t b;
  (void)ctx;
  esp_fill_random(&b, 1);
  return b;
}

/* Opens storage beside whatever else the partition holds (our own namespace) and says how it went. False when the
 * device must stop: with SG_DEV_KEEP_NVS a partition that cannot be read without erasing it is left alone. */
static bool open_store(sg_lang *lang) {
  char lang_text[4];
  esp_err_t err = sg_store_init();
  if (err != ESP_OK) {
#if defined(CONFIG_SG_DEV_KEEP_NVS)
    if (err == ESP_ERR_INVALID_STATE) {
      ESP_LOGE(TAG, "storage cannot be read without erasing it, and this build keeps NVS (SG_DEV_KEEP_NVS): stopped");
      return false;
    }
#endif
    ESP_LOGE(TAG, "storage cannot be opened: %s", esp_err_to_name(err));
    return false;
  }
#if defined(CONFIG_SG_DEV_KEEP_NVS)
  ESP_LOGI(TAG, "store opened, NVS kept (SG_DEV_KEEP_NVS): nothing is erased");
#else
  ESP_LOGI(TAG, "store opened");
#endif
  if (sg_store_get(SG_KEY_LANG, lang_text, sizeof lang_text) > 0 && strcmp(lang_text, "en") == 0) *lang = SG_LANG_EN;
  return true;
}

/* The device key: loaded, or made once (the radio is on, so the hardware generator has entropy). False when it can
 * be neither: the device stops on its storage screen. Per-key erases in our own namespace only. */
static bool load_identity(void) {
  uint8_t seed[33], check[33];
  int stored = sg_store_get(SG_KEY_SEED, seed, sizeof seed);
  /* A key is made only when there is none. A key that cannot be read stops the device: making a new one over it
   * would turn a passing storage error into a different device. */
  if (stored != 32 && stored != SG_STORE_ABSENT) return false;
  if (stored == SG_STORE_ABSENT) {
    /* A new key is a new device: what belonged to the last owner goes first, its saved network included (a reset
     * cut short after its key went is finished here, before the network is used). */
    if (sg_store_forget_owner() != ESP_OK) return false;
    esp_fill_random(seed, 32);
    if (sg_store_set(SG_KEY_SEED, seed, 32) != ESP_OK || sg_store_get(SG_KEY_SEED, check, sizeof check) != 32 ||
        memcmp(seed, check, 32) != 0) {
      sg_wipe(seed, sizeof seed);
      sg_wipe(check, sizeof check);
      return false;
    }
    sg_wipe(check, sizeof check);
    ESP_LOGI(TAG, "a new device key was made");
  }
  sg_identity_from_seed(&app.id, seed);
  sg_wipe(seed, sizeof seed);
  return true;
}

/* Everything before the first turn. On a fault `app.fatal` says why and the loop draws "stopped". */
static void start(void) {
  char code[SG_CODE_LEN + 2] = "", device_id[38] = "", confirmed[38] = "";
  int have_code, have_id, have_confirmed, saved;
  app.fatal = SG_REASON_STORAGE;
  app.last_screen = SG_SCREEN_STARTING;
  app.started_ms = mono_ms();
  sg_rotation_init(&app.rotation);
  if (!open_store(&app.lang)) return;
  sg_view_set_lang(app.lang);
  if (sg_net_init() != ESP_OK) {
    ESP_LOGE(TAG, "the radio cannot be started");
    app.fatal_text = SG_T_RADIO_FAULT;
    return;
  }
  if (!load_identity()) return;
  sg_fingerprint(app.id.public_key, app.fingerprint);
  /* Absent is normal; unreadable is not, and is never taken for "not paired" or "not confirmed". */
  have_code = sg_store_get(SG_KEY_CODE, code, sizeof code);
  have_id = sg_store_get(SG_KEY_DEVICE_ID, device_id, sizeof device_id);
  have_confirmed = sg_store_get(SG_KEY_CONFIRMED, confirmed, sizeof confirmed);
  if (have_code == SG_STORE_FAULT || have_id == SG_STORE_FAULT || have_confirmed == SG_STORE_FAULT) return;
  /* A value that is there but is not what was stored (cut short, or not a code or an id at all) is a fault too. */
  if ((have_code != SG_STORE_ABSENT && !sg_is_pairing_code(code)) || (have_id != SG_STORE_ABSENT && !sg_is_device_id(device_id)) ||
      (have_confirmed != SG_STORE_ABSENT && !sg_is_device_id(confirmed))) return;
  /* The hold is not the flow's on this board: it opens the setup network. */
  sg_flow_init(&app.flow, have_code > 0 ? code : NULL, have_id > 0 ? device_id : NULL, have_confirmed > 0 ? confirmed : NULL,
               random_byte, NULL, 0);
  sg_wipe(code, sizeof code);
  /* Hub views in the device's language; read again when the setup network's form changes it. */
  (void)sg_flow_views(&app.flow, &hub_views, app.lang == SG_LANG_EN ? "en" : "tr");
  sg_worker_bind(&app.id, &app.flow);
  sg_worker_start();
  /* The setup network opens by itself only when there is no saved network, or the saved one does not come up
   * within five minutes of starting (spec/device.md section 5). */
  saved = sg_setup_net_join_saved();
  if (saved < 0) return;
  sg_setup_gate_init(&app.gate, saved != 0, mono_ms());
  app.fatal = SG_REASON_NONE;
  ESP_LOGI(TAG, "started: %s", saved ? "joining the saved network" : "no saved network, the setup network opens");
}

/* ---- the setup network ---- */

static void apply_lang(const char *lang) {
  sg_lang now = strcmp(lang, "en") == 0 ? SG_LANG_EN : SG_LANG_TR;
  if (now == app.lang) return;
  app.lang = now;
  sg_view_set_lang(now);
  /* Views held in the old language are dropped, and a request that is out is discarded. */
  (void)sg_flow_views(&app.flow, &hub_views, now == SG_LANG_EN ? "en" : "tr");
}

/* True while the setup network has the screen: asked for, while its task runs (until it has closed its network), or
 * while its outcome is said (turn_rule.h). While it does, the flow is not stepped: nothing is sent to the hub service,
 * no status is shown and no job (an erase among them) meets the task's own use of storage. A session that ended on a
 * fault stops the device: `app.fatal` is set, and the turn stops before the flow. */
static bool setup_has_screen(uint64_t now) {
  bool on;
  int said;
  sg_wipe(&app.setup, sizeof app.setup);
  sg_setup_net_get(&app.setup);
  said = sg_setup_gate_read(&app.gate, &app.setup, sg_net_connected(), now);
  if (said == SG_SETUP_READ_FAULT) {
    app.fatal = app.setup.fault_rng ? SG_REASON_RNG : SG_REASON_STORAGE;
    ESP_LOGE(TAG, "the setup network stopped on a %s fault", app.setup.fault_rng ? "random generator" : "storage");
    return true;
  }
  if (said == SG_SETUP_READ_JOINED) apply_lang(app.setup.lang);
  /* Started only once the flow waits on nothing from the hub; a views call given up on is waited for a little,
   * then cut by the station going down. */
  if (sg_setup_gate_may_start(&app.gate, &app.setup, sg_worker_waiting(), sg_worker_running(), now)) {
    bool ok = sg_setup_net_start(app.fingerprint);
    sg_wipe(&app.setup, sizeof app.setup);
    sg_setup_net_get(&app.setup);
    sg_setup_gate_started(&app.gate, ok, &app.setup, now);
    if (!ok) ESP_LOGW(TAG, "the setup network cannot be started (no memory for its task)");
  }
  on = sg_setup_gate_on(&app.gate, &app.setup);
  TRACE(trace_setup(on));
  return on;
}

/* ---- the turn ---- */

static void fill_tick(sg_flow_tick *tick) {
  memset(tick, 0, sizeof *tick);
  tick->mono_ms = mono_ms();
  tick->now_s = tick->mono_ms / 1000u;
  tick->clock_known = sg_net_clock_known();
  tick->wall_unix = tick->clock_known ? (uint64_t)time(NULL) : 0;
  tick->net_up = sg_net_connected();
  tick->jitter = esp_random();
}

/* What the person did, as one of the flow's inputs, on the screen that was last drawn. */
static sg_input to_flow_input(const sg_raw_input *raw) {
  if (raw->kind == SG_RAW_NONE) return SG_IN_NONE;
  return sg_press_meaning(raw->kind, app.view.has_primary, app.view.has_secondary,
                          raw->kind == SG_RAW_TOUCH ? sg_ui_button_at(raw->x, raw->y) : 0, &app.focus_secondary);
}

/* The flow counts its waits from the moment a job finished: the time is read again after the work. */
static void finish(sg_job job, int ok) {
  sg_flow_result result = {0};
  sg_flow_tick after;
  fill_tick(&after);
  result.ok = ok;
  sg_flow_done(&app.flow, job, &result, &after);
}

static void do_job(sg_job job) {
  switch (job) {
    case SG_JOB_NONE: break;
    case SG_JOB_CLOCK:
    case SG_JOB_ENROLL:
    case SG_JOB_STATUS:
    case SG_JOB_VIEWS:
      /* Refused only while a call given up on (views, or a hub request past SG_HUB_LANE_BOUND_MS) has not returned:
       * this one did not get through. */
      if (!sg_worker_submit(job)) finish(job, job != SG_JOB_CLOCK);
      break;
    case SG_JOB_STORE_CODE: finish(job, sg_store_set(SG_KEY_CODE, sg_flow_code(&app.flow), SG_CODE_LEN) == ESP_OK); break;
    case SG_JOB_ERASE_CODE: finish(job, sg_store_erase(SG_KEY_CODE) == ESP_OK); break;
    case SG_JOB_ERASE_CONFIRMED: finish(job, sg_store_erase(SG_KEY_CONFIRMED) == ESP_OK); break;
    case SG_JOB_STORE_DEVICE_ID: finish(job, sg_store_set(SG_KEY_DEVICE_ID, sg_flow_device_id(&app.flow), 36) == ESP_OK); break;
    case SG_JOB_STORE_CONFIRMED: finish(job, sg_store_set(SG_KEY_CONFIRMED, sg_flow_device_id(&app.flow), 36) == ESP_OK); break;
    case SG_JOB_ERASE_PAIRING:
      /* A spent code an earlier erase left behind goes first, then the confirmation, then the device id. */
      finish(job, sg_store_erase(SG_KEY_CODE) == ESP_OK && sg_store_erase(SG_KEY_CONFIRMED) == ESP_OK &&
                      sg_store_erase(SG_KEY_DEVICE_ID) == ESP_OK);
      break;
    case SG_JOB_WIPE_ALL: {
      /* "Erased" is said only when it was. With SG_DEV_KEEP_NVS nothing is erased (sg_store_wipe refuses before it
       * touches anything): the flow is told it failed and stops on its storage screen. */
      esp_err_t err = sg_store_wipe();
#if defined(CONFIG_SG_DEV_KEEP_NVS)
      if (err == ESP_ERR_NOT_ALLOWED) ESP_LOGE(TAG, "reset refused: this build keeps NVS (SG_DEV_KEEP_NVS); nothing was erased");
#endif
      finish(job, err == ESP_OK);
      if (err == ESP_OK) esp_restart();
      break;
    }
  }
}

/* The status view, from the status the flow handed out: the flow's view is all a board reads of it. */
static void status_view(const sg_status_body *body, sg_view *out) {
  static EXT_RAM_BSS_ATTR sg_status s; /* a status is a little over 1 KB: kept off the stack, and wiped after use */
  memset(&s, 0, sizeof s);
  s.body = *body;
  s.have = 1;
  s.confirmed = 1;
  s.view = SG_SVIEW_STATUS;
  sg_view_from_status(&s, app.lang, out);
  sg_wipe(&s, sizeof s);
}

/*
 * The status screen as views (spec/device.md, section 10), as the Linux board draws it, without cards: the status,
 * then the hub views the flow hands out, in the order the hub service sent them. Which stands is the core's rotation,
 * asked on every frame with what is true now. Returns 1 when it drew the frame.
 *
 * Under a critical level the status is its own screen (its items in turn, the flashing frame of a new alert) and
 * nothing turns by itself; a swipe shows another view, and the status comes back after a while, or at once when an
 * alert is new or has grown (the core's rotation). Every other screen (pairing, the company question, "cannot be read", the setup network) is not this
 * function's; the rotation is told that no status is fresh, so that it starts from the status when the status screen
 * comes back.
 */
static int draw_views(const sg_flow_tick *tick, bool setup_on, int turn) {
  static EXT_RAM_BSS_ATTR sg_view view; /* off the loop's stack, which TinyTTF needs */
  const sg_status_body *body = !setup_on && app.view.screen == SG_SCREEN_STATUS ? app.view.status : NULL;
  const char *hub_ids[SG_HUBVIEWS_MAX];
  sg_rotation_live live = {NULL, 0, hub_ids, 0};
  const sg_view *hub = NULL;
  const char *id;
  unsigned i, progress, index = 0, count = 0;
  /* The hub views the flow just handed out, while their time stands. */
  if (body && app.view.hub_views && tick->now_s < sg_flow_hub_shown_until(&app.flow))
    for (i = 0; i < app.view.hub_count && i < SG_HUBVIEWS_MAX; i++) hub_ids[live.hub_count++] = app.view.hub_views[i].id;
  sg_rotation_alerts(&app.rotation, app.view.alerts);
  id = sg_rotation_showing(&app.rotation, body ? body->level : SG_LEVEL_UNKNOWN, body ? 1 : 0, tick->mono_ms, turn, &live);
  if (!body) return 0;
  if (body->level == SG_LEVEL_CRITICAL && strcmp(id, SG_VIEW_STATUS_ID) == 0) {
    /* Back in place of a view, by itself (its 15 seconds over, or the view gone) or by hand: new to the person, though
     * the flow's screen is the same. A press that began on the view answers nothing here: it would silence an alert,
     * or turn it away again (8.1). Told by what stood and what stands, not by the input: the rotation may not have
     * taken it. */
    if (app.view_id[0]) {
      sg_flow_status_returned(&app.flow, tick->mono_ms);
    }
    app.status_turns = true;
    return 0;
  }
  for (i = 0; i < live.hub_count && !hub; i++)
    if (strcmp(app.view.hub_views[i].id, id) == 0) hub = &app.view.hub_views[i];
  /* The rotation names only what it was given as live; a view that is not there is the status. A hub view is
   * copied: what is drawn does not point into the flow's memory. */
  if (hub) view = *hub;
  else status_view(body, &view);
  /* What the board's other screens say above everything (a development build) is a "!" on the dial: its words stand
   * on those screens, the setup menu among them. This board takes no cards, so no notice of section 9.5 is ever
   * set. */
  sg_view_set_notices(NULL, NULL);
  sg_view_set_dev_mark(1);
  sg_dial_views(1);
  progress = sg_rotation_progress(&app.rotation, tick->mono_ms, &index, &count);
  sg_view_draw(&view, body->level, body->company, (float)((double)(tick->mono_ms - app.started_ms) / 1000.0), progress, index, count);
  snprintf(app.view_id, sizeof app.view_id, "%s", view.id);
  snprintf(app.drawn, sizeof app.drawn, "view %s", view.id);
  sg_wipe(&view, sizeof view);
  return 1;
}

/* The device could not start, or stopped: the shared "stopped" screen, drawn without a flow, and the stop's sound
 * once (spec/device.md 8.4), whichever way it stopped. Nothing of the setup network or the views stays in memory. */
static void draw_halt(sg_ui_frame *frame) {
  if (!app.fatal_said) {
    /* Said once, even when held back: a sound not made while sound is off is never made later (7.8). */
    app.fatal_said = true;
    /* The board's own sound, under the loudness the last turn gave (sg_tone_loudness): nothing while quiet or with
     * `sound` off (spec/device.md 7.8); before any settings, the defaults. */
    sg_tone_play(SG_FLOW_TONE_ERROR);
  }
  sg_wipe(app.setup.password, sizeof app.setup.password);
  sg_setup_menu_forget();
  sg_view_forget();
  memset(&app.view, 0, sizeof app.view);
  app.view.screen = SG_SCREEN_HALT;
  app.view.reason = app.fatal;
  app.view.remaining_s = -1;
  frame->view = &app.view;
  frame->fingerprint = "";
  frame->halt_text = app.fatal_text;
  frame->menu = NULL;
  sg_ui_draw(frame);
  snprintf(app.drawn, sizeof app.drawn, "screen halt");
}

/* Whether the screen is dark after this turn (sg_sleep_turn on the screen the turn has now); below. */
static int sleep_decide(void);

static void turn(const sg_raw_input *input) {
  sg_ui_frame frame;
  /* A new turn: its sleep decision is still to be taken (sleep_decide), at the turn's clock (set again from the tick). */
  app.sleep_decided = false;
  app.turn_ms = mono_ms();
  sg_flow_tick tick;
  sg_job job;
  bool setup_on, setup_seen, did = input->kind != SG_RAW_NONE;
  int view_turn = 0; /* 1: the next view, -1: the previous one */

  memset(&frame, 0, sizeof frame);
  frame.lang = app.lang;
  /* Stored secrets are not encrypted in any build yet (sg_store_is_secure), and this one may keep NVS besides. */
  frame.dev_mode = 1;
  /* No cable and no operating system here: the network comes from the setup network a five-second hold opens. */
  frame.no_network_hint = SG_T_NO_NETWORK_SETUP_HINT;
  if (app.fatal != SG_REASON_NONE) {
    draw_halt(&frame);
    return;
  }

  fill_tick(&tick);
  /* The turn's one clock: the view, the settings and the sleep decision are all read at it (sleep_decide). */
  app.turn_ms = tick.mono_ms;
  /* The loudness before anything this turn leads to: off stops a sound that plays (sg_tone_loudness). */
  if (!app.flow.halted) sg_tone_loudness(sg_flow_sound(&app.flow, tick.now_s));
  /* When the press began, on the same clock (the press reading is timed with mono_ms): a committing button takes
   * none that began within its guard (spec/device.md 8.1). */
  if (did) tick.input_down_ms = input->down_ms;
  /* A press whose lift was not seen commits nothing (spec/device.md 8.1). */
  if (did) tick.input_unconfirmed = input->unconfirmed;

  /* A request that came back, or one the worker stopped waiting for. Its reply stays in the worker's buffers until
   * the flow has read it. */
  job = sg_worker_take();
  if (job != SG_JOB_NONE) {
    sg_flow_result result;
    sg_worker_result(job, &result);
    sg_flow_done(&app.flow, job, &result, &tick);
    sg_worker_wipe(job);
  }

  setup_on = setup_has_screen(tick.mono_ms);
  setup_seen = setup_on;
  if (app.fatal != SG_REASON_NONE) {
    /* The setup session stopped on a fault this turn: the flow is not stepped again. */
    draw_halt(&frame);
    return;
  }
  /* Not while the setup session runs: its task writes the networks too. */
  if (!setup_on) sg_known_keep_order();
  if (setup_on) {
    /* The setup network has the screen and the finger. Its items close it, ask the reset question, or take a note
     * away; nothing else answers anything. */
    const sg_setup_offer offer = sg_setup_gate_offer(&app.gate, &app.setup);
    int hit = did && input->kind == SG_RAW_TOUCH ? sg_ui_menu_item_at(input->x, input->y) : -1;
    TRACE(if (did) trace_route(input, offer == SG_SETUP_OFFER_NONE ? "setup: nothing to touch now" : input->kind != SG_RAW_TOUCH ? "setup: not a touch" : hit < 0 ? "setup: not on an item" : "setup: an item", offer != SG_SETUP_OFFER_NONE, hit));
    if (did && input->kind == SG_RAW_TOUCH && hit >= 0 &&
        sg_setup_gate_choose(&app.gate, &app.setup, hit) == SG_SETUP_DO_CLOSE_SESSION && !sg_setup_net_close()) {
      /* A network was being tried already: it is tried to the end, and the screen says so. */
      sg_setup_gate_refused(&app.gate);
    }
    /* Said at once: closing (until the task has closed its network), or off the screen. */
    setup_on = sg_setup_gate_on(&app.gate, &app.setup);
    tick.input = SG_IN_NONE;
  } else if (did && sg_turn_input_is_setups(app.setup_shown, setup_on)) {
    /* The setup screen left the glass this turn (its note ran out, its session ended): the finger was on it, not on
     * the flow's screen, which the person did not see. It answers nothing. */
    TRACE(trace_route(input, "setup: gone this turn, nothing", 0, -1));
    tick.input = SG_IN_NONE;
  } else if (did && input->kind == SG_RAW_HOLD && !sg_flow_input_began_on_shown(&app.flow, tick.input_down_ms)) {
    /* A hold that began on another screen than the flow's on the glass (a reset question a critical alert closed
     * under the finger) opens nothing over it (spec/device.md 8.1). */
    TRACE(trace_route(input, "hold: begun on another screen, nothing", 0, -1));
    tick.input = SG_IN_NONE;
  } else if (did && input->kind == SG_RAW_HOLD) {
    /* Five seconds on the glass: the setup network, as on the CoreS3. Asked for now, started once the flow waits on
     * nothing from the hub. Never on the "stopped" screen: nothing leaves it (spec/device.md 8.2), a refused device
     * and a refused reset included. */
    TRACE(trace_route(input, app.view.screen != SG_SCREEN_HALT ? "hold: setup asked for" : "hold: nothing (stopped)", 0, -1));
    if (app.view.screen != SG_SCREEN_HALT) {
      sg_setup_gate_hold(&app.gate, &app.setup, tick.mono_ms);
      setup_on = setup_seen = sg_setup_gate_on(&app.gate, &app.setup);
    }
    tick.input = SG_IN_NONE;
  } else if (did && (app.view_id[0] || app.status_turns)) {
    /* The views were on the glass, or the critical status they turn from: swipes turn them and are nothing to the
     * flow; one that began on another screen turns nothing (8.1). A tap is the status's (it silences reminders) only
     * while the status stands; on a hub view it does nothing. */
    sg_input dir = sg_press_view_input(input->kind);
    if (dir != SG_IN_NONE && sg_flow_input_began_on_shown(&app.flow, tick.input_down_ms)) view_turn = dir == SG_IN_PRIMARY ? 1 : -1;
    tick.input = dir == SG_IN_NONE && (app.status_turns || strcmp(app.view_id, SG_VIEW_STATUS_ID) == 0) ? to_flow_input(input) : SG_IN_NONE;
    TRACE(trace_route(input, view_turn ? "views: turned" : tick.input != SG_IN_NONE ? "views: to the flow" : "views: nothing", 0, -1));
  } else {
    tick.input = to_flow_input(input);
    TRACE(if (did) trace_route(input, tick.input != SG_IN_NONE ? "flow" : "flow: nothing", 0, -1));
  }
  /* The setup network took the screen: a reset question that stood before it is over, so that "Cancel" leads back to
   * the device's own screen and not to "erase" (turn_rule.h). Before the reset chosen on the setup screen is asked. */
  sg_turn_setup_took_screen(&app.flow, app.setup_shown, setup_seen);
  /* The reset chosen on the setup screen: asked once the setup network is off the screen (its task has ended). The
   * answer is the person's, on the flow's own question; an erase goes through the flow's job, which a build that
   * keeps NVS refuses. */
  if (!setup_on && sg_setup_gate_take_reset(&app.gate, &app.setup)) sg_flow_ask_reset(&app.flow);
  /* A finger still on the glass from the setup screens answers nothing on the flow's screen. */
  if (app.setup_shown && !setup_on) sg_turn_spend_finger(&app.finger);
  if (!setup_on) sg_setup_menu_forget();
  app.setup_shown = setup_on;
  {
    /* The flow is told when the setup network stands in front of the status screen, and when it goes: while it
     * stands no views request starts, and the answer to one that is out is not taken. */
    int covered = setup_on;
    if (covered != app.covered) sg_flow_cover(&app.flow, covered);
    app.covered = covered;
  }
  /* While the setup network has the screen the flow stands still: no request leaves, no job is done. */
  job = setup_on ? SG_JOB_NONE : sg_flow_step(&app.flow, &tick);
  do_job(job);
  /* The loudness of this turn's status, after the step (an answer's settings apply before its sounds, 7.8). A step that
   * stopped the flow raised its sound under the settings that held as it stopped and then let the status go: the
   * loudness taken before the step stays for that sound. Then the sounds, played on the tone task: the loop does not
   * wait for them. */
  if (!app.flow.halted) sg_tone_loudness(sg_flow_sound(&app.flow, tick.now_s));
  sg_tone_play(sg_flow_take_tones(&app.flow));

  sg_flow_view_get(&app.flow, &tick, &app.view);
  /* The focus starts on the safe button of every screen, and goes back to it when the question changes. A question
   * that is new on the glass takes no finger that came down before it: its release would answer a screen the person
   * did not see (spec/device.md 8.1). Behind the setup network nothing is on the glass; leaving it voids the finger
   * already (above). */
  if (!setup_on && sg_question_is_new(app.last_screen, app.focus_company, app.view.screen, app.view.company))
    sg_turn_spend_finger(&app.finger);
  if (app.view.screen != app.last_screen || strcmp(app.focus_company, app.view.company ? app.view.company : "") != 0) app.focus_secondary = 0;
  app.last_screen = app.view.screen;
  snprintf(app.focus_company, sizeof app.focus_company, "%s", app.view.company ? app.view.company : "");
  if (setup_on) {
    sg_setup_screen screen;
    screen.asked = app.gate.wanted;
    screen.closing = sg_setup_gate_closing(&app.gate, &app.setup);
    screen.note = app.gate.note_until_ms ? app.gate.note_phase : SG_SETUP_NET_CLOSED;
    screen.offer = sg_setup_gate_offer(&app.gate, &app.setup);
    frame.menu = sg_setup_menu(app.lang, &app.setup, &screen);
  }
  sg_wipe(app.setup.password, sizeof app.setup.password);
  app.status_turns = false; /* said again by draw_views when it is so */
  /* Dark (spec/device.md 8.5): the flow went on, nothing is drawn. Decided on this turn's screen, so an update that
   * leaves calm draws in the very turn that lights the glass. */
  if (sleep_decide()) {
    sg_view_forget();
    app.view_id[0] = 0;
    snprintf(app.drawn, sizeof app.drawn, "dark");
    return;
  }
  if (draw_views(&tick, setup_on, view_turn)) return;
  frame.view = &app.view;
  frame.fingerprint = app.fingerprint;
  frame.wall_unix = tick.wall_unix;
  frame.focus_secondary = app.focus_secondary;
  sg_dial_views(0);
  sg_ui_draw(&frame);
  /* Whatever comes back as views next is built anew, from the status view; nothing of the last stays in memory. */
  sg_view_forget();
  app.view_id[0] = 0;
  snprintf(app.drawn, sizeof app.drawn, "screen %s %d", frame.menu ? "setup" : "flow", (int)app.view.screen);
}

/* The backlight as the turn's sleep decision has it: 0 dark, CONFIG_SG_BACKLIGHT_LEVEL lit; set and logged only when
 * it changes. Lit only once the panel has taken what this turn drew (sg_backlight_step): not taken in 100 ms, the light
 * stays off and the next turn asks again. */
static void apply_backlight(bool dark, const char *why) {
  int sent = 0;
  sg_backlight_do d;
  if (!dark && app.backlight_off) {
    lv_refr_now(NULL);
    sent = sg_panel_wait_sent();
  }
  d = sg_backlight_step(app.backlight_off, dark, sent);
  if (d == SG_BACKLIGHT_KEEP) return;
  app.backlight_off = d == SG_BACKLIGHT_OFF;
  sg_panel_backlight(app.backlight_off ? 0 : CONFIG_SG_BACKLIGHT_LEVEL);
  /* Until the light is on, a touch is a waking one (sg_sleep_finger). */
  sg_sleep_backlight(&app.sleep, app.backlight_off);
  /* The wake frame is on the panel and the light on: one transition, so a new question drawn with it is presented
   * now, not by a panel wait while the light was still off. */
  if (!app.backlight_off && app.flow.presenting) sg_flow_presented(&app.flow, mono_ms());
  ESP_LOGI(TAG, "screen %s", why);
}

/* The touch controller's auto-sleep as the screen has it: off while lit, on while dark (sg_touch_keeper). Written only
 * on a turn whose reading it answered, and read back; a write or read-back that fails is a fault, logged at the first
 * of a run and then once in a hundred, and tried again on the next reading that works. */
static void keep_touch_awake(bool read_ok, int woke, uint64_t now) {
  int want;
  bool changed;
  esp_err_t err;
  if (woke) sg_touch_keeper_forget(&app.touch_keeper);
  /* A lit controller that did not answer may have reset and lost the setting: written again at the next answer. */
  sg_touch_keeper_heard(&app.touch_keeper, !sg_sleep_dark(&app.sleep), read_ok);
  want = sg_touch_keeper_want(&app.touch_keeper, !sg_sleep_dark(&app.sleep), read_ok, now);
  if (want < 0) return;
  /* Logged when the setting changes, not on the rewrite after each unanswered reading. */
  changed = app.touch_keeper.awake != want;
  err = sg_touch_set_awake(want == 1);
  if (err != ESP_OK) {
    sg_touch_keeper_done(&app.touch_keeper, want, 0, now);
    if (app.touch_keeper.failures == 1u || app.touch_keeper.failures % 100u == 0u)
      ESP_LOGE(TAG, "touch controller: auto-sleep %s not confirmed (%s), %u in a row", want ? "off" : "on", esp_err_to_name(err),
               app.touch_keeper.failures);
    return;
  }
  if (app.touch_keeper.failures)
    ESP_LOGW(TAG, "touch controller: auto-sleep %s confirmed after %u failures", want ? "off" : "on", app.touch_keeper.failures);
  sg_touch_keeper_done(&app.touch_keeper, want, 1, now);
  if (changed) ESP_LOGI(TAG, "touch controller: auto-sleep %s", want ? "off (lit)" : "on (dark)");
}

/* Opens the touch controller when it is due (at boot, then every SG_TOUCH_START_RETRY_MS until it works): a start that
 * failed once does not leave the device without touch until it restarts. Logged at the first failure of a run and at
 * the start that ends it; once open, the controller is set up as the screen has it (sg_touch_keeper). */
static void open_touch(uint64_t now) {
  esp_err_t err;
  unsigned failed;
  if (!sg_touch_starter_due(&app.touch_starter, now)) return;
  failed = app.touch_starter.failures;
  err = sg_touch_start();
  switch (sg_touch_starter_done(&app.touch_starter, err == ESP_OK, now)) {
    case SG_TOUCH_START_FAILING:
      ESP_LOGE(TAG, "touch controller cannot be reached: %s; trying again every %u ms", esp_err_to_name(err),
               (unsigned)SG_TOUCH_START_RETRY_MS);
      return;
    case SG_TOUCH_START_QUIET:
      return;
    case SG_TOUCH_START_OPENED:
      break;
  }
  /* A finger already down was never seen to come down: nothing is taken until a reading finds the glass free. */
  sg_touch_opened(&app.silence, &app.finger);
  if (failed) ESP_LOGW(TAG, "touch controller opened after %u failed starts", failed);
  {
    /* Just reset: auto-sleep is on. Set as the screen has it now, and read back. */
    const bool lit = !sg_sleep_dark(&app.sleep);
    const esp_err_t awake_err = sg_touch_set_awake(lit);
    sg_touch_keeper_done(&app.touch_keeper, lit ? 1 : 0, awake_err == ESP_OK, now);
    if (awake_err != ESP_OK)
      ESP_LOGE(TAG, "touch controller: auto-sleep %s not confirmed (%s)", lit ? "off" : "on", esp_err_to_name(awake_err));
  }
}

/* What the finger did since the last look. A press the controller did not answer for, even once, does nothing: a
 * failed reading under it ends it with no input, and the finger answers nothing until a reading finds the glass free
 * (sg_finger_reading, sg_sleep_finger). The controller is kept awake while the screen is lit, so that comes at its next
 * answer after the lift. */
static void read_finger(bool touch_ok) {
  bool down = false, read_ok;
  int32_t x = 0, y = 0;
  uint64_t now = mono_ms();
  sg_raw_input in;
#if CONFIG_SG_DEV_INPUT_TRACE
  bool was_down = app.finger.down;
  uint64_t since_ms = app.finger.since_ms;
#endif
  read_ok = touch_ok && sg_touch_read(&down, &x, &y);
  if (!read_ok) down = false;
  {
    /* The finger that lit a dark screen answers nothing until it lifts: not a tap, not a swipe, not a part of a hold
     * (plan Review Focus 1). Nothing of it reaches the press reading. */
    int woke = 0;
    const int reading = !read_ok ? SG_FINGER_UNKNOWN : down ? SG_FINGER_DOWN : SG_FINGER_UP;
    const int pass = sg_sleep_finger(&app.sleep, reading, now, &woke);
    /* A touch that lit the screen keeps the controller awake from this reading on: its lift is seen. */
    keep_touch_awake(read_ok, woke, now);
    if (!pass) {
      sg_press_drop(&app.finger);
      /* Still a reading of the glass: one that finds it free ends await_up, and a waking touch an unanswered reading
       * ended sets it. */
      sg_finger_swallowed(&app.silence, &app.sleep, reading);
      if (woke) {
        sg_press_queue_blanked(&app.queue, now);
        sg_flow_shown_anew(&app.flow); /* the screen is new to the person again */
        /* The views start again from the status view. The light comes on after this loop's turn has drawn it
         * (sleep_turn, apply_backlight): the glass never shows what stood when it went dark. */
        sg_turn_lit_again(&app.rotation, now);
      }
      return;
    }
  }
  in = sg_finger_reading(&app.finger, &app.silence, !read_ok ? SG_FINGER_UNKNOWN : down ? SG_FINGER_DOWN : SG_FINGER_UP, x, y, now);
  TRACE(trace_finger(touch_ok, read_ok, down, was_down, since_ms, in, now));
  if (in.kind != SG_RAW_NONE) sg_press_queue_push(&app.queue, in, now);
  in = sg_finger_tick(&app.finger, &app.silence, now);
  TRACE(if (in.kind != SG_RAW_NONE) ESP_LOGI(TAG, "trace: held 5 s: hold"));
  if (in.kind != SG_RAW_NONE) sg_press_queue_push(&app.queue, in, now);
}

/* Dark when the sleep step says so, lit again as soon as it does not: asked after every turn, on every screen (the
 * turn returns early on a few), so a level that leaves calm lights the screen at once (plan Review Focus 2). */
static int sleep_decide(void) {
  sg_sleep_facts facts = {0};
  sg_device_settings settings;
  const uint64_t now = app.turn_ms;
  bool was_dark;
  if (app.sleep_decided) return app.dark_now;
  facts.calm = app.fatal == SG_REASON_NONE && !app.setup_shown && app.view.screen == SG_SCREEN_STATUS &&
               app.view.status && app.view.status->level == SG_LEVEL_CALM;
  facts.alert_frame = app.view.flash_on;
  facts.pairing = app.view.screen == SG_SCREEN_PAIRING;
  facts.setup_or_menu = app.setup_shown || app.gate.wanted || app.setup.running;
  facts.confirm = app.view.screen == SG_SCREEN_CONFIRM || app.view.screen == SG_SCREEN_RESET_CONFIRM;
  /* The settings of the status the flow holds now, after this turn stepped it: an answer's settings apply to the screen
   * that answer leads to (7.8). On the "stopped" screen nothing is calm, and the defaults are given. */
  settings = sg_flow_settings(&app.flow, now / 1000u);
  was_dark = sg_sleep_dark(&app.sleep) != 0;
  sg_sleep_turn(&app.sleep, &facts, app.fatal == SG_REASON_NONE ? &settings : NULL, now);
  app.sleep_decided = true;
  app.dark_now = sg_sleep_dark(&app.sleep) != 0;
  /* Lit again without a touch while still calm (the quiet time ended, a period no longer holds): the views start from
   * the status view, as after a waking touch (sg_turn_lit_again; the touch's own wake already did it). */
  if (was_dark && !app.dark_now) sg_turn_lit_again(&app.rotation, now);
  return app.dark_now;
}

/* After the turn: the turn's decision (taken by the turn, or here when the turn returned before it), applied. */
static bool sleep_turn(void) {
  const bool dark = sleep_decide() != 0;
  apply_backlight(dark, dark ? "dark: calm, and the quiet time or the period of the settings" : "lit");
  return dark;
}

void app_main(void) {
  lv_init();
  lv_tick_set_cb(tick_ms);
  lv_display_t *disp = sg_panel_start();
  sg_panel_backlight(CONFIG_SG_BACKLIGHT_LEVEL);
  /* The screens stand in the circle and leave what they do not draw transparent: beneath them the bottom layer is the
   * round screen's ground, dark, or text on the glass's undefined pixels would be unreadable. */
  sg_ui_set_round(1);
  /* "Erase everything" takes the saved network with it (sg_store_wipe): the question says so. */
  sg_ui_set_reset_erases_network(1);
  if (sg_ui_create(disp, sg_font_ttf, sg_font_ttf_len) != 0) {
    ESP_LOGE(TAG, "the screen layer cannot be made (fonts)");
    abort();
  }
  lv_obj_t *ground = lv_display_get_layer_bottom(disp);
  lv_obj_set_style_bg_color(ground, lv_color_hex(SG_UI_COLOR_BG), 0);
  lv_obj_set_style_bg_opa(ground, LV_OPA_COVER, 0);
  /* Over that plain ground, the dial's (when there is PSRAM for it), and the boot screen: the first frame sent, so the
   * backlight comes on with it. */
  sg_dial_backdrop(disp);
  sg_dial_boot(disp, BOOT_MS);
  sg_tone_init();
#if CONFIG_SG_DEV_BOOT_TONE
  /* Before the flow holds any settings: the defaults, sound on (7.8). */
  sg_tone_play(SG_FLOW_TONE_READY);
#endif

  /* The shared "starting" screen while storage, the radio and the key come up. */
  {
    sg_flow_view starting;
    sg_ui_frame frame;
    memset(&starting, 0, sizeof starting);
    starting.screen = SG_SCREEN_STARTING;
    starting.remaining_s = -1;
    memset(&frame, 0, sizeof frame);
    frame.view = &starting;
    frame.fingerprint = "";
    frame.dev_mode = 1;
    sg_ui_draw(&frame);
    lv_timer_handler();
  }

  /* Lit from the start (app.sleep is not dark): the controller, just reset, is kept awake (sg_touch_keeper). */
  app.finger.flick_px = FLICK_PX;
  app.finger.flick_quick_px = FLICK_QUICK_PX;
  open_touch(mono_ms());
  start();
  ESP_LOGI(TAG, "loop: free internal %u (largest block %u), PSRAM %u bytes; main stack left %u bytes",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
           (unsigned)uxTaskGetStackHighWaterMark(NULL));

  uint64_t next_report_ms = mono_ms() + 60000u;
  sg_sleep_init(&app.sleep, mono_ms());
  for (;;) {
    sg_raw_input input;
    char key[sizeof app.screen_key];
#if CONFIG_SG_DEV_INPUT_TRACE
    uint64_t turn_start = mono_ms();
    unsigned queued;
#endif
    open_touch(mono_ms());
    read_finger(app.touch_starter.open != 0);
    TRACE(queued = app.queue.count);
    input = sg_press_queue_pop(&app.queue);
    TRACE(trace_popped(queued, &input));
    turn(&input);
    /* Dark: nothing is sent to the panel; what is pending goes when the glass lights (apply_backlight). */
    if (!sleep_turn()) lv_timer_handler();
    /* Not while the light is off (a wake not taken by the panel yet): the frame is not before the person's eyes. */
    if (app.flow.presenting && sg_sleep_may_present(&app.sleep)) {
      /* A new question of the flow: on the glass now, whole, and its committing buttons wait from the moment it is
       * there (spec/device.md 8.1), not from the start of the turn that drew it. */
      lv_refr_now(NULL);
      /* Not all sent in 100 ms: not known to be on the glass. Still presenting (committing buttons refused); the
       * next turn waits again, and the stamp is the moment the last band is known sent. */
      if (sg_panel_wait_sent()) sg_flow_presented(&app.flow, mono_ms());
    }
    TRACE(trace_turn(mono_ms() - turn_start));
    /* A different screen is on the glass now: what was pressed before it was an answer to the one that went. */
    snprintf(key, sizeof key, "%s|%d|%d|%d|%d|%s", app.drawn, (int)app.setup_shown, (int)app.setup.phase, (int)app.gate.closing,
             app.gate.note_until_ms != 0, app.focus_company);
    if (strcmp(key, app.screen_key) != 0) {
      memcpy(app.screen_key, key, sizeof key);
      sg_press_queue_shown(&app.queue, mono_ms());
    }
    if (mono_ms() >= next_report_ms && app.fatal == SG_REASON_NONE) {
      /* Memory and stacks, once a minute: two secure channels can be open at once while a views call hangs. */
      ESP_LOGI(TAG, "free internal %u (least %u, largest block %u), PSRAM %u; main stack left %u, worker stack left %u bytes",
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
               (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)uxTaskGetStackHighWaterMark(NULL),
               sg_worker_stack_left());
      TRACE(trace_minute());
      next_report_ms = mono_ms() + 60000u;
    }
    vTaskDelay(pdMS_TO_TICKS(TURN_MS));
  }
}
