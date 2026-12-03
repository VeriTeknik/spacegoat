/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * A display on the kernel's mode-setting interface, kept as plain as it can be: one buffer in memory that the
 * screen shows, drawn into directly. Nothing here waits for the kernel: no page flip, no vertical-blank event.
 * A loop that must take an old status off the screen within its time cannot be held up by its own display.
 * The price is that a change can be seen while it is drawn (tearing), which for still screens is nothing.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include "ui.h"

typedef struct {
  int fd;
  uint32_t fb, handle, crtc, connector;
  uint8_t *map;
  size_t size;
  drmModeCrtc *saved;
} drm_out;

static drm_out out = {-1, 0, 0, 0, 0, NULL, 0, NULL};
/* The buffer is blanked from a second thread and given back from the first: never both at once. */
static pthread_mutex_t out_lock = PTHREAD_MUTEX_INITIALIZER;

static void flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px) {
  (void)px;
  if (out.fd >= 0 && out.fb) {
    /* Tells a driver that copies the buffer to the panel which part changed; one that scans it out directly
     * answers "not supported", which is as good. */
    drmModeClip clip = {(uint16_t)area->x1, (uint16_t)area->y1, (uint16_t)(area->x2 + 1), (uint16_t)(area->y2 + 1)};
    (void)drmModeDirtyFB(out.fd, out.fb, &clip, 1);
  }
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

lv_display_t *sg_backend_drm(void) {
  drmModeRes *res = NULL;
  drmModeConnector *conn = NULL;
  drmModeEncoder *enc = NULL;
  drmModeModeInfo mode;
  struct drm_mode_create_dumb create;
  struct drm_mode_map_dumb map;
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

  memset(&create, 0, sizeof create);
  create.width = mode.hdisplay;
  create.height = mode.vdisplay;
  create.bpp = 32;
  if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &create) != 0) goto fail;
  out.handle = create.handle;
  out.size = create.size;
  if (drmModeAddFB(fd, mode.hdisplay, mode.vdisplay, 24, 32, create.pitch, create.handle, &out.fb) != 0) goto fail;
  memset(&map, 0, sizeof map);
  map.handle = create.handle;
  if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) goto fail;
  out.map = mmap(NULL, out.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)map.offset);
  if (out.map == MAP_FAILED) {
    out.map = NULL;
    goto fail;
  }
  memset(out.map, 0, out.size);
  out.saved = drmModeGetCrtc(fd, out.crtc);
  /* Fails when another program holds the screen. */
  if (drmModeSetCrtc(fd, out.crtc, out.fb, 0, 0, &out.connector, 1, &mode) != 0) goto fail;

  disp = lv_display_create(mode.hdisplay, mode.vdisplay);
  if (!disp) goto fail;
  created = disp;
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_XRGB8888);
  /* Drawn straight into the buffer on the screen. A line of that buffer may be longer than the picture is wide:
   * LVGL is told the buffer as it is. */
  {
    static lv_draw_buf_t draw_buf;
    if (lv_draw_buf_init(&draw_buf, mode.hdisplay, mode.vdisplay, LV_COLOR_FORMAT_XRGB8888, create.pitch, out.map, (uint32_t)out.size) != LV_RESULT_OK) goto fail;
    lv_display_set_draw_buffers(disp, &draw_buf, NULL);
    lv_display_set_render_mode(disp, LV_DISPLAY_RENDER_MODE_DIRECT);
  }
  lv_display_set_flush_cb(disp, flush);
  fprintf(stderr, "sg: display %ux%u\n", (unsigned)mode.hdisplay, (unsigned)mode.vdisplay);
  return disp;

fail:
  fprintf(stderr, "sg: the display could not be set up: %s\n", strerror(errno));
  if (created) lv_display_delete(created); /* before its buffer goes */
  sg_backend_drm_close();
  return NULL;
}

void sg_backend_drm_blank(void) {
  pthread_mutex_lock(&out_lock);
  if (out.map) {
    memset(out.map, 0, out.size);
    /* A driver that copies the buffer to its panel is told that all of it changed. */
    if (out.fd >= 0 && out.fb) (void)drmModeDirtyFB(out.fd, out.fb, NULL, 0);
  }
  pthread_mutex_unlock(&out_lock);
}

void sg_backend_drm_close(void) {
  pthread_mutex_lock(&out_lock);
  if (out.fd < 0) {
    pthread_mutex_unlock(&out_lock);
    return;
  }
  /* Black first: nothing of the company stays on the glass after the program, whatever shows next. */
  if (out.map) {
    memset(out.map, 0, out.size);
    if (out.fb) (void)drmModeDirtyFB(out.fd, out.fb, NULL, 0);
  }
  if (out.saved) {
    (void)drmModeSetCrtc(out.fd, out.saved->crtc_id, out.saved->buffer_id, out.saved->x, out.saved->y, &out.connector, 1, &out.saved->mode);
    drmModeFreeCrtc(out.saved);
    out.saved = NULL;
  }
  if (out.map) munmap(out.map, out.size);
  if (out.fb) drmModeRmFB(out.fd, out.fb);
  if (out.handle) {
    struct drm_mode_destroy_dumb destroy = {out.handle};
    (void)drmIoctl(out.fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
  }
  close(out.fd);
  out.fd = -1;
  out.map = NULL;
  out.fb = out.handle = out.crtc = 0;
  pthread_mutex_unlock(&out_lock);
}
