/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A display on the kernel's mode-setting interface: two buffers in memory, one on the screen and one drawn into.
 * A frame is shown when it is whole: the kernel is asked to flip to the finished buffer at the screen's next refresh,
 * and drawing waits for that flip before it touches the other buffer (display_flip.h says which buffer is where).
 * A loop that must take an old status off the screen within its time cannot be held up by its own display: a wait
 * for a flip ends after 100 ms, and a screen that refuses a flip, or does not answer one in time, is no longer asked:
 * from then on frames reach the buffer on the screen as with one buffer: LVGL draws every other one there, and the
 * rest are copied there when finished. A change can then be seen while it is drawn.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include "display_flip.h"
#include "ui.h"

#define FLIP_WAIT_MS 100
/* A flip out this long, with its event never read, is taken as one the kernel will not send (sg_flip_lost): about
 * sixty refreshes of an ordinary screen. Until then the presentation check waits for it on every turn. */
#define FLIP_LOST_MS 1000
#define MAX_CLIPS 16

typedef struct {
  uint32_t fb, handle;
  uint8_t *map;
} drm_buf;

typedef struct {
  int fd;
  uint32_t crtc, connector, pitch;
  drm_buf buf[2];
  size_t size;
  drmModeCrtc *saved;
  sg_flip flip;
  /* What was drawn in the frame being finished, for a driver that copies the buffer to its panel. */
  drmModeClip clips[MAX_CLIPS];
  int clip_count, clip_all;
} drm_out;

static drm_out out = {-1, 0, 0, 0, {{0, 0, NULL}, {0, 0, NULL}}, 0, NULL, {1, -1, 0, 0, 0, 0, 0, 0, -1, 0}, {{0, 0, 0, 0}}, 0, 0};
/* The buffers are blanked from a second thread and drawn, shown and given back from the first: never both at once.
 * Only the wait for a flip is outside the lock, so a blank never waits for the screen. */
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;
/* The two buffers as LVGL knows them: a mapping starts on a page, so each picture starts where its buffer does. */
static lv_draw_buf_t draw_buf[2];
static int said_flipping, said_slow;
/* When the flip out was asked for (under the lock), on now_ms's clock. */
static uint64_t flip_asked_ms;

static void black_both(void);

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Called from drmHandleEvent, under the lock: the kernel shows the buffer named in `data`. */
static void flipped(int fd, unsigned int sequence, unsigned int sec, unsigned int usec, void *data) {
  (void)fd;
  (void)sequence;
  (void)sec;
  (void)usec;
  sg_flip_arrived(&out.flip, (int)(uintptr_t)data - 1);
  if (!said_flipping && !out.flip.copying) {
    said_flipping = 1;
    fprintf(stderr, "sg: frames are shown by page flip\n");
  }
}

/* Handles what the kernel has to say, waiting for it at most `wait_ms`. 1 when something was handled, 0 when nothing
 * came (or a signal came first), -1 when the screen answered with an error: that ends a wait instead of repeating it. */
static int take_events(int wait_ms) {
  struct pollfd p;
  drmEventContext ev;
  int r;
  if (out.fd < 0) return -1;
  p.fd = out.fd;
  p.events = POLLIN;
  p.revents = 0;
  r = poll(&p, 1, wait_ms);
  if (r < 0) return errno == EINTR ? 0 : -1;
  if (r == 0) return 0;
  if (!(p.revents & POLLIN)) return -1;
  memset(&ev, 0, sizeof ev);
  ev.version = 2;
  ev.page_flip_handler = flipped;
  pthread_mutex_lock(&out_lock);
  r = drmHandleEvent(out.fd, &ev);
  pthread_mutex_unlock(&out_lock);
  return r == 0 ? 1 : -1;
}

static int must_wait(void) {
  int w;
  pthread_mutex_lock(&out_lock);
  w = out.fd >= 0 && sg_flip_must_wait(&out.flip);
  pthread_mutex_unlock(&out_lock);
  return w;
}

/* Until the flip that was asked for is on the screen, for 100 ms at most: 1 when it is (or none was out), 0 when the
 * wait ran out or the events could not be read. A flip still missing when the next frame is finished ends flipping.
 * Whether a screen is presented is not this answer but the serial of the frame on the glass (sg_flip_presented). */
static int wait_for_flip(void) {
  uint64_t until = now_ms() + FLIP_WAIT_MS;
  while (must_wait()) {
    uint64_t now = now_ms();
    if (now >= until) {
      if (!said_slow) {
        said_slow = 1;
        fprintf(stderr, "sg: a page flip took longer than %d ms\n", FLIP_WAIT_MS);
      }
      return 0;
    }
    if (take_events((int)(until - now)) < 0) return 0;
  }
  return 1;
}

/* LVGL calls it before it touches a buffer again (the flush-wait callback). */
static void flush_wait(lv_display_t *disp) {
  (void)disp;
  (void)wait_for_flip();
}

/* Tells a driver that copies a buffer to its panel which part changed; one that scans it out directly answers "not
 * supported", which is as good. Under the lock. */
static void tell_changed(int i, int all) {
  if (out.fd < 0 || !out.buf[i].fb) return;
  if (all || out.clip_all || out.clip_count == 0) (void)drmModeDirtyFB(out.fd, out.buf[i].fb, NULL, 0);
  else (void)drmModeDirtyFB(out.fd, out.buf[i].fb, out.clips, (uint32_t)out.clip_count);
}

/* The finished frame in buffer `from` onto buffer `to`: all of it, or only what was drawn. Under the lock. */
static void copy_frame(int from, int to, int all) {
  const uint8_t *s = out.buf[from].map;
  uint8_t *d = out.buf[to].map;
  int c;
  if (all || out.clip_all) {
    memcpy(d, s, out.size);
    return;
  }
  for (c = 0; c < out.clip_count; c++) {
    size_t x = (size_t)out.clips[c].x1 * 4u, n = (size_t)(out.clips[c].x2 - out.clips[c].x1) * 4u;
    uint32_t y;
    for (y = out.clips[c].y1; y < out.clips[c].y2; y++) memcpy(d + (size_t)y * out.pitch + x, s + (size_t)y * out.pitch + x, n);
  }
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  int done = -1, copying_before, all;
  sg_show show;
  if (out.clip_count < MAX_CLIPS) {
    drmModeClip clip = {(uint16_t)area->x1, (uint16_t)area->y1, (uint16_t)(area->x2 + 1), (uint16_t)(area->y2 + 1)};
    out.clips[out.clip_count++] = clip;
  } else {
    out.clip_all = 1;
  }
  /* In direct mode with two buffers LVGL hands over each part it drew, all in the same buffer (`px` is its start);
   * only the last part finishes the frame. */
  if (!lv_display_flush_is_last(disp)) {
    lv_display_flush_ready(disp);
    return;
  }
  if (out.fd >= 0 && px == draw_buf[0].data && px == out.buf[0].map) done = 0;
  else if (out.fd >= 0 && px == draw_buf[1].data && px == out.buf[1].map) done = 1;
  if (done < 0) {
    out.clip_count = out.clip_all = 0;
    lv_display_flush_ready(disp);
    return;
  }
  /* A flip that arrived since the last wait is taken first; nothing is waited for here. */
  (void)take_events(0);
  pthread_mutex_lock(&out_lock);
  copying_before = out.flip.copying;
  show = sg_flip_frame(&out.flip, done);
  if (!copying_before && out.flip.copying)
    fprintf(stderr, "sg: a page flip was not seen in time; finished frames are copied onto the screen from now on\n");
  if (show == SG_SHOW_FLIP) {
    int ok = drmModePageFlip(out.fd, out.crtc, out.buf[done].fb, DRM_MODE_PAGE_FLIP_EVENT, (void *)(uintptr_t)(done + 1)) == 0;
    if (!ok) fprintf(stderr, "sg: the screen refused a page flip (%s); finished frames are copied onto it from now on\n", strerror(errno));
    show = sg_flip_asked(&out.flip, done, ok);
    if (ok) flip_asked_ms = now_ms();
  }
  all = out.flip.copy_all;
  if (show == SG_SHOW_DROP) {
    /* Begun before a blank, or only part of a screen on black: not shown. Drawn on the glass itself, it is taken
     * off again. The whole screen is drawn anew next (sg_backend_drm_redrawn). */
    black_both();
  } else if (show == SG_SHOW_COPY) {
    copy_frame(done, out.flip.shown, all);
    sg_flip_copied(&out.flip);
    tell_changed(out.flip.shown, all);
  } else if (show == SG_SHOW_SYNC) {
    /* Drawn on the screen itself while a flip given up on may still put the other buffer there: the frame goes into
     * that buffer too, whole, so that it is on the screen whichever buffer shows. */
    const int other = out.flip.late;
    copy_frame(done, other, 1);
    sg_flip_copied(&out.flip);
    tell_changed(done, 0);
    tell_changed(other, 1);
  } else {
    /* The finished buffer is on the screen, or soon will be. */
    tell_changed(done, 0);
  }
  pthread_mutex_unlock(&out_lock);
  out.clip_count = out.clip_all = 0;
  /* A flip asked for is ready when it is seen: wait_for_flip. Otherwise the frame is on the screen now. */
  if (show != SG_SHOW_FLIPPED) lv_display_flush_ready(disp);
}

/* The first card that can set a mode and has a screen plugged in. */
static int open_card(drmModeRes **res_out, drmModeConnector **conn_out) {
  int n;
  for (n = 0; n < 8; n++) {
    char path[32];
    drmModeRes *res;
    int fd, i;
    snprintf(path, sizeof path, "/dev/dri/card%d", n);
    fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) continue;
    res = drmModeGetResources(fd);
    if (res) {
      for (i = 0; i < res->count_connectors; i++) {
        drmModeConnector *conn = drmModeGetConnector(fd, res->connectors[i]);
        if (conn && conn->connection == DRM_MODE_CONNECTED && conn->count_modes > 0) {
          *res_out = res;
          *conn_out = conn;
          return fd;
        }
        if (conn) drmModeFreeConnector(conn);
      }
      drmModeFreeResources(res);
    }
    close(fd);
  }
  return -1;
}

/* One buffer the size of the screen, black, in memory this program can draw into. 0 when it was made. */
static int make_buffer(drm_buf *b, const drmModeModeInfo *mode) {
  struct drm_mode_create_dumb create;
  struct drm_mode_map_dumb map;
  void *m;
  memset(&create, 0, sizeof create);
  create.width = mode->hdisplay;
  create.height = mode->vdisplay;
  create.bpp = 32;
  if (drmIoctl(out.fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) return -1;
  b->handle = create.handle;
  /* The two must be alike: a frame is copied from one to the other line by line. */
  if (out.size && (create.size != out.size || create.pitch != out.pitch)) return -1;
  out.size = create.size;
  out.pitch = create.pitch;
  if (drmModeAddFB(out.fd, mode->hdisplay, mode->vdisplay, 24, 32, create.pitch, create.handle, &b->fb) != 0) return -1;
  memset(&map, 0, sizeof map);
  map.handle = create.handle;
  if (drmIoctl(out.fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) return -1;
  m = mmap(NULL, out.size, PROT_READ | PROT_WRITE, MAP_SHARED, out.fd, (off_t)map.offset);
  if (m == MAP_FAILED) return -1;
  b->map = m;
  memset(b->map, 0, out.size);
  return 0;
}

lv_display_t *sg_backend_drm(void) {
  drmModeRes *res = NULL;
  drmModeConnector *conn = NULL;
  drmModeEncoder *enc = NULL;
  drmModeModeInfo mode;
  lv_display_t *disp, *created = NULL;
  uint64_t has_dumb = 0;
  int i, fd = open_card(&res, &conn);
  if (fd < 0) return NULL;
  out.fd = fd;
  out.connector = conn->connector_id;
  /* The mode the screen prefers; its first one when it names none. */
  mode = conn->modes[0];
  for (i = 0; i < conn->count_modes; i++) if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) { mode = conn->modes[i]; break; }
  /* The controller the connector is already on, else the first one its encoders can use. */
  if (conn->encoder_id) enc = drmModeGetEncoder(fd, conn->encoder_id);
  if (enc && enc->crtc_id) out.crtc = enc->crtc_id;
  if (enc) drmModeFreeEncoder(enc);
  for (i = 0; !out.crtc && i < conn->count_encoders; i++) {
    int c;
    enc = drmModeGetEncoder(fd, conn->encoders[i]);
    if (!enc) continue;
    for (c = 0; c < res->count_crtcs; c++) if (enc->possible_crtcs & (1u << c)) { out.crtc = res->crtcs[c]; break; }
    drmModeFreeEncoder(enc);
  }
  drmModeFreeConnector(conn);
  drmModeFreeResources(res);
  if (!out.crtc || drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &has_dumb) != 0 || !has_dumb) goto fail;
  if (make_buffer(&out.buf[0], &mode) != 0 || make_buffer(&out.buf[1], &mode) != 0) goto fail;
  out.saved = drmModeGetCrtc(fd, out.crtc);
  /* The screen starts on buffer 1, black; the first frame is drawn in buffer 0. Fails when another program holds
   * the screen. */
  if (drmModeSetCrtc(fd, out.crtc, out.buf[1].fb, 0, 0, &out.connector, 1, &mode) != 0) goto fail;
  sg_flip_init(&out.flip, 1);

  disp = lv_display_create(mode.hdisplay, mode.vdisplay);
  if (!disp) goto fail;
  created = disp;
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
  /* LVGL draws in the buffer that is not on the screen and keeps the two alike: before a frame it copies into that
   * buffer what the frame before changed. A line of a buffer may be longer than the picture is wide: LVGL is told the
   * buffers as they are. */
  for (i = 0; i < 2; i++)
    if (lv_draw_buf_init(&draw_buf[i], mode.hdisplay, mode.vdisplay, LV_COLOR_FORMAT_XRGB8888, out.pitch, out.buf[i].map, (uint32_t)out.size) != LV_RESULT_OK) goto fail;
  lv_display_set_draw_buffers(disp, &draw_buf[0], &draw_buf[1]);
  lv_display_set_render_mode(disp, LV_DISPLAY_RENDER_MODE_DIRECT);
  lv_display_set_flush_cb(disp, flush);
  lv_display_set_flush_wait_cb(disp, flush_wait);
  fprintf(stderr, "sg: display %ux%u, two buffers\n", (unsigned)mode.hdisplay, (unsigned)mode.vdisplay);
  return disp;

fail:
  fprintf(stderr, "sg: the display could not be set up: %s\n", strerror(errno));
  if (created) lv_display_delete(created); /* before its buffers go */
  sg_backend_drm_close();
  return NULL;
}

/* Both buffers black, whichever is on the screen and whichever a flip is on its way to. Under the lock. */
static void black_both(void) {
  int i;
  for (i = 0; i < 2; i++) {
    if (!out.buf[i].map) continue;
    memset(out.buf[i].map, 0, out.size);
    /* A driver that copies the buffer to its panel is told that all of it changed. */
    if (out.fd >= 0 && out.buf[i].fb) (void)drmModeDirtyFB(out.fd, out.buf[i].fb, NULL, 0);
  }
}

void sg_backend_drm_blank(void) {
  pthread_mutex_lock(&out_lock);
  black_both();
  sg_flip_blanked(&out.flip);
  pthread_mutex_unlock(&out_lock);
}

void sg_backend_drm_redrawn(void) {
  pthread_mutex_lock(&out_lock);
  sg_flip_redrawn(&out.flip);
  pthread_mutex_unlock(&out_lock);
}

uint64_t sg_backend_drm_next_frame(void) {
  uint64_t n;
  pthread_mutex_lock(&out_lock);
  n = out.flip.serial + 1;
  pthread_mutex_unlock(&out_lock);
  return n;
}

/* A flip out, whether or not drawing still flips. */
static int flip_out(void) {
  int o;
  pthread_mutex_lock(&out_lock);
  o = out.fd >= 0 && out.flip.pending >= 0;
  pthread_mutex_unlock(&out_lock);
  return o;
}

/* Gives up on a flip out for FLIP_LOST_MS (sg_flip_lost). Under the lock. 1 when it did. */
static int give_up_if_lost(void) {
  int copying_before;
  if (out.fd < 0 || out.flip.pending < 0 || now_ms() - flip_asked_ms < FLIP_LOST_MS) return 0;
  copying_before = out.flip.copying;
  sg_flip_lost(&out.flip);
  /* Said once: a frame finished meanwhile may have ended flipping already (flush). */
  if (!copying_before)
    fprintf(stderr, "sg: a page flip was not seen in %d ms; finished frames are copied onto the screen from now on\n", FLIP_LOST_MS);
  return 1;
}

int sg_backend_drm_presented(uint64_t want) {
  int p;
  uint64_t until = now_ms() + FLIP_WAIT_MS;
  /* A flip out is waited for (100 ms at most), and its event read, even once drawing copies and no longer waits for
   * it (wait_for_flip would not): it may be the one that shows `want`, and on a screen that stands still nothing
   * else would ever read it. Called on every turn until presented, so a flip later than this wait is read on a later
   * turn: 0 is never answered for good while the kernel still owes the flip's event. */
  while (flip_out()) {
    uint64_t now = now_ms();
    if (now >= until || take_events((int)(until - now)) < 0) break;
  }
  pthread_mutex_lock(&out_lock);
  /* A flip whose event never came: given up on, so a frame drawn again is copied and presents the screen. Its
   * answer is -1 below: that frame must be drawn. */
  (void)give_up_if_lost();
  /* No screen: nothing to wait for. */
  p = out.fd < 0 ? 1 : sg_flip_presented(&out.flip, want);
  pthread_mutex_unlock(&out_lock);
  return p;
}

int sg_backend_drm_tend(void) {
  int r = 0;
  if (out.fd < 0) return 0;
  /* Everything the kernel has queued, none of it waited for. */
  while (take_events(0) > 0) {
  }
  pthread_mutex_lock(&out_lock);
  if (sg_flip_take_revoked(&out.flip)) r |= SG_DRM_LATE_FLIP;
  if (give_up_if_lost()) r |= SG_DRM_GAVE_UP;
  pthread_mutex_unlock(&out_lock);
  if (r & SG_DRM_LATE_FLIP) fprintf(stderr, "sg: a page flip given up on came after all; the screen is drawn again\n");
  return r;
}

void sg_backend_drm_close(void) {
  int i;
  /* A flip on its way is let finish first (100 ms at most), so the screen is not given back under it. */
  (void)wait_for_flip();
  pthread_mutex_lock(&out_lock);
  if (out.fd < 0) {
    pthread_mutex_unlock(&out_lock);
    return;
  }
  /* Black first: nothing of the company stays on the glass after the program, whatever shows next. */
  black_both();
  if (out.saved) {
    (void)drmModeSetCrtc(out.fd, out.saved->crtc_id, out.saved->buffer_id, out.saved->x, out.saved->y, &out.connector, 1, &out.saved->mode);
    drmModeFreeCrtc(out.saved);
    out.saved = NULL;
  }
  for (i = 0; i < 2; i++) {
    drm_buf *b = &out.buf[i];
    if (b->map) munmap(b->map, out.size);
    if (b->fb) drmModeRmFB(out.fd, b->fb);
    if (b->handle) {
      struct drm_mode_destroy_dumb destroy = {b->handle};
      (void)drmIoctl(out.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
    b->map = NULL;
    b->fb = b->handle = 0;
  }
  close(out.fd);
  out.fd = -1;
  out.crtc = 0;
  out.size = 0;
  out.pitch = 0;
  sg_flip_init(&out.flip, 1);
  pthread_mutex_unlock(&out_lock);
}
