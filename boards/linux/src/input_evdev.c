/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Every input device the program may read is opened and kept for itself (EVIOCGRAB), so that a key pressed for
 * this screen is not also typed into a console behind it. What a device is, is read from what it can report:
 *   a touch screen is a direct-input device that reports absolute positions and BTN_TOUCH;
 *   the single button is the device whose name the configuration gives, and only if it reports exactly one key
 *     that is not the power key: an infrared receiver or a board's power button is never taken by its name;
 *   anything else with an Enter key and a space bar is a keyboard.
 * A device that is none of these (a mouse, a touch pad, the HDMI remote-control receiver) is left alone.
 * How long something was held is measured on the kernel's own time stamps, not on when this program got round to
 * reading: a loop that was busy for a second does not turn a five-second hold into a "choose".
 */
#include "input_evdev.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "press.h"

#define MAX_DEVICES 8
#define RESCAN_MS 2000u
#define EVENTS_PER_POLL 256 /* from one device in one turn: a device that floods cannot hold the loop */

typedef enum { KIND_KEYBOARD, KIND_BUTTON, KIND_TOUCH } dev_kind;

typedef struct {
  int fd; /* -1: free */
  char node[32];
  dev_kind kind;
  sg_press press;
  /* touch */
  int32_t min_x, max_x, min_y, max_y, raw_x, raw_y;
  int touching, multi, slot, slots; /* slots: the device names its fingers by slot, whichever axes are read */
  int extra; /* a second finger was on the glass during this touch: it is a gesture, not a touch */
  int lost; /* the kernel dropped events: nothing is believed until the next whole report */
} device;

static device devices[MAX_DEVICES];
static sg_press_queue queue;
static int32_t screen_w, screen_h;
static char button_name[96], touch_name[96];
static int32_t touch_range[4];
static int have_touch_range;
/* Devices that were looked at and are not for this program: not opened again every two seconds, and said once. */
#define REFUSED 16
static struct { char node[32]; long long made; } refused[REFUSED];
static unsigned refused_next;
static uint64_t next_scan_ms;
/* When the screen was last drawn again after the watcher made it black (main_drm.c). Whatever came down before is
 * spent, also when its events are read from the kernel only after that. */
static uint64_t blank_floor_ms;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Kept with the moment it was made: an input made before the screen that is up was on the glass is not its answer. */
static void push(sg_raw_input in, uint64_t at_ms) { sg_press_queue_push(&queue, in, at_ms); }

static int has_bit(const unsigned long *bits, unsigned bit) {
  return (bits[bit / (8 * sizeof(unsigned long))] >> (bit % (8 * sizeof(unsigned long)))) & 1ul;
}

static int is_open(const char *node) {
  int i;
  for (i = 0; i < MAX_DEVICES; i++) if (devices[i].fd >= 0 && strcmp(devices[i].node, node) == 0) return 1;
  return 0;
}

static long long made_at(const char *node) {
  char path[64];
  struct stat st;
  snprintf(path, sizeof path, "/dev/input/%s", node);
  /* A node that was unplugged and came back is a new one. */
  return stat(path, &st) == 0 ? (long long)st.st_ctim.tv_sec * 1000000000ll + st.st_ctim.tv_nsec : -1;
}

static int was_refused(const char *node) {
  unsigned i;
  long long made = made_at(node);
  for (i = 0; i < REFUSED; i++) if (strcmp(refused[i].node, node) == 0 && refused[i].made == made) return 1;
  return 0;
}

static void refuse(const char *node, const char *why) {
  snprintf(refused[refused_next].node, sizeof refused[0].node, "%s", node);
  refused[refused_next].made = made_at(node);
  refused_next = (refused_next + 1) % REFUSED;
  if (why) fprintf(stderr, "sg: input %s: not used: %s\n", node, why);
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
  {
    unsigned long props[INPUT_PROP_MAX / (8 * sizeof(unsigned long)) + 1] = {0};
    int key_count = 0;
    unsigned k;
    ioctl(fd, EVIOCGPROP(sizeof props), props);
    for (k = 0; k < KEY_MAX; k++) if (has_bit(keys, k)) key_count++;
    if (button_name[0] && strcmp(name, button_name) == 0) {
      if (!has_bit(ev, EV_KEY) || key_count != 1 || has_bit(keys, KEY_POWER)) {
        refuse(node, "named as the button, but it must report exactly one key and not the power key");
        close(fd);
        return;
      }
      memset(d, 0, sizeof *d);
      d->kind = KIND_BUTTON;
      goto take;
    }
    /* A device that reports touches and does not say it is a screen is left alone (it may be a touch pad), unless
     * the configuration names it as this display's panel: that is a person's word for it. */
    if (!has_bit(props, INPUT_PROP_DIRECT) && has_bit(ev, EV_ABS) && has_bit(keys, BTN_TOUCH) &&
        !(touch_name[0] && strcmp(name, touch_name) == 0)) {
      refuse(node, "it reports touches but does not say it is a screen (a touch pad?)");
      close(fd);
      return;
    }
  }
  memset(d, 0, sizeof *d);
  d->fd = -1; /* free until the device is really taken: 0 is a file of its own (the console) */
  if (has_bit(ev, EV_ABS) && has_bit(keys, BTN_TOUCH) && (has_bit(abs_bits, ABS_X) || has_bit(abs_bits, ABS_MT_POSITION_X))) {
    int mt = !has_bit(abs_bits, ABS_X);
    if (ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_X : ABS_X), &ax) < 0 || ioctl(fd, EVIOCGABS(mt ? ABS_MT_POSITION_Y : ABS_Y), &ay) < 0 ||
        ax.maximum <= ax.minimum || ay.maximum <= ay.minimum) { close(fd); d->fd = -1; return; }
    d->kind = KIND_TOUCH;
    d->min_x = ax.minimum;
    d->max_x = ax.maximum;
    d->min_y = ay.minimum;
    d->max_y = ay.maximum;
    /* The named panel's own edges, when they were measured: what the kernel says of a resistive panel is the range
     * of its converter, not of the glass. */
    if (have_touch_range && touch_name[0] && strcmp(name, touch_name) == 0) {
      d->min_x = touch_range[0];
      d->max_x = touch_range[1];
      d->min_y = touch_range[2];
      d->max_y = touch_range[3];
    }
    d->multi = mt;
    /* The kernel does not send a value again that did not change: the first touch starts from where the device
     * says it is. */
    d->raw_x = ax.value;
    d->raw_y = ay.value;
    /* Which finger the device talks about now, also when its single-touch axes are read: a second finger is told
     * apart by its slot, and the device does not say the slot again until it changes. */
    d->slots = has_bit(abs_bits, ABS_MT_SLOT);
    if (d->slots) {
      struct input_absinfo slot;
      if (ioctl(fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0) d->slot = slot.value;
    }
  } else if (has_bit(ev, EV_KEY) && has_bit(keys, KEY_ENTER) && has_bit(keys, KEY_SPACE)) {
    d->kind = KIND_KEYBOARD;
  } else {
    refuse(node, NULL); /* a mouse, a remote-control receiver: nothing to say */
    close(fd);
    d->fd = -1;
    return;
  }
take:
  /* Without the grab a key would also reach whatever else reads the device; a device that cannot be had alone is
   * not used. */
  if (ioctl(fd, EVIOCGRAB, 1) < 0) { close(fd); d->fd = -1; return; }
  {
    /* Time stamps on the clock the press lengths are measured on. A device that cannot do this is not used:
     * its times would mean nothing here. */
    int clock_id = CLOCK_MONOTONIC;
    if (ioctl(fd, EVIOCSCLOCKID, &clock_id) < 0) { close(fd); d->fd = -1; return; }
  }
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
    if (!is_open(entry->d_name) && !was_refused(entry->d_name)) try_open(entry->d_name);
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

static void on_event(device *d, const struct input_event *e) {
  /* When it happened, by the kernel, on the same clock as now_ms(). */
  const uint64_t now = (uint64_t)e->input_event_sec * 1000u + (uint64_t)e->input_event_usec / 1000u;
  /* Held since before the screen came back from black: nothing it does is an answer. */
  sg_press_void_before(&d->press, blank_floor_ms);
  if (e->type == EV_SYN && e->code == SYN_DROPPED) {
    /* Events were lost, perhaps the release of what is held. What was held was not pressed, and nothing is
     * believed until the device has sent a whole report again. */
    sg_press_drop(&d->press);
    d->touching = 0;
    d->extra = 0;
    d->lost = 1;
    return;
  }
  if (d->lost) {
    if (e->type == EV_SYN && e->code == SYN_REPORT) {
      d->lost = 0;
      if (d->slots) {
        /* Which finger the device is talking about may have changed in what was lost. */
        struct input_absinfo slot;
        if (ioctl(d->fd, EVIOCGABS(ABS_MT_SLOT), &slot) == 0) d->slot = slot.value;
      }
      if (d->kind == KIND_TOUCH) {
        /* And where the first finger is: the kernel does not send a value again that did not change, so a position
         * lost in the drop would otherwise stand in for the next touch's. */
        if (d->multi) {
          int32_t xs[1 + 64], ys[1 + 64];
          xs[0] = ABS_MT_POSITION_X;
          ys[0] = ABS_MT_POSITION_Y;
          if (ioctl(d->fd, EVIOCGMTSLOTS(sizeof xs), xs) >= 0 && ioctl(d->fd, EVIOCGMTSLOTS(sizeof ys), ys) >= 0) {
            d->raw_x = xs[1];
            d->raw_y = ys[1];
          }
        } else {
          struct input_absinfo ax, ay;
          if (ioctl(d->fd, EVIOCGABS(ABS_X), &ax) == 0 && ioctl(d->fd, EVIOCGABS(ABS_Y), &ay) == 0) {
            d->raw_x = ax.value;
            d->raw_y = ay.value;
          }
        }
      }
    }
    return;
  }
  switch (d->kind) {
    case KIND_KEYBOARD:
      if (e->type == EV_KEY) push(sg_press_keyboard(&d->press, class_of(e->code), e->value, now), now);
      break;
    case KIND_BUTTON:
      if (e->type == EV_KEY) push(sg_press_button(&d->press, e->value, now), now);
      break;
    case KIND_TOUCH:
      /* One finger: the first slot of a multi-touch device, or the single-touch axes; never a mix of two. */
      if (e->type == EV_ABS && e->code == ABS_MT_SLOT) d->slot = e->value;
      /* A second finger makes it a gesture, and a gesture is nothing here: the touch that is down is spent, so
       * that lifting the fingers in any order touches no button. */
      else if (e->type == EV_ABS && e->code == ABS_MT_TRACKING_ID && d->slot != 0 && e->value >= 0) d->extra = 1;
      else if (e->type == EV_ABS && e->code == (d->multi ? ABS_MT_POSITION_X : ABS_X)) { if (!d->multi || d->slot == 0) d->raw_x = e->value; }
      else if (e->type == EV_ABS && e->code == (d->multi ? ABS_MT_POSITION_Y : ABS_Y)) { if (!d->multi || d->slot == 0) d->raw_y = e->value; }
      else if (e->type == EV_KEY && e->code == BTN_TOUCH) d->touching = e->value != 0;
      else if (e->type == EV_SYN && e->code == SYN_REPORT) {
        /* One report: the position and whether the finger is down belong together. */
        push(sg_press_touch_report(&d->press, d->touching, sg_touch_place(d->raw_x, d->min_x, d->max_x, screen_w),
                                   sg_touch_place(d->raw_y, d->min_y, d->max_y, screen_h), d->extra, now), now);
        if (!d->touching) d->extra = 0;
      }
      break;
  }
}

void sg_input_open(int32_t width, int32_t height, const char *button, const char *touch, const int32_t *range) {
  snprintf(touch_name, sizeof touch_name, "%s", touch ? touch : "");
  have_touch_range = range != NULL;
  if (range) memcpy(touch_range, range, sizeof touch_range);
  int i;
  snprintf(button_name, sizeof button_name, "%s", button ? button : "");
  for (i = 0; i < MAX_DEVICES; i++) devices[i].fd = -1;
  screen_w = width;
  screen_h = height;
  next_scan_ms = 0;
}

sg_raw_input sg_input_poll(void) {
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
    {
      size_t seen = 0;
      while (seen < EVENTS_PER_POLL && (n = read(d->fd, events, sizeof events)) > 0) {
        size_t k, count = (size_t)n / sizeof events[0];
        for (k = 0; k < count; k++) on_event(d, &events[k]);
        seen += count;
      }
      if (seen >= EVENTS_PER_POLL) n = 1; /* more is waiting; it is read next turn */
    }
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
      /* Unplugged. What it was holding was not pressed. */
      fprintf(stderr, "sg: input %s: gone\n", d->node);
      close(d->fd);
      d->fd = -1;
      sg_press_drop(&d->press);
      continue;
    }
    sg_press_void_before(&d->press, blank_floor_ms);
    push(sg_press_tick(&d->press, now), now);
  }
  return sg_press_queue_pop(&queue);
}

void sg_input_shown(void) { sg_press_queue_shown(&queue, now_ms()); }

void sg_input_blanked(void) {
  int i;
  blank_floor_ms = now_ms();
  sg_press_queue_blanked(&queue, blank_floor_ms);
  for (i = 0; i < MAX_DEVICES; i++) sg_press_void_before(&devices[i].press, blank_floor_ms);
}
