/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "worker.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hub_client.h"
#include "net.h"
#include "worker_lane.h"

static const char *TAG = "sg_worker";

/* The secure channel runs on these stacks (mbedTLS, certificate checks): the size the main task of the CoreS3 board
 * sends its requests from. */
#define WORKER_STACK 12288
/* How long the clock is waited for, as on the CoreS3 board; the flow retries on its own schedule. */
#define CLOCK_WAIT_MS 15000u
/* The loop draws on the first core (app_main's); the worker runs on the second, below the radio's tasks, so that a
 * secure handshake's arithmetic never holds a frame up. */
#define WORKER_CORE 1
#define WORKER_PRIORITY 2
/* Both stacks are in PSRAM, off the internal memory the radio, the setup network and the draw buffers need. A task
 * with its stack there must never reach the flash itself (no NVS, no partition read): the flash driver turns the
 * cache off and asserts that the caller's stack is internal (spi_flash/cache_utils.c). These two tasks only speak to
 * the hub and the time server; every NVS read and write is the loop's. Neither task ever ends, so no
 * vTaskDeleteWithCaps is needed. Back to MALLOC_CAP_INTERNAL here, should a job ever need the flash. */
#define WORKER_STACK_CAPS MALLOC_CAP_SPIRAM

static const sg_identity *identity;
static const sg_flow *bound_flow;
static SemaphoreHandle_t lock;
static TaskHandle_t hub_task, views_task;

/*
 * Each lane's task fills its buffers only while it runs a request it was given, and the loop reads them only after
 * the lane said, under the lock, that the request finished in time (worker_lane.h). A late call's buffers are wiped
 * by its own task, never read. What a request is sent with is copied at submit: after a call was given up on, the
 * flow may have moved on, and the late call still reads what it was given.
 */
/* The two lanes' buffers are replies from the hub (no key material): in PSRAM. */
static EXT_RAM_BSS_ATTR struct {
  sg_lane lane;
  sg_job job;
  uint32_t ticket;
  char code[SG_CODE_LEN + 1], device_id[37];
  int clock_ok;
  sg_enroll_reply enroll;
  sg_status_reply status;
  char enroll_body[SG_HUB_BODY_BUF], status_body[SG_HUB_STATUS_BUF];
} hub;

static EXT_RAM_BSS_ATTR struct {
  sg_lane lane;
  uint32_t ticket;
  char device_id[37], path[SG_HUB_VIEWS_PATH_MAX + 1];
  sg_hubviews_reply reply;
  char body[SG_HUB_VIEWS_BUF];
} views;

/* The job the last sg_worker_take returned, given up on: no reply (the views lane, or the hub lane). */
static bool views_gave_up, hub_gave_up;

static uint64_t now_ms(void) { return (uint64_t)(esp_timer_get_time() / 1000); }

static void hub_loop(void *arg) {
  (void)arg;
  for (;;) {
    sg_job job;
    uint32_t ticket;
    int keep;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    xSemaphoreTake(lock, portMAX_DELAY);
    job = hub.job;
    ticket = hub.ticket;
    xSemaphoreGive(lock);
    if (job == SG_JOB_ENROLL) sg_hub_enroll(identity, hub.code, &hub.enroll, hub.enroll_body);
    else if (job == SG_JOB_STATUS) sg_hub_status(identity, hub.device_id, &hub.status, hub.status_body);
    else if (job == SG_JOB_CLOCK) hub.clock_ok = sg_net_sync_clock(CLOCK_WAIT_MS);
    else continue;
    sg_wipe(hub.code, sizeof hub.code);
    xSemaphoreTake(lock, portMAX_DELAY);
    keep = sg_lane_finish(&hub.lane, ticket, now_ms());
    if (!keep) {
      /* Late: the loop stopped waiting for it and told the flow it failed; no one reads these buffers. Wiped here,
       * under the lock, so that the next request finds them empty. */
      sg_wipe(hub.enroll_body, sizeof hub.enroll_body);
      sg_wipe(hub.status_body, sizeof hub.status_body);
      sg_wipe(&hub.enroll, sizeof hub.enroll);
      sg_wipe(&hub.status, sizeof hub.status);
      hub.clock_ok = 0;
    }
    xSemaphoreGive(lock);
    if (!keep) ESP_LOGW(TAG, "hub: an answer past its %u s dropped", (unsigned)(SG_HUB_LANE_BOUND_MS / 1000u));
  }
}

static void views_loop(void *arg) {
  (void)arg;
  for (;;) {
    uint32_t ticket;
    int keep;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    xSemaphoreTake(lock, portMAX_DELAY);
    ticket = views.ticket;
    xSemaphoreGive(lock);
    sg_hub_views(identity, views.device_id, views.path, &views.reply, views.body);
    xSemaphoreTake(lock, portMAX_DELAY);
    keep = sg_lane_finish(&views.lane, ticket, now_ms());
    if (!keep) {
      /* Late: the loop stopped waiting for it, and no one reads these buffers. Wiped here, under the lock, so that
       * the next request finds them empty. */
      sg_wipe(views.body, sizeof views.body);
      sg_wipe(&views.reply, sizeof views.reply);
    }
    xSemaphoreGive(lock);
    if (!keep) ESP_LOGW(TAG, "views: an answer past its %u s dropped", (unsigned)SG_HUBVIEWS_TIMEOUT_S);
  }
}

void sg_worker_bind(const sg_identity *id, const sg_flow *flow) {
  identity = id;
  bound_flow = flow;
}

void sg_worker_start(void) {
  sg_lane_init(&hub.lane);
  sg_lane_init(&views.lane);
  lock = xSemaphoreCreateMutex();
  if (!lock || xTaskCreatePinnedToCoreWithCaps(hub_loop, "sg_hub", WORKER_STACK, NULL, WORKER_PRIORITY, &hub_task, WORKER_CORE,
                                                 WORKER_STACK_CAPS) != pdPASS ||
      xTaskCreatePinnedToCoreWithCaps(views_loop, "sg_views", WORKER_STACK, NULL, WORKER_PRIORITY, &views_task, WORKER_CORE,
                                      WORKER_STACK_CAPS) != pdPASS) {
    ESP_LOGE(TAG, "the worker cannot be started");
    abort();
  }
}

bool sg_worker_submit(sg_job job) {
  uint32_t ticket;
  const char *path;
  if (job == SG_JOB_VIEWS) {
    path = sg_flow_views_path(bound_flow);
    if (strlen(path) > SG_HUB_VIEWS_PATH_MAX) return false;
    xSemaphoreTake(lock, portMAX_DELAY);
    ticket = sg_lane_submit(&views.lane, now_ms(), SG_HUBVIEWS_TIMEOUT_S * 1000u);
    if (ticket) {
      /* The lane is idle: no call is running, these buffers are the loop's to fill. */
      views.ticket = ticket;
      snprintf(views.device_id, sizeof views.device_id, "%s", sg_flow_device_id(bound_flow));
      snprintf(views.path, sizeof views.path, "%s", path);
    }
    xSemaphoreGive(lock);
    if (!ticket) return false;
    xTaskNotifyGive(views_task);
    return true;
  }
  if (job != SG_JOB_ENROLL && job != SG_JOB_STATUS && job != SG_JOB_CLOCK) return false;
  xSemaphoreTake(lock, portMAX_DELAY);
  /* Bounded (SG_HUB_LANE_BOUND_MS): a request the hub keeps open, a reply it trickles, ends for the flow as failed. */
  ticket = sg_lane_submit(&hub.lane, now_ms(), SG_HUB_LANE_BOUND_MS);
  if (ticket) {
    hub.ticket = ticket;
    hub.job = job;
    hub.clock_ok = 0;
    snprintf(hub.code, sizeof hub.code, "%s", job == SG_JOB_ENROLL ? sg_flow_code(bound_flow) : "");
    snprintf(hub.device_id, sizeof hub.device_id, "%s", sg_flow_device_id(bound_flow));
  }
  xSemaphoreGive(lock);
  if (!ticket) return false;
  xTaskNotifyGive(hub_task);
  return true;
}

sg_job sg_worker_take(void) {
  sg_job job = SG_JOB_NONE;
  uint64_t now = now_ms();
  xSemaphoreTake(lock, portMAX_DELAY);
  hub_gave_up = false;
  switch (sg_lane_take(&hub.lane, now)) {
    case SG_LANE_ANSWER: job = hub.job; break;
    case SG_LANE_GAVE_UP:
      job = hub.job;
      hub_gave_up = true;
      break;
    case SG_LANE_NOTHING: break;
  }
  if (job == SG_JOB_NONE) {
    sg_lane_taken taken = sg_lane_take(&views.lane, now);
    if (taken != SG_LANE_NOTHING) {
      job = SG_JOB_VIEWS;
      views_gave_up = taken == SG_LANE_GAVE_UP;
    }
  }
  xSemaphoreGive(lock);
  if (job == SG_JOB_VIEWS && views_gave_up) ESP_LOGW(TAG, "views: no answer within %u s, given up", (unsigned)SG_HUBVIEWS_TIMEOUT_S);
  if (hub_gave_up) ESP_LOGW(TAG, "hub: no answer within %u s, given up", (unsigned)(SG_HUB_LANE_BOUND_MS / 1000u));
  return job;
}

void sg_worker_result(sg_job job, sg_flow_result *out) {
  memset(out, 0, sizeof *out);
  /* Given up on: the request failed (the flow backs off as for no network). The buffers belong to the call that is
   * still running. */
  if (job != SG_JOB_VIEWS && hub_gave_up) return;
  out->ok = 1;
  switch (job) {
    case SG_JOB_ENROLL: out->enroll = &hub.enroll; break;
    case SG_JOB_STATUS: out->status = &hub.status; break;
    case SG_JOB_CLOCK: out->ok = hub.clock_ok; break;
    /* Given up on: the request did not get through. The buffers belong to the call that is still running. */
    case SG_JOB_VIEWS: out->views = views_gave_up ? NULL : &views.reply; break;
    default: break;
  }
}

void sg_worker_wipe(sg_job job) {
  if (job == SG_JOB_VIEWS) {
    if (!views_gave_up) {
      /* Taken in time: the lane is idle and its task waits for a request; the buffers are the loop's. */
      sg_wipe(views.body, sizeof views.body);
      sg_wipe(&views.reply, sizeof views.reply);
    }
    views_gave_up = false;
    return;
  }
  if (hub_gave_up) {
    /* The late call's task wipes them when it returns. */
    hub_gave_up = false;
    return;
  }
  sg_wipe(hub.enroll_body, sizeof hub.enroll_body);
  sg_wipe(hub.status_body, sizeof hub.status_body);
  sg_wipe(&hub.enroll, sizeof hub.enroll);
  sg_wipe(&hub.status, sizeof hub.status);
}

bool sg_worker_waiting(void) {
  bool waiting;
  xSemaphoreTake(lock, portMAX_DELAY);
  waiting = sg_lane_waiting(&hub.lane) || sg_lane_waiting(&views.lane);
  xSemaphoreGive(lock);
  return waiting;
}

bool sg_worker_running(void) {
  bool running;
  xSemaphoreTake(lock, portMAX_DELAY);
  running = sg_lane_running(&hub.lane) || sg_lane_running(&views.lane);
  xSemaphoreGive(lock);
  return running;
}

unsigned sg_worker_stack_left(void) {
  UBaseType_t a = uxTaskGetStackHighWaterMark(hub_task), b = uxTaskGetStackHighWaterMark(views_task);
  return (unsigned)(a < b ? a : b);
}
