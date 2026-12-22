/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "wifi_seek.h"

static sg_seek_act leave(sg_wifi_seek *s, uint64_t now_ms, uint32_t pause_ms) {
  s->phase = SG_SEEK_LEAVING;
  s->ending = true;
  s->pause_ms = pause_ms;
  s->until_ms = now_ms + SG_SEEK_LEAVE_MS;
  return SG_SEEK_DISCONNECT;
}

static sg_seek_act start(sg_wifi_seek *s, uint64_t now_ms) {
  s->phase = SG_SEEK_JOINING;
  s->until_ms = now_ms + SG_SEEK_JOIN_MS;
  return SG_SEEK_CONNECT;
}

/* The network before has ended. */
static sg_seek_act go_on(sg_wifi_seek *s, uint64_t now_ms) {
  if (s->pause_ms == 0) return start(s, now_ms);
  s->phase = SG_SEEK_PAUSE;
  s->until_ms = now_ms + s->pause_ms;
  s->pause_ms = 0;
  return SG_SEEK_NOTHING;
}

/* The network whose turn it was is over. Not at once and not at a fixed pace: a wrong or changed password must not
 * hammer the access point. */
static sg_seek_act next(sg_wifi_seek *s, uint64_t now_ms, bool still_linked) {
  uint32_t pause_ms = sg_wifi_turn_lost(&s->turn, s->phase == SG_SEEK_UP);
  s->refused = 0;
  if (still_linked) return leave(s, now_ms, pause_ms);
  s->pause_ms = pause_ms;
  return go_on(s, now_ms);
}

static bool in_the_driver(const sg_wifi_seek *s) {
  return s->ending || s->phase == SG_SEEK_JOINING || s->phase == SG_SEEK_NO_ADDRESS || s->phase == SG_SEEK_UP;
}

sg_seek_act sg_seek_begin(sg_wifi_seek *s, uint8_t count, uint64_t now_ms, bool linked) {
  bool busy = linked || in_the_driver(s);
  sg_wifi_turn_start(&s->turn, count);
  s->refused = 0;
  s->pause_ms = 0;
  /* What the driver still has to say about the network before must not be taken for this one's answer. */
  return busy ? leave(s, now_ms, 0) : start(s, now_ms);
}

sg_seek_act sg_seek_end(sg_wifi_seek *s, bool linked) {
  s->ending = linked || in_the_driver(s);
  s->phase = SG_SEEK_IDLE;
  return SG_SEEK_DISCONNECT;
}

sg_seek_act sg_seek_refused(sg_wifi_seek *s, uint64_t now_ms) {
  /* Most likely the driver is not done with something else: it is told to stop that, and the same network gets its turn
   * again. Refused twice, the others are not kept waiting for it. */
  if (++s->refused < 2) return leave(s, now_ms, SG_WIFI_PAUSE_MS);
  return next(s, now_ms, true);
}

sg_seek_act sg_seek_dropped(sg_wifi_seek *s, uint64_t now_ms) {
  bool late = s->unsaid;
  s->ending = s->unsaid = false;
  switch (s->phase) {
    case SG_SEEK_LEAVING: return go_on(s, now_ms);
    case SG_SEEK_JOINING:
      /* The end of the network before, said late: not this one's. If it was this one's after all, the attempt's own time
       * ends it. */
      if (late) return SG_SEEK_NOTHING;
      return next(s, now_ms, false);
    case SG_SEEK_NO_ADDRESS:
    case SG_SEEK_UP: return next(s, now_ms, false);
    default: return SG_SEEK_NOTHING;
  }
}

sg_seek_act sg_seek_look(sg_wifi_seek *s, uint64_t now_ms, bool linked, bool addressed) {
  bool over = now_ms >= s->until_ms;
  switch (s->phase) {
    case SG_SEEK_IDLE: return SG_SEEK_NOTHING;
    case SG_SEEK_LEAVING:
      if (!over) return SG_SEEK_NOTHING;
      if (linked) return leave(s, now_ms, s->pause_ms); /* the driver did not take it: told again */
      s->unsaid = s->ending;
      s->ending = false;
      return go_on(s, now_ms);
    case SG_SEEK_PAUSE: return over ? start(s, now_ms) : SG_SEEK_NOTHING;
    case SG_SEEK_JOINING:
      if (!linked) return over ? next(s, now_ms, true) : SG_SEEK_NOTHING;
      s->phase = SG_SEEK_NO_ADDRESS;
      s->until_ms = now_ms + SG_SEEK_NO_ADDRESS_MS;
      s->refused = 0;
      break;
    case SG_SEEK_NO_ADDRESS:
      if (!linked) return next(s, now_ms, false);
      /* The only network there is stays: it may still give one. */
      if (!addressed && over && s->turn.count > 1) return next(s, now_ms, true);
      break;
    case SG_SEEK_UP:
      if (!linked) return next(s, now_ms, false);
      if (!addressed) { /* the address ran out on a network that is still there */
        s->phase = SG_SEEK_NO_ADDRESS;
        s->until_ms = now_ms + SG_SEEK_NO_ADDRESS_MS;
      }
      return SG_SEEK_NOTHING;
  }
  if (addressed) {
    s->phase = SG_SEEK_UP;
    s->unsaid = false;
    /* Whatever was tried before it is over: the pauses start again from the first. */
    s->turn.tried = 0;
    s->turn.pause_ms = 0;
    s->up_since_ms = now_ms;
  }
  return SG_SEEK_NOTHING;
}

uint32_t sg_seek_wait_ms(const sg_wifi_seek *s, uint64_t now_ms) {
  uint64_t left;
  if (s->phase == SG_SEEK_IDLE) return UINT32_MAX;
  if (s->phase == SG_SEEK_UP) return SG_SEEK_LOOK_MS;
  left = s->until_ms > now_ms ? s->until_ms - now_ms : 0;
  /* The only network, still without an address after its time: looked at, not spun on. */
  if (s->phase == SG_SEEK_NO_ADDRESS && left == 0) return SG_SEEK_LOOK_MS;
  return left < SG_SEEK_LOOK_MS ? (uint32_t)left : SG_SEEK_LOOK_MS;
}
