/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A display on the kernel's mode-setting interface. LVGL draws in a buffer in ordinary memory; the screen has two
 * buffers of its own, one on the glass and one not. A frame is shown when it is whole: the finished frame is copied
 * into the screen buffer that is not on the glass (only what that buffer lacks), and the kernel is asked to flip to
 * it at the screen's next refresh. display_flip.h says which buffer is where and what each lacks.
 * The screen's buffers are mapped for writing, not reading: the kernel maps them so that writes are combined and
 * reads are slow. Drawing reads what it draws over, and keeping two screen buffers alike reads one of them: both
 * happen in ordinary memory here, and the screen's buffers are only written, once a frame.
 * A loop that must take an old status off the screen within its time cannot be held up by its own display: a frame
 * waits for the previous flip at most 100 ms, and a screen that refuses a flip, or does not answer one before the
 * next frame is finished, is no longer asked: from then on finished frames are copied onto the buffer on the glass,
 * and a change can be seen while it is copied.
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
#define MAX_CLIPS 16
#define REPORT_AFTER_MS 60000u

typedef struct {
  uint32_t fb, handle;
  uint8_t *map;
} drm_buf;

typedef struct {
  int fd;
  uint32_t crtc, connector, pitch;
  drm_buf buf[2];
  size_t size;
  /* The buffer LVGL draws in: ordinary memory, the screen buffers' size and line length. */
  uint8_t *frame;
  drmModeCrtc *saved;
  sg_flip flip;
  /* What each screen buffer lacks of the frame in `frame`. */
  sg_damage lack[2];
  /* What was drawn in the frame being finished. */
  sg_rect clips[MAX_CLIPS];
  int clip_count, clip_all;
  /* Said after the lock is let go: a log that stalls must not stall a blank behind it. */
  int say_flipping, say_late, say_refused, refused_errno;
  /* The first minute, said once. */
  uint64_t started_ms, asked_ms;
  uint32_t copied, flipped, longest_wait_ms, longest_flip_ms;
  int reported;
} drm_out;

static drm_out out = {.fd = -1, .flip = {1, -1, 0}};
/* The screen buffers are blanked from a second thread and written, shown and given back from the first: never both
 * at once. Only a wait for a flip is outside the lock, so a blank never waits for the screen. The drawing buffer is
 * made before the second thread starts and freed only under the lock; LVGL draws in it without the lock, so a blank
 * that lands while the first thread draws leaves that one frame torn (black where the blank came after the drawing),
 * never anything from before the blank. The counters belong to the first thread alone. */
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;
static lv_draw_buf_t draw_buf;
static int said_flipping, said_slow;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* What the locked parts found worth saying. Called by the first thread, without the lock. */
static void speak(void) {
  if (out.say_flipping) {
    out.say_flipping = 0;
    fprintf(stderr, "sg: frames are shown by page flip\n");
  }
  if (out.say_late) {
    out.say_late = 0;
    fprintf(stderr, "sg: a page flip was not seen in time; finished frames are copied onto the screen from now on\n");
  }
  if (out.say_refused) {
    out.say_refused = 0;
    fprintf(stderr, "sg: the screen refused a page flip (%s); finished frames are copied onto it from now on\n", strerror(out.refused_errno));
  }
}

/* Tells a driver that copies a buffer to its panel which part changed; one that scans it out directly answers "not
 * supported", which is as good. Under the lock. */
static void tell_changed(int b, const sg_damage *d) {
  drmModeClip clips[SG_DAMAGE_MAX];
  int c;
  if (out.fd < 0 || !out.buf[b].fb) return;
  if (d->all || d->count == 0) {
    (void)drmModeDirtyFB(out.fd, out.buf[b].fb, NULL, 0);
    return;
  }
  for (c = 0; c < d->count; c++) {
    clips[c].x1 = d->r[c].x1;
    clips[c].y1 = d->r[c].y1;
    clips[c].x2 = d->r[c].x2;
    clips[c].y2 = d->r[c].y2;
  }
  (void)drmModeDirtyFB(out.fd, out.buf[b].fb, clips, (uint32_t)d->count);
}

/* Screen buffer `b` gets what it lacks of the frame: written, never read. Under the lock. */
static void bring_up_to_date(int b) {
  sg_damage *d = &out.lack[b];
  uint8_t *dst = out.buf[b].map;
  int c;
  if (!dst || !out.frame) return;
  if (d->all) {
    memcpy(dst, out.frame, out.size);
  } else {
    for (c = 0; c < d->count; c++) {
      size_t x = (size_t)d->r[c].x1 * 4u, n = (size_t)(d->r[c].x2 - d->r[c].x1) * 4u;
      uint32_t y;
      for (y = d->r[c].y1; y < d->r[c].y2; y++) memcpy(dst + (size_t)y * out.pitch + x, out.frame + (size_t)y * out.pitch + x, n);
    }
  }
  tell_changed(b, d);
  sg_damage_clear(d);
}

/* Called from drmHandleEvent, under the lock: the kernel shows the buffer named in `data`. */
static void flipped(int fd, unsigned int sequence, unsigned int sec, unsigned int usec, void *data) {
  int b = (int)(uintptr_t)data - 1;
  (void)fd;
  (void)sequence;
  (void)sec;
  (void)usec;
  if (b < 0 || b > 1) return;
  if (out.flip.pending == b) {
    uint32_t took = (uint32_t)(now_ms() - out.asked_ms);
    if (took > out.longest_flip_ms) out.longest_flip_ms = took;
  }
  out.flipped++;
  /* A flip that arrives after copying began shows the buffer frames were no longer copied into: it gets them now,
   * not with the next frame, which on a still screen may not come for a long time. */
  if (sg_flip_arrived(&out.flip, b)) bring_up_to_date(b);
  if (!said_flipping && !out.flip.copying) {
    said_flipping = 1;
    out.say_flipping = 1;
  }
}

/* Handles what the kernel has to say, waiting for it at most `wait_ms`. 1 when something was handled, 0 when nothing
 * came (or a signal came first: the caller reads again within its time), -1 when the screen answered with an error:
 * that ends a wait instead of repeating it. Only the first thread calls it: a late flip writes the drawing buffer's
 * frame onto the glass, and that frame is whole only between the first thread's frames. */
static int take_events(int wait_ms) {
  struct pollfd p;
  drmEventContext ev;
  int r, err;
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
  errno = 0;
  r = drmHandleEvent(out.fd, &ev);
  err = errno;
  pthread_mutex_unlock(&out_lock);
  speak();
  switch (sg_flip_events(r, err)) {
  case SG_EVENTS_TAKEN:
    return 1;
  case SG_EVENTS_AGAIN:
    return 0;
  default:
    return -1;
  }
}

static int must_wait(int outstanding) {
  int w;
  pthread_mutex_lock(&out_lock);
  w = out.fd >= 0 && (outstanding ? sg_flip_outstanding(&out.flip) : sg_flip_must_wait(&out.flip));
  pthread_mutex_unlock(&out_lock);
  return w;
}

/* Until the flip that was asked for is on the screen, for 100 ms at most; how long that was. A frame waits for it
 * before it writes a screen buffer (`outstanding` 0: only while flipping); the end of the program waits for any
 * flip never seen (1). A flip still missing when the next frame is finished ends flipping. */
static uint32_t wait_for_flip(int outstanding) {
  uint64_t began = now_ms(), until = began + FLIP_WAIT_MS;
  while (must_wait(outstanding)) {
    uint64_t now = now_ms();
    if (now >= until) {
      if (!said_slow) {
        said_slow = 1;
        fprintf(stderr, "sg: a page flip took longer than %d ms\n", FLIP_WAIT_MS);
      }
      break;
    }
    if (take_events((int)(until - now)) < 0) break;
  }
  return (uint32_t)(now_ms() - began);
}

/* Once, a minute after the start: how many frames reached the glass and how long flips took, for whoever looks at
 * the log of a device. Nothing is logged for each frame. */
static void report_first_minute(void) {
  if (out.reported || now_ms() - out.started_ms < REPORT_AFTER_MS) return;
  out.reported = 1;
  fprintf(stderr, "sg: in its first minute the display showed %u frames (%u by page flip, %u copied); a frame waited at most %u ms for a flip, a flip took at most %u ms\n",
          (unsigned)(out.flipped + out.copied), (unsigned)out.flipped, (unsigned)out.copied, (unsigned)out.longest_wait_ms, (unsigned)out.longest_flip_ms);
}

/* Before each refresh, drawn or not: a flip that arrived is taken (a late one is caught up on a still screen too). */
static void before_refresh(lv_event_t *e) {
  (void)e;
  (void)take_events(0);
  report_first_minute();
}

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  int i, copying_before, target;
  uint32_t waited;
  sg_show show;
  if (out.clip_count < MAX_CLIPS) {
    sg_rect clip = {(uint16_t)area->x1, (uint16_t)area->y1, (uint16_t)(area->x2 + 1), (uint16_t)(area->y2 + 1)};
    out.clips[out.clip_count++] = clip;
  } else {
    out.clip_all = 1;
  }
  /* In direct mode LVGL hands over each part it drew in the drawing buffer (`px` is its start); only the last part
   * finishes the frame. */
  if (!lv_display_flush_is_last(disp)) {
    lv_display_flush_ready(disp);
    return;
  }
  if (out.fd < 0 || px != out.frame) {
    out.clip_count = out.clip_all = 0;
    lv_display_flush_ready(disp);
    return;
  }
  /* What this frame drew, both screen buffers lack. */
  pthread_mutex_lock(&out_lock);
  for (i = 0; i < 2; i++) {
    int c;
    if (out.clip_all) sg_damage_all(&out.lack[i]);
    for (c = 0; c < out.clip_count; c++) sg_damage_add(&out.lack[i], out.clips[c]);
  }
  pthread_mutex_unlock(&out_lock);
  out.clip_count = out.clip_all = 0;
  /* The flip asked for a frame ago has normally long arrived; a late one during copying is taken here too. */
  waited = wait_for_flip(0);
  if (waited > out.longest_wait_ms) out.longest_wait_ms = waited;
  (void)take_events(0);

  pthread_mutex_lock(&out_lock);
  copying_before = out.flip.copying;
  show = sg_flip_frame(&out.flip);
  if (!copying_before && out.flip.copying) out.say_late = 1;
  target = sg_flip_target(&out.flip);
  bring_up_to_date(target);
  if (show == SG_SHOW_FLIP) {
    int ok = drmModePageFlip(out.fd, out.crtc, out.buf[target].fb, DRM_MODE_PAGE_FLIP_EVENT, (void *)(uintptr_t)(target + 1)) == 0;
    if (ok) {
      out.asked_ms = now_ms();
    } else {
      out.refused_errno = errno;
      out.say_refused = 1;
    }
    show = sg_flip_asked(&out.flip, target, ok);
    if (show == SG_SHOW_COPY) bring_up_to_date(sg_flip_target(&out.flip));
  }
  if (show == SG_SHOW_COPY) out.copied++;
  pthread_mutex_unlock(&out_lock);
  speak();
  /* The drawing buffer may be drawn in again at once: the frame is in a screen buffer now. */
  lv_display_flush_ready(disp);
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

/* One buffer the size of the screen, black, in memory this program can write. 0 when it was made. */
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
  /* The two must be alike: the drawing buffer is copied into either line by line. */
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
  void *frame = NULL;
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
  /* The drawing buffer, black, on a page of its own. */
  if (posix_memalign(&frame, 4096, out.size) != 0) {
    errno = ENOMEM;
    goto fail;
  }
  out.frame = frame;
  memset(out.frame, 0, out.size);
  out.saved = drmModeGetCrtc(fd, out.crtc);
  /* The screen starts on buffer 1, black; the first frame goes into buffer 0. Fails when another program holds the
   * screen. */
  if (drmModeSetCrtc(fd, out.crtc, out.buf[1].fb, 0, 0, &out.connector, 1, &mode) != 0) goto fail;
  sg_flip_init(&out.flip, 1);
  sg_damage_all(&out.lack[0]);
  sg_damage_all(&out.lack[1]);

  disp = lv_display_create(mode.hdisplay, mode.vdisplay);
  if (!disp) goto fail;
  created = disp;
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
  /* One buffer, drawn in where things changed and kept whole: LVGL never waits for the screen and never touches its
   * buffers. Its lines are as long as the screen buffers' lines, so a frame is copied as it lies. */
  if (lv_draw_buf_init(&draw_buf, mode.hdisplay, mode.vdisplay, LV_COLOR_FORMAT_XRGB8888, out.pitch, out.frame, (uint32_t)out.size) != LV_RESULT_OK) goto fail;
  lv_display_set_draw_buffers(disp, &draw_buf, NULL);
  lv_display_set_render_mode(disp, LV_DISPLAY_RENDER_MODE_DIRECT);
  lv_display_set_flush_cb(disp, flush);
  lv_display_add_event_cb(disp, before_refresh, LV_EVENT_REFR_START, NULL);
  out.started_ms = now_ms();
  fprintf(stderr, "sg: display %ux%u, two buffers\n", (unsigned)mode.hdisplay, (unsigned)mode.vdisplay);
  return disp;

fail:
  fprintf(stderr, "sg: the display could not be set up: %s\n", strerror(errno));
  if (created) lv_display_delete(created); /* before its buffer goes */
  sg_backend_drm_close();
  return NULL;
}

/* Both screen buffers black, whichever is on the glass and whichever a flip is on its way to, and the drawing buffer
 * too: the frame kept there is what a blank removes, and a later copy or a late flip would bring it back. What is
 * drawn after the blank shows over black. Under the lock. */
static void black_both(void) {
  int i;
  for (i = 0; i < 2; i++) {
    if (!out.buf[i].map) continue;
    memset(out.buf[i].map, 0, out.size);
    /* A driver that copies the buffer to its panel is told that all of it changed. */
    if (out.fd >= 0 && out.buf[i].fb) (void)drmModeDirtyFB(out.fd, out.buf[i].fb, NULL, 0);
  }
  sg_flip_blank(out.lack, out.frame, out.frame ? out.size : 0);
}

void sg_backend_drm_blank(void) {
  pthread_mutex_lock(&out_lock);
  black_both();
  pthread_mutex_unlock(&out_lock);
}

void sg_backend_drm_close(void) {
  int i, fd, give_back;
  /* A flip on its way is let finish first (100 ms at most), so the screen is not given back under it. */
  (void)wait_for_flip(1);
  pthread_mutex_lock(&out_lock);
  if (out.fd < 0) {
    pthread_mutex_unlock(&out_lock);
    return;
  }
  /* Black first: nothing of the company stays on the glass after the program, whatever shows next. */
  black_both();
  /* A flip never seen holds the screen's controller: on a driver that commits changes in one piece, setting the
   * controller back or taking a buffer off it waits for that flip, up to the kernel's own 10 s. The screen is then
   * left as it is, black, and the kernel takes the buffers back when the file is closed; that can still wait as
   * long, inside the kernel, and no program can shorten it. */
  give_back = !sg_flip_outstanding(&out.flip);
  if (out.saved) {
    if (give_back) (void)drmModeSetCrtc(out.fd, out.saved->crtc_id, out.saved->buffer_id, out.saved->x, out.saved->y, &out.connector, 1, &out.saved->mode);
    drmModeFreeCrtc(out.saved);
    out.saved = NULL;
  }
  for (i = 0; i < 2; i++) {
    drm_buf *b = &out.buf[i];
    if (b->map) munmap(b->map, out.size);
    if (b->fb && give_back) drmModeRmFB(out.fd, b->fb);
    if (b->handle) {
      struct drm_mode_destroy_dumb destroy = {b->handle};
      (void)drmIoctl(out.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
    }
    b->map = NULL;
    b->fb = b->handle = 0;
  }
  fd = out.fd;
  out.fd = -1;
  out.crtc = 0;
  out.size = 0;
  out.pitch = 0;
  free(out.frame);
  out.frame = NULL;
  sg_flip_init(&out.flip, 1);
  pthread_mutex_unlock(&out_lock);
  /* Outside the lock: closing is where the kernel may wait. */
  close(fd);
  if (!give_back) fprintf(stderr, "sg: a page flip was never seen; the screen was left black, not given back\n");
}
