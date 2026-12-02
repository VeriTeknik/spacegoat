/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "app.h"

#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <sys/random.h>
#ifdef __linux__
#include <sys/timex.h>
#endif

#include "store.h"
#include "ui.h"

/* ---- the worker: the only thread that waits for the network ---- */

static struct {
  pthread_mutex_t lock;
  pthread_cond_t wake;
  sg_job todo, finished; /* SG_JOB_NONE: nothing */
  char code[SG_CODE_LEN + 1], device_id[37];
  sg_enroll_reply enroll;
  sg_status_reply status;
  char enroll_body[SG_ENROLL_BODY_MAX + 2], status_body[SG_STATUS_BODY_MAX + 2];
} work = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, SG_JOB_NONE, SG_JOB_NONE, "", "", {0}, {0}, "", ""};

static struct {
  sg_app_config config;
  sg_identity id;
  sg_flow flow;
  char fingerprint[SG_FINGERPRINT_LEN + 1];
  sg_reason fatal; /* SG_REASON_NONE: the flow runs */
  sg_text fatal_text;
  int focus_secondary, finished, fatal_said;
  char focus_company[SG_COMPANY_NAME_POINTS * 4 + 1];
  sg_screen last_screen;
  sg_flow_view view;
  pthread_t thread;
} app;

static void *worker(void *arg) {
  (void)arg;
  for (;;) {
    sg_job job;
    char code[SG_CODE_LEN + 1], device_id[37];
    pthread_mutex_lock(&work.lock);
    while (work.todo == SG_JOB_NONE) pthread_cond_wait(&work.wake, &work.lock);
    job = work.todo;
    memcpy(code, work.code, sizeof code);
    memcpy(device_id, work.device_id, sizeof device_id);
    pthread_mutex_unlock(&work.lock);
    /* The identity and the hub settings are written once, before this thread starts. */
    if (job == SG_JOB_ENROLL) sg_hub_enroll(&app.config.hub, &app.id, code, &work.enroll, work.enroll_body);
    else sg_hub_status(&app.config.hub, &app.id, device_id, &work.status, work.status_body);
    sg_wipe(code, sizeof code);
    pthread_mutex_lock(&work.lock);
    sg_wipe(work.code, sizeof work.code);
    work.todo = SG_JOB_NONE;
    work.finished = job;
    pthread_mutex_unlock(&work.lock);
  }
  return NULL;
}

static void hand_to_worker(sg_job job) {
  pthread_mutex_lock(&work.lock);
  snprintf(work.code, sizeof work.code, "%s", sg_flow_code(&app.flow));
  snprintf(work.device_id, sizeof work.device_id, "%s", sg_flow_device_id(&app.flow));
  work.todo = job;
  pthread_cond_signal(&work.wake);
  pthread_mutex_unlock(&work.lock);
}

/* ---- what the operating system gives ---- */

static int entropy(void *out, size_t len) {
#ifdef __linux__
  return getrandom(out, len, 0) == (ssize_t)len ? 0 : -1;
#else
  return getentropy(out, len);
#endif
}

/* A generator that fails gives bytes outside the code alphabet, which the core takes as a broken generator. */
static uint8_t random_byte(void *ctx) {
  uint8_t b;
  (void)ctx;
  return entropy(&b, 1) == 0 ? b : 0xff;
}

/* A clock that keeps counting while the machine sleeps: a status read before a suspend is old after it. */
static uint64_t monotonic_ms(void) {
  struct timespec ts;
#ifdef CLOCK_BOOTTIME
  clock_gettime(CLOCK_BOOTTIME, &ts);
#else
  clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The program never sets the clock; it only asks whether the system says it is synchronised. */
static int clock_known(void) {
#ifdef __linux__
  struct timex tx;
  int state;
  memset(&tx, 0, sizeof tx);
  state = adjtimex(&tx);
  return state != -1 && state != TIME_ERROR && !(tx.status & STA_UNSYNC);
#else
  return time(NULL) > 1700000000; /* a development machine */
#endif
}

/* An address on something that is not the loopback and not only link-local. */
static int net_up(void) {
  struct ifaddrs *list, *it;
  int up = 0;
  if (getifaddrs(&list) != 0) return 0;
  for (it = list; it && !up; it = it->ifa_next) {
    if (!it->ifa_addr || !(it->ifa_flags & IFF_UP) || (it->ifa_flags & IFF_LOOPBACK)) continue;
    if (it->ifa_addr->sa_family == AF_INET) up = 1;
    if (it->ifa_addr->sa_family == AF_INET6) {
      const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)(const void *)it->ifa_addr;
      if (!IN6_IS_ADDR_LINKLOCAL(&a->sin6_addr)) up = 1;
    }
  }
  freeifaddrs(list);
  return up;
}

/* The device key: loaded, or made once. 0, or -1 with the reason in `why`. */
static int load_identity(sg_reason *why) {
  uint8_t seed[33], check[33];
  int stored = sg_store_get(SG_STORE_SEED, seed, sizeof seed);
  *why = SG_REASON_STORAGE;
  /* A key is made only when there is none. A key that cannot be read stops the device: making a new one over it
   * would turn a passing storage error into a different device. */
  if (stored != 32 && stored != SG_STORE_ABSENT) return -1;
  if (stored == SG_STORE_ABSENT) {
    /* A new key is a new device: what belonged to an earlier pairing goes first. */
    if (sg_store_erase(SG_STORE_CONFIRMED) != 0 || sg_store_erase(SG_STORE_DEVICE_ID) != 0 || sg_store_erase(SG_STORE_CODE) != 0) return -1;
    if (entropy(seed, 32) != 0) {
      *why = SG_REASON_RNG;
      return -1;
    }
    if (sg_store_set(SG_STORE_SEED, seed, 32) != 0 || sg_store_get(SG_STORE_SEED, check, sizeof check) != 32 || memcmp(seed, check, 32) != 0) {
      sg_wipe(seed, sizeof seed);
      sg_wipe(check, sizeof check);
      return -1;
    }
    sg_wipe(check, sizeof check);
    fprintf(stderr, "sg: a new device key was made\n");
  }
  sg_identity_from_seed(&app.id, seed);
  sg_wipe(seed, sizeof seed);
  return 0;
}

void sg_app_start(const sg_app_config *config) {
  char code[SG_CODE_LEN + 2], device_id[38], confirmed[38];
  int have_code, have_id, have_confirmed;
  memset(&app, 0, sizeof app);
  app.config = *config;
  app.last_screen = SG_SCREEN_STARTING;
  app.fatal = SG_REASON_STORAGE;
  if (sg_hub_origin_ok(config->hub.origin) != 0) {
    fprintf(stderr, "sg: the hub address must be https://host[:port]\n");
    app.fatal_text = SG_T_CONFIG_FAULT;
    return;
  }
  if (sg_store_open(config->state_dir, config->create_state_dir) != 0) {
    fprintf(stderr, "sg: the state directory cannot be used (it must belong to this user alone)\n");
    return;
  }
  if (load_identity(&app.fatal) != 0) return;
  sg_fingerprint(app.id.public_key, app.fingerprint);
  /* Absent is normal; unreadable is not, and is never taken for "not paired" or "not confirmed". */
  have_code = sg_store_get(SG_STORE_CODE, code, sizeof code);
  have_id = sg_store_get(SG_STORE_DEVICE_ID, device_id, sizeof device_id);
  have_confirmed = sg_store_get(SG_STORE_CONFIRMED, confirmed, sizeof confirmed);
  if (have_code == SG_STORE_FAULT || have_id == SG_STORE_FAULT || have_confirmed == SG_STORE_FAULT) return;
  /* A value that is there but is not what was stored (empty, cut short, damaged) is a fault as well: dropping a
   * damaged device id would make a paired device ask to be paired again. */
  if ((have_code != SG_STORE_ABSENT && !sg_is_pairing_code(code)) || (have_id != SG_STORE_ABSENT && !sg_is_device_id(device_id)) ||
      (have_confirmed != SG_STORE_ABSENT && !sg_is_device_id(confirmed))) return;
  sg_flow_init(&app.flow, have_code > 0 ? code : NULL, have_id > 0 ? device_id : NULL, have_confirmed > 0 ? confirmed : NULL,
               random_byte, NULL, 1);
  sg_wipe(code, sizeof code);
  if (pthread_create(&app.thread, NULL, worker, NULL) != 0) return;
  app.fatal = SG_REASON_NONE;
}

int sg_app_finished(void) { return app.finished; }

const char *sg_app_screen_name(void) {
  static const char *const names[] = {"starting", "no-network", "pairing", "connecting", "confirm", "status", "offline",
                                      "refused", "update-needed", "reset-confirm", "halt"};
  return names[app.view.screen];
}

/* What the person did, as one of the flow's inputs, on the screen that was last drawn. */
static sg_input to_flow_input(const sg_raw_input *raw) {
  int buttons = app.view.has_primary || app.view.has_secondary;
  if (!raw) return SG_IN_NONE;
  switch (raw->kind) {
    case SG_RAW_FOCUS_NEXT:
      if (app.view.has_primary && app.view.has_secondary) app.focus_secondary = !app.focus_secondary;
      return SG_IN_NONE;
    case SG_RAW_SELECT:
      if (!buttons) return SG_IN_TAP;
      return app.focus_secondary && app.view.has_secondary ? SG_IN_SECONDARY : SG_IN_PRIMARY;
    case SG_RAW_TAP: return SG_IN_TAP;
    case SG_RAW_HOLD: return SG_IN_HOLD;
    case SG_RAW_TOUCH: {
      int hit = sg_ui_button_at(raw->x, raw->y);
      return hit == 1 ? SG_IN_PRIMARY : hit == 2 ? SG_IN_SECONDARY : SG_IN_TAP;
    }
    case SG_RAW_BUTTON_SHORT:
      if (!buttons) return SG_IN_TAP;
      if (app.view.has_primary && app.view.has_secondary) app.focus_secondary = !app.focus_secondary;
      return SG_IN_NONE;
    case SG_RAW_BUTTON_LONG:
      if (!buttons) return SG_IN_NONE;
      return app.focus_secondary && app.view.has_secondary ? SG_IN_SECONDARY : SG_IN_PRIMARY;
    default: return SG_IN_NONE;
  }
}

/* The flow counts its waits from the moment a job finished: the time is read again after the work. */
static void finish(sg_job job, int ok, const sg_flow_tick *tick) {
  sg_flow_result result = {0};
  sg_flow_tick after = *tick;
  after.mono_ms = monotonic_ms();
  after.now_s = after.mono_ms / 1000u;
  after.wall_unix = (uint64_t)time(NULL);
  after.input = SG_IN_NONE;
  result.ok = ok;
  sg_flow_done(&app.flow, job, &result, &after);
}

void sg_app_turn(const sg_raw_input *input) {
  sg_ui_frame frame;
  sg_flow_tick tick;
  sg_job job;
  unsigned tones;
  uint32_t jitter = 0;

  memset(&frame, 0, sizeof frame);
  frame.lang = app.config.lang;
  frame.dev_mode = app.config.dev_mode;
  if (app.fatal != SG_REASON_NONE) {
    /* The program could not start: the same "stopped" screen, drawn without a flow. */
    memset(&app.view, 0, sizeof app.view);
    app.view.screen = SG_SCREEN_HALT;
    app.view.reason = app.fatal;
    app.view.remaining_s = -1;
    frame.view = &app.view;
    frame.fingerprint = "";
    frame.halt_text = app.fatal_text;
    sg_ui_draw(&frame);
    if (!app.fatal_said && app.config.tone) app.config.tone(SG_FLOW_TONE_ERROR);
    app.fatal_said = 1;
    return;
  }

  memset(&tick, 0, sizeof tick);
  tick.mono_ms = monotonic_ms();
  tick.now_s = tick.mono_ms / 1000u;
  tick.wall_unix = (uint64_t)time(NULL);
  tick.clock_known = clock_known();
  tick.net_up = net_up();
  (void)entropy(&jitter, sizeof jitter);
  tick.jitter = jitter;

  /* A request that came back. The reply and its body stay where they are until the flow has read them. */
  pthread_mutex_lock(&work.lock);
  job = work.finished;
  work.finished = SG_JOB_NONE;
  pthread_mutex_unlock(&work.lock);
  if (job != SG_JOB_NONE) {
    sg_flow_result result = {0};
    result.ok = 1;
    result.enroll = job == SG_JOB_ENROLL ? &work.enroll : NULL;
    result.status = job == SG_JOB_STATUS ? &work.status : NULL;
    sg_flow_done(&app.flow, job, &result, &tick);
    sg_wipe(work.enroll_body, sizeof work.enroll_body);
    sg_wipe(work.status_body, sizeof work.status_body);
    sg_wipe(&work.enroll, sizeof work.enroll);
    sg_wipe(&work.status, sizeof work.status);
  }

  tick.input = to_flow_input(input);
  job = sg_flow_step(&app.flow, &tick);
  switch (job) {
    case SG_JOB_NONE: break;
    case SG_JOB_CLOCK: finish(job, clock_known(), &tick); break;
    case SG_JOB_ENROLL:
    case SG_JOB_STATUS: hand_to_worker(job); break;
    case SG_JOB_STORE_CODE: finish(job, sg_store_set(SG_STORE_CODE, sg_flow_code(&app.flow), SG_CODE_LEN) == 0, &tick); break;
    case SG_JOB_ERASE_CODE: finish(job, sg_store_erase(SG_STORE_CODE) == 0, &tick); break;
    case SG_JOB_ERASE_CONFIRMED: finish(job, sg_store_erase(SG_STORE_CONFIRMED) == 0, &tick); break;
    case SG_JOB_STORE_DEVICE_ID: finish(job, sg_store_set(SG_STORE_DEVICE_ID, sg_flow_device_id(&app.flow), 36) == 0, &tick); break;
    case SG_JOB_STORE_CONFIRMED: finish(job, sg_store_set(SG_STORE_CONFIRMED, sg_flow_device_id(&app.flow), 36) == 0, &tick); break;
    case SG_JOB_ERASE_PAIRING:
      /* The confirmation first: a power cut in between leaves a pairing that is asked about again. */
      finish(job, sg_store_erase(SG_STORE_CONFIRMED) == 0 && sg_store_erase(SG_STORE_DEVICE_ID) == 0, &tick);
      break;
    case SG_JOB_WIPE_ALL: {
      int erased = sg_store_wipe() == 0;
      finish(job, erased, &tick);
      if (erased) {
        sg_wipe(&app.id, sizeof app.id);
        app.finished = 1;
      }
      break;
    }
  }

  tones = sg_flow_take_tones(&app.flow);
  if (tones && app.config.tone) app.config.tone(tones);

  sg_flow_view_get(&app.flow, &tick, &app.view);
  /* The focus starts on the safe button of every screen, and goes back to it when the question changes: a
   * person who had moved it to "correct" for one name has not moved it for the next. */
  if (app.view.screen != app.last_screen || strcmp(app.focus_company, app.view.company ? app.view.company : "") != 0) app.focus_secondary = 0;
  app.last_screen = app.view.screen;
  snprintf(app.focus_company, sizeof app.focus_company, "%s", app.view.company ? app.view.company : "");
  frame.view = &app.view;
  frame.fingerprint = app.fingerprint;
  frame.wall_unix = tick.wall_unix;
  frame.focus_secondary = app.focus_secondary;
  sg_ui_draw(&frame);
}
