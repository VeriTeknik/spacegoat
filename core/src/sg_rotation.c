/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * Rotation (spec/device.md, "Rotation"): which view stands on the status screen, and for how long. The status view
 * is always there; the hub views right after it, in the order the hub service sent them, and the local views take
 * their turns with it only while the level is calm or decision_pending and the status is fresh. Under a critical level
 * the status stands and nothing turns by itself; an input shows another view, for a while. Pure: the clock and the live
 * views come from the caller, and the state is the struct's.
 */
#include <string.h>

#include "sg/core.h"

enum { MODE_NONE, MODE_CALM, MODE_PENDING, MODE_CRITICAL };

static int is_status(const char *id) { return strcmp(id, SG_VIEW_STATUS_ID) == 0; }

static int id_char(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }

/* The hub service's ids: no line names one, and no local view has one. */
static int is_hub(const char *id) { return strncmp(id, SG_HUBVIEW_ID_PREFIX, sizeof SG_HUBVIEW_ID_PREFIX - 1) == 0; }

/* `id` is "" or an id that was checked: at most SG_VIEW_ID_MAX bytes are copied, and `at` keeps its NUL. */
static void set_at(sg_rotation *r, const char *id) {
  size_t n = 0;
  memset(r->at, 0, sizeof r->at);
  while (n < SG_VIEW_ID_MAX && id[n]) n++;
  memcpy(r->at, id, n);
}

void sg_rotation_init(sg_rotation *r) {
  memset(r, 0, sizeof *r);
  r->seconds = SG_ROTATION_SECONDS_DEFAULT;
}

/* Reads the line into `ids`, status first when it is not named; fills `*count` and `*seconds`. 0, or -1. */
static int read_line(const char *line, char ids[][SG_VIEW_ID_MAX + 1], uint8_t *count, unsigned *seconds) {
  size_t len = 0, i = 0, k, n, start;
  unsigned held = 0, has_status = 0, time = 0;
  /* The length is counted, never past SG_ROTATION_LINE_MAX: a longer line is not read to its end. */
  while (line[len]) {
    if (len >= SG_ROTATION_LINE_MAX) return -1;
    len++;
  }
  /* The status's place is kept free at the front; it is used when the line does not name the status. */
  held = 1;
  while (i < len) {
    unsigned named_before = 0;
    if (line[i] == ' ' || line[i] == '\t') {
      i++;
      continue;
    }
    start = i;
    while (i < len && line[i] != ' ' && line[i] != '\t' && line[i] != ':') {
      if (!id_char(line[i])) return -1;
      i++;
    }
    n = i - start;
    if (n == 0 || n > SG_VIEW_ID_MAX) return -1;
    /* A line orders local views; the hub views stand where the hub service put them. */
    if (n >= sizeof SG_HUBVIEW_ID_PREFIX - 1 && memcmp(line + start, SG_HUBVIEW_ID_PREFIX, sizeof SG_HUBVIEW_ID_PREFIX - 1) == 0) return -1;
    if (i < len && line[i] == ':') {
      unsigned t = 0, digits = 0;
      i++;
      while (i < len && line[i] >= '0' && line[i] <= '9') {
        if (digits >= 2) return -1;
        t = t * 10u + (unsigned)(line[i] - '0');
        digits++;
        i++;
      }
      if (digits == 0 || t < SG_ROTATION_SECONDS_MIN || t > SG_ROTATION_SECONDS_MAX) return -1;
      if (i < len && line[i] != ' ' && line[i] != '\t') return -1;
      /* One time for every view: a second, different one is a line that says two things. */
      if (time && time != t) return -1;
      time = t;
    }
    if (n == strlen(SG_VIEW_STATUS_ID) && memcmp(line + start, SG_VIEW_STATUS_ID, n) == 0) {
      if (has_status) continue;
      has_status = 1;
      /* Named: it takes its own place in the order, not the one kept at the front. */
      held = 0;
    }
    for (k = 1; k <= *count; k++) {
      if (strlen(ids[k]) == n && memcmp(ids[k], line + start, n) == 0) named_before = 1;
    }
    if (named_before) continue;
    /* ids[0] is the front place; the line's ids go to 1.. and at most SG_ROTATION_IDS_MAX of them with the status. */
    if ((unsigned)*count + held >= SG_ROTATION_IDS_MAX) return -1;
    (*count)++;
    memset(ids[*count], 0, sizeof ids[0]);
    memcpy(ids[*count], line + start, n);
  }
  if (*count == 0) return -1;
  if (held) {
    memcpy(ids[0], SG_VIEW_STATUS_ID, sizeof SG_VIEW_STATUS_ID);
    (*count)++;
  } else {
    /* Every id moves to the front place: the line named the status itself. */
    for (k = 0; k + 1 < (size_t)*count + 1; k++) memcpy(ids[k], ids[k + 1], sizeof ids[0]);
    memset(ids[*count], 0, sizeof ids[0]);
  }
  *seconds = time ? time : SG_ROTATION_SECONDS_DEFAULT;
  return 0;
}

int sg_rotation_parse(const char *line, sg_rotation *out) {
  /* One place more than a rotation has: the front one, kept for a status the line may not name. */
  char ids[SG_ROTATION_IDS_MAX + 1][SG_VIEW_ID_MAX + 1];
  uint8_t count = 0;
  unsigned seconds = 0;
  sg_rotation_init(out);
  if (!line) return -1;
  memset(ids, 0, sizeof ids);
  if (read_line(line, ids, &count, &seconds)) return -1;
  memcpy(out->ids, ids, sizeof out->ids);
  out->count = count;
  out->seconds = (uint8_t)seconds;
  return 0;
}

/* ---- the live views ---- */

static int has_live(const sg_rotation_live *live) { return live && live->ids && live->count; }

/* Entry `i` of `live` counts: it is a card's id and was not listed before. */
static int live_entry(const sg_rotation_live *live, size_t i) {
  const char *id = live->ids[i];
  size_t k;
  if (!id || !sg_card_id_ok(id)) return 0;
  for (k = 0; k < i; k++) {
    if (live->ids[k] && strcmp(live->ids[k], id) == 0) return 0;
  }
  return 1;
}

/* `id` is a checked id. "status" is never found: no card has that id. */
static int is_live(const sg_rotation_live *live, const char *id) {
  size_t i;
  if (!has_live(live)) return 0;
  for (i = 0; i < live->count; i++) {
    if (live->ids[i] && sg_card_id_ok(live->ids[i]) && strcmp(live->ids[i], id) == 0) return 1;
  }
  return 0;
}

static int named(const sg_rotation *r, const char *id) {
  int i;
  for (i = 0; i < r->count; i++) if (strcmp(r->ids[i], id) == 0) return i;
  return -1;
}

/* ---- the hub views: in the order sent, right after the status ---- */

/* Entry `i` of the hub views counts: it is a hub view's id and was not listed before. */
static int hub_entry(const sg_rotation_live *live, size_t i) {
  const char *id = live->hub_ids[i];
  size_t k;
  if (!id || !sg_hubview_id_ok(id)) return 0;
  for (k = 0; k < i; k++) {
    if (live->hub_ids[k] && strcmp(live->hub_ids[k], id) == 0) return 0;
  }
  return 1;
}

static unsigned hubs(const sg_rotation_live *live) {
  unsigned n = 0;
  size_t i;
  if (!live || !live->hub_ids) return 0;
  for (i = 0; i < live->hub_count; i++) if (hub_entry(live, i)) n++;
  return n;
}

/* The hub view at place `k` (below hubs()). */
static const char *hub_at(const sg_rotation_live *live, unsigned k) {
  size_t i;
  for (i = 0; i < live->hub_count; i++) {
    if (hub_entry(live, i) && k-- == 0) return live->hub_ids[i];
  }
  return NULL;
}

/* The place of hub view `id`, or -1 when it is not held. */
static int hub_place(const sg_rotation_live *live, const char *id) {
  int k = 0;
  size_t i;
  if (!live || !live->hub_ids) return -1;
  for (i = 0; i < live->hub_count; i++) {
    if (!hub_entry(live, i)) continue;
    if (strcmp(live->hub_ids[i], id) == 0) return k;
    k++;
  }
  return -1;
}

/* A view of the rotation that can be drawn now. */
static int entry_live(const sg_rotation *r, const sg_rotation_live *live, const char *id) {
  if (is_status(id)) return 1;
  if (is_hub(id)) return hub_place(live, id) >= 0;
  if (r->count && named(r, id) < 0) return 0;
  return is_live(live, id);
}

/* The local views of the rotation that are live. */
static unsigned locals(const sg_rotation *r, const sg_rotation_live *live) {
  unsigned n = 0;
  size_t i;
  if (r->count) {
    for (i = 0; i < r->count; i++) if (!is_status(r->ids[i]) && is_live(live, r->ids[i])) n++;
  } else if (has_live(live)) {
    for (i = 0; i < live->count; i++) if (live_entry(live, i)) n++;
  }
  return n;
}

/* With no line: the smallest live id after `bound` (dir 1), or the largest before it (dir -1; NULL: no bound). */
static const char *extreme(const sg_rotation_live *live, const char *bound, int dir) {
  const char *best = NULL;
  size_t i;
  if (!has_live(live)) return NULL;
  for (i = 0; i < live->count; i++) {
    const char *c;
    if (!live_entry(live, i)) continue;
    c = live->ids[i];
    if (dir > 0) {
      if (strcmp(c, bound) > 0 && (!best || strcmp(c, best) < 0)) best = c;
    } else {
      if ((!bound || strcmp(c, bound) < 0) && (!best || strcmp(c, best) > 0)) best = c;
    }
  }
  return best;
}

/*
 * The live view after `from` (dir 1) or before it (dir -1) in the order, wrapping; the status among them only when
 * `with_status`. `from` is "" for the start of the turn, before every local view. NULL when there is none.
 */
static const char *local_step(const sg_rotation *r, const sg_rotation_live *live, const char *from, int dir, int with_status) {
  if (r->count) {
    int n = r->count, s = from[0] ? named(r, from) : -1, k;
    if (s < 0) s = dir > 0 ? -1 : 0;
    for (k = 1; k <= n; k++) {
      int j = ((s + dir * k) % n + n) % n;
      const char *c = r->ids[j];
      if (is_status(c) ? with_status : is_live(live, c)) return c;
    }
    return NULL;
  } else {
    /* With no line the status comes before every local view, as the start of the turn does. */
    const char *key = is_status(from) ? "" : from;
    const char *best;
    if (dir > 0) {
      best = extreme(live, key, 1);
      if (best) return best;
      if (with_status) return SG_VIEW_STATUS_ID;
      return extreme(live, "", 1);
    }
    if (key[0]) {
      best = extreme(live, key, -1);
      if (best) return best;
      if (with_status) return SG_VIEW_STATUS_ID;
    }
    best = extreme(live, NULL, -1);
    if (best) return best;
    return with_status ? SG_VIEW_STATUS_ID : NULL;
  }
}

/* How many live views of the rotation come before `id` (and `id` too when `inclusive`); the status counts when
 * `with_status`. `id` is "" for the start of the turn. */
static unsigned local_rank(const sg_rotation *r, const sg_rotation_live *live, const char *id, int with_status, int inclusive) {
  unsigned n = 0;
  size_t i;
  if (!id[0]) return 0;
  if (r->count) {
    int p = named(r, id), j;
    for (j = 0; j < r->count && (j < p || (inclusive && j == p)); j++) {
      if (is_status(r->ids[j]) ? with_status : is_live(live, r->ids[j])) n++;
    }
    return n;
  }
  if (is_status(id)) return (with_status && inclusive) ? 1u : 0u;
  if (with_status) n = 1;
  if (!has_live(live)) return n;
  for (i = 0; i < live->count; i++) {
    int cmp;
    if (!live_entry(live, i)) continue;
    cmp = strcmp(live->ids[i], id);
    if (cmp < 0 || (inclusive && cmp == 0)) n++;
  }
  return n;
}

/*
 * The same over the whole turn, the hub views standing right after the status wherever it is: a step that passes the
 * status's place passes them too. A hub view that is no longer held stands where it last stood (`hub_place` in the
 * rotation): the turn goes on with the one that took its place. Without hub views this is the local step itself.
 */
static const char *step(const sg_rotation *r, const sg_rotation_live *live, const char *from, int dir, int with_status) {
  unsigned nh = hubs(live);
  const char *c;
  if (!nh && !is_hub(from)) return local_step(r, live, from, dir, with_status);
  /* With no line the start of the turn is the status's place: every local view comes after it. */
  if (!from[0] && !r->count) from = SG_VIEW_STATUS_ID;
  if (is_hub(from)) {
    int k = hub_place(live, from);
    if (dir > 0) {
      unsigned next = k >= 0 ? (unsigned)k + 1u : r->hub_place;
      if (next < nh) return hub_at(live, next);
      c = local_step(r, live, SG_VIEW_STATUS_ID, 1, with_status);
      return c ? c : (nh ? hub_at(live, 0) : NULL);
    }
    {
      unsigned before = k >= 0 ? (unsigned)k : (r->hub_place < nh ? r->hub_place : nh);
      if (before > 0) return hub_at(live, before - 1u);
    }
    if (with_status) return SG_VIEW_STATUS_ID;
    c = local_step(r, live, SG_VIEW_STATUS_ID, -1, 0);
    return c ? c : (nh ? hub_at(live, nh - 1u) : NULL);
  }
  if (is_status(from)) {
    if (dir > 0) return hub_at(live, 0);
    /* Backwards every local view comes before the hub views, which stand just after the status. */
    c = local_step(r, live, SG_VIEW_STATUS_ID, -1, 0);
    return c ? c : hub_at(live, nh - 1u);
  }
  /* From a local view, or the start of a line: the status's place may come first. */
  c = local_step(r, live, from, dir, 1);
  if (!c || !is_status(c)) return c;
  if (dir < 0) return hub_at(live, nh - 1u);
  return with_status ? SG_VIEW_STATUS_ID : hub_at(live, 0);
}

static unsigned rank(const sg_rotation *r, const sg_rotation_live *live, const char *id, int with_status, int inclusive) {
  unsigned nh = hubs(live), base;
  if (!nh && !is_hub(id)) return local_rank(r, live, id, with_status, inclusive);
  if (!id[0]) return 0;
  if (is_status(id)) return local_rank(r, live, id, with_status, inclusive);
  if (is_hub(id)) {
    int k = hub_place(live, id);
    base = local_rank(r, live, SG_VIEW_STATUS_ID, with_status, 1);
    if (k < 0) return base + (r->hub_place < nh ? r->hub_place : nh);
    return base + (unsigned)k + (inclusive ? 1u : 0u);
  }
  /* A local view: the hub views count when the status stands before it. */
  base = local_rank(r, live, id, with_status, inclusive);
  if (!r->count || named(r, SG_VIEW_STATUS_ID) < named(r, id)) base += nh;
  return base;
}

/* ---- the turn ---- */

static uint64_t duration_ms(const sg_rotation *r) {
  unsigned s = r->seconds;
  /* Under a critical level a view stands only until the status comes back: one time, whatever the line says. */
  if (r->mode == MODE_CRITICAL) return (uint64_t)SG_ROTATION_CRITICAL_BACK_S * 1000u;
  if (s < SG_ROTATION_SECONDS_MIN || s > SG_ROTATION_SECONDS_MAX) s = SG_ROTATION_SECONDS_DEFAULT;
  return (uint64_t)s * 1000u;
}

static void go_to(sg_rotation *r, const char *id, uint8_t interlude) {
  set_at(r, id ? id : SG_VIEW_STATUS_ID);
  r->interlude = interlude;
}

static void advance(sg_rotation *r, const sg_rotation_live *live, int dir) {
  if (r->mode != MODE_PENDING) {
    const char *c = step(r, live, r->at, dir, 1);
    /* After a view that went, the status has just stood in its place: it is not shown twice in a row. */
    if (r->interlude && c && is_status(c)) c = step(r, live, SG_VIEW_STATUS_ID, dir, 1);
    go_to(r, c, 0);
    return;
  }
  /* decision_pending: the status between every two local views. `at` is the local view the status stands after. */
  if (r->interlude) {
    if (dir > 0) go_to(r, step(r, live, r->at, 1, 0), 0);
    else if (r->at[0] && entry_live(r, live, r->at)) r->interlude = 0;
    else go_to(r, step(r, live, r->at, -1, 0), 0);
  } else {
    if (dir < 0) set_at(r, step(r, live, r->at, -1, 0));
    r->interlude = 1;
  }
}

/* A hub or local view is on the screen. */
static int on_local(const sg_rotation *r) { return !r->interlude && r->at[0] && !is_status(r->at); }

static const char *showing(sg_rotation *r, sg_level level, int fresh, uint64_t mono_ms, int input, const sg_rotation_live *live) {
  unsigned n = locals(r, live) + hubs(live);
  uint8_t want = MODE_NONE;
  if (fresh == 1 && n > 0) {
    if (level == SG_LEVEL_CALM) want = MODE_CALM;
    else if (level == SG_LEVEL_DECISION_PENDING) want = MODE_PENDING;
    else if (level == SG_LEVEL_CRITICAL) want = MODE_CRITICAL;
  }
  if (want == MODE_NONE) {
    /* Unknown, a status that is not fresh, or nothing to turn with: the status, now. */
    r->mode = MODE_NONE;
    go_to(r, SG_VIEW_STATUS_ID, 0);
    r->index = r->total = 0;
    return SG_VIEW_STATUS_ID;
  }
  if (want != r->mode) {
    /* The turn starts from the status, for its whole time. */
    r->mode = want;
    r->since_ms = mono_ms;
    if (want == MODE_PENDING) go_to(r, "", 1);
    else go_to(r, SG_VIEW_STATUS_ID, 0);
    input = 0;
  } else if (on_local(r) && !entry_live(r, live, r->at)) {
    /* The hub or local view on the screen went: the status at once, for its whole time; the turn goes on after it. */
    r->interlude = 1;
    r->since_ms = mono_ms;
    input = 0;
    /* Under a critical level the turn does not go on after it: the status, from which an input starts. */
    if (r->mode == MODE_CRITICAL) go_to(r, SG_VIEW_STATUS_ID, 0);
  }
  if (input == 1 || input == -1) {
    advance(r, live, input);
    r->since_ms = mono_ms;
  } else if (mono_ms >= r->since_ms && mono_ms - r->since_ms >= duration_ms(r)) {
    /* One step per call: a clock read late does not make up the turns it missed. A critical level has no turn: what
     * the person looked at gives way to the status, which stays. */
    if (r->mode == MODE_CRITICAL) go_to(r, SG_VIEW_STATUS_ID, 0);
    else advance(r, live, 1);
    r->since_ms = mono_ms;
  }
  if (r->mode != MODE_PENDING) {
    const char *shown = r->interlude ? SG_VIEW_STATUS_ID : r->at;
    r->total = n + 1;
    r->index = rank(r, live, shown, 1, 0);
    return r->interlude || is_status(r->at) ? SG_VIEW_STATUS_ID : r->at;
  }
  r->total = 2 * n;
  if (r->interlude) {
    r->index = (2 * rank(r, live, r->at, 0, 1)) % r->total;
    return SG_VIEW_STATUS_ID;
  }
  r->index = 2 * rank(r, live, r->at, 0, 0) + 1;
  return r->at;
}

const char *sg_rotation_showing(sg_rotation *r, sg_level level, int fresh, uint64_t mono_ms, int input, const sg_rotation_live *live) {
  const char *id = showing(r, level, fresh, mono_ms, input, live);
  /* Where the hub view in `at` stands, for when it goes. */
  if (is_hub(r->at)) {
    int k = hub_place(live, r->at);
    if (k >= 0) r->hub_place = (uint8_t)k;
  }
  return id;
}

void sg_rotation_alerts(sg_rotation *r, uint32_t alerts) {
  if (r->alerts == alerts) return;
  r->alerts = alerts;
  /* The next call starts from the status and takes no input, as whenever a turn starts. */
  r->mode = MODE_NONE;
}

unsigned sg_rotation_progress(const sg_rotation *r, uint64_t mono_ms, unsigned *index, unsigned *count) {
  uint64_t elapsed, dur = duration_ms(r);
  /* The critical status waits for nothing: there is no bar. */
  int turning = r->mode != MODE_NONE && r->total > 0 && !(r->mode == MODE_CRITICAL && !on_local(r));
  if (index) *index = turning ? r->index : 0;
  if (count) *count = turning ? r->total : 0;
  if (!turning) return 0;
  elapsed = mono_ms > r->since_ms ? mono_ms - r->since_ms : 0;
  if (elapsed >= dur) return 1000;
  return (unsigned)(elapsed * 1000u / dur);
}
