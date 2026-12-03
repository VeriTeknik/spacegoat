/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Every input device the program may read is opened and kept for itself (EVIOCGRAB), so that a key pressed for
 * this screen is not also typed into a console behind it. What a device is, is read from what it can report:
 *   a touch screen reports absolute positions and BTN_TOUCH;
 *   a single button is a "gpio-keys" device (the gpio-key overlay) and reports one or a few keys;
 *   anything else with an Enter key is a keyboard.
 * A device that reports none of these (a mouse, the HDMI remote-control receiver) is left alone.
 */
#include "input_evdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "press.h"

#define MAX_DEVICES 8
#define QUEUE 16
#define RESCAN_MS 2000u

typedef enum { KIND_KEYBOARD, KIND_BUTTON, KIND_TOUCH } dev_kind;

typedef struct {
  int fd; /* -1: free */
  char node[32];
  dev_kind kind;
  sg_press press;
  /* touch */
  int32_t min_x, max_x, min_y, max_y, raw_x, raw_y;
  int touching, moved;
} device;

static device devices[MAX_DEVICES];
static sg_raw_input queue[QUEUE];
static unsigned queued, queue_head;
static int32_t screen_w, screen_h;
static uint64_t next_scan_ms;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* A hold is never lost to a full queue: it takes the place of the newest waiting input. */
static void push(sg_raw_input in) {
  if (in.kind == SG_RAW_NONE) return;
  if (queued == QUEUE) {
    if (in.kind == SG_RAW_HOLD) queue[(queue_head + queued - 1) % QUEUE] = in;
    return;
  }
  queue[(queue_head + queued) % QUEUE] = in;
  queued++;
}

static int has_bit(const unsigned long *bits, unsigned bit) {
  return (bits[bit / (8 * sizeof(unsigned long))] >> (bit % (8 * sizeof(unsigned long)))) & 1ul;
}

static int is_open(const char *node) {
  int i;
  for (i = 0; i < MAX_DEVICES; i++) if (devices[i].fd >= 0 && strcmp(devices[i].node, node) == 0) return 1;
  return 0;
}

static void try_open(const char *node) {
  unsigned long ev[EV_MAX / (8 * sizeof(unsigned long)) + 1] = {0}, keys[KEY_MAX / (8 * sizeof(unsigned long)) + 1] = {0},
                abs_bits[ABS_MAX / (8 * sizeof(unsigned long)) + 1] = {0};
  char path[64], name[96] = "";
  struct input_absinfo ax, ay;
  device *d = NULL;
  int fd, i;
  for (i = 0; i < MAX_DEVICES; i++) if (devices[i].fd < 0) { d = &devices[i]; break; }
  if (!d) return;
  snprintf(path, sizeof path, "/dev/input/%s", node);
  fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) return;
  if (ioctl(fd, EVIOCGBIT(0, sizeof ev), ev) < 0) { close(fd); return; }
  ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
  ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs_bits), abs_bits);
  ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
  memset(d, 0, sizeof *d);
  d->fd = -1; /* free until the device is really taken: 0 is a file of its own (the console) */
  if (has_bit(ev, EV_ABS) && has_bit(keys, BTN_TOUCH) && (has_bit(abs_bits, ABS_X) || has_bit(abs_bits, ABS_MT_POSITION_X))) {
    int mt = !has_bit(abs_bits, ABS_X);
    if (ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax) < 0 || ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay) < 0 ||
        ax.maximum <= ax.minimum || ay.maximum <= ay.minimum) { close(fd); return; }
    d->kind = KIND_TOUCH;
    d->min_x = ax.minimum;
    d->max_x = ax.maximum;
    d->min_y = ay.minimum;
    d->max_y = ay.maximum;
  } else if (strstr(name, "gpio") != NULL && has_bit(ev, EV_KEY)) {
    d->kind = KIND_BUTTON;
  } else if (has_bit(ev, EV_KEY) && has_bit(keys, KEY_ENTER) && has_bit(keys, KEY_SPACE)) {
    d->kind = KIND_KEYBOARD;
  } else {
    close(fd);
    return;
  }
  /* Without the grab a key would also reach whatever else reads the device; a device that cannot be had alone is
   * not used. */
  if (ioctl(fd, EVIOCGRAB, 1) < 0) { close(fd); return; }
  d->fd = fd;
  snprintf(d->node, sizeof d->node, "%s", node);
  fprintf(stderr, "sg: input %s: %s\n", node, d->kind == KIND_TOUCH ? "touch" : d->kind == KIND_BUTTON ? "button" : "keyboard");
}

static void scan(void) {
  DIR *dir = opendir("/dev/input");
  struct dirent *entry;
  if (!dir) return;
  while ((entry = readdir(dir)) != NULL) {
    if (strncmp(entry->d_name, "event", 5) != 0 || strlen(entry->d_name) >= sizeof devices[0].node) continue;
    if (!is_open(entry->d_name)) try_open(entry->d_name);
  }
  closedir(dir);
}

static sg_key_class class_of(unsigned code) {
  switch (code) {
    case KEY_LEFT: case KEY_RIGHT: case KEY_UP: case KEY_DOWN: case KEY_TAB: return SG_KEYC_FOCUS;
    case KEY_ENTER: case KEY_KPENTER: return SG_KEYC_SELECT;
    case KEY_SPACE: return SG_KEYC_TAP;
    case KEY_F12: return SG_KEYC_HOLD;
    default: return SG_KEYC_OTHER;
  }
}

static int32_t scale(int32_t raw, int32_t lo, int32_t hi, int32_t size) {
  int64_t v;
  if (raw < lo) raw = lo;
  if (raw > hi) raw = hi;
  v = ((int64_t)(raw - lo) * (size - 1)) / (hi - lo);
  return (int32_t)v;
}

static void on_event(device *d, const struct input_event *e, uint64_t now) {
  switch (d->kind) {
    case KIND_KEYBOARD:
      if (e->type == EV_KEY) push(sg_press_keyboard(&d->press, class_of(e->code), e->value, now));
      break;
    case KIND_BUTTON:
      if (e->type == EV_KEY) push(sg_press_button(&d->press, e->value, now));
      break;
    case KIND_TOUCH:
      if (e->type == EV_ABS && (e->code == ABS_X || e->code == ABS_MT_POSITION_X)) d->raw_x = e->value;
      else if (e->type == EV_ABS && (e->code == ABS_Y || e->code == ABS_MT_POSITION_Y)) d->raw_y = e->value;
      else if (e->type == EV_KEY && e->code == BTN_TOUCH) d->touching = e->value != 0;
      else if (e->type == EV_SYN && e->code == SYN_REPORT) {
        /* One report: the position and whether the finger is down belong together. */
        push(sg_press_touch(&d->press, d->touching, scale(d->raw_x, d->min_x, d->max_x, screen_w), scale(d->raw_y, d->min_y, d->max_y, screen_h), now));
      }
      break;
  }
}

void sg_input_open(int32_t width, int32_t height) {
  int i;
  for (i = 0; i < MAX_DEVICES; i++) devices[i].fd = -1;
  screen_w = width;
  screen_h = height;
  next_scan_ms = 0;
}

sg_raw_input sg_input_poll(void) {
  sg_raw_input none = {SG_RAW_NONE, 0, 0};
  uint64_t now = now_ms();
  int i;
  if (now >= next_scan_ms) {
    scan();
    next_scan_ms = now + RESCAN_MS;
  }
  for (i = 0; i < MAX_DEVICES; i++) {
    device *d = &devices[i];
    struct input_event events[16];
    ssize_t n;
    if (d->fd < 0) continue;
    while ((n = read(d->fd, events, sizeof events)) > 0) {
      size_t k, count = (size_t)n / sizeof events[0];
      for (k = 0; k < count; k++) on_event(d, &events[k], now);
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
      /* Unplugged. What it was holding was not pressed. */
      fprintf(stderr, "sg: input %s: gone\n", d->node);
      close(d->fd);
      d->fd = -1;
      sg_press_drop(&d->press);
      continue;
    }
    push(sg_press_tick(&d->press, now));
  }
  if (!queued) return none;
  {
    sg_raw_input in = queue[queue_head];
    queue_head = (queue_head + 1) % QUEUE;
    queued--;
    return in;
  }
}
