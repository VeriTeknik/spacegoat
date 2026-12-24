/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

#define S SG_VIEW_STATUS_ID
#define CALM SG_LEVEL_CALM
#define PENDING SG_LEVEL_DECISION_PENDING

static sg_rotation_live live_of(const char *const *ids, size_t count) {
  sg_rotation_live l;
  l.ids = ids;
  l.count = count;
  l.hub_ids = NULL;
  l.hub_count = 0;
  return l;
}
/* Local views and hub views. */
static sg_rotation_live live_with(const char *const *ids, size_t count, const char *const *hub_ids, size_t hub_count) {
  sg_rotation_live l = live_of(ids, count);
  l.hub_ids = hub_ids;
  l.hub_count = hub_count;
  return l;
}

/* The view shown at `ms` with no input, in a calm and fresh status. */
static const char *at(sg_rotation *r, uint64_t ms, const sg_rotation_live *l) { return sg_rotation_showing(r, CALM, 1, ms, 0, l); }

static void test_calm_turns_in_order(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  sg_rotation_live l = live_of(ids, 2);
  unsigned index = 99, count = 99;
  CHECK_INT(sg_rotation_parse("status a b", &r), 0);
  CHECK_STR(at(&r, 1000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 1000, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 3);
  CHECK_INT(sg_rotation_progress(&r, 5500, &index, &count), 500);
  CHECK_STR(at(&r, 9999, &l), S);
  CHECK_STR(at(&r, 10000, &l), "a");
  CHECK_INT(sg_rotation_progress(&r, 10000, &index, &count), 0);
  CHECK_INT(index, 1);
  CHECK_INT(count, 3);
  /* The bar is full, not over, when a frame is late. */
  CHECK_INT(sg_rotation_progress(&r, 40000, &index, &count), 1000);
  CHECK_STR(at(&r, 19000, &l), "b");
  CHECK_INT(sg_rotation_progress(&r, 19000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(at(&r, 28000, &l), S);
  CHECK_STR(at(&r, 37000, &l), "a");
  /* The configured order, not the order of the ids, and the status where the line puts it. */
  CHECK_INT(sg_rotation_parse("b status a", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(at(&r, 18000, &l), "b");
  CHECK_STR(at(&r, 27000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 27000, &index, &count), 0);
  CHECK_INT(index, 1);
  /* A clock read late does not make up the lost turns: one step per call. */
  CHECK_STR(at(&r, 200000, &l), "a");
  CHECK_STR(at(&r, 200001, &l), "a");
}

static void test_default_9s_and_bounds_5_60(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"};
  sg_rotation_live l = live_of(ids, 1);
  sg_rotation_init(&r);
  CHECK_INT(r.seconds, 9);
  CHECK_INT(r.count, 0);
  CHECK_INT(sg_rotation_parse("a", &r), 0);
  CHECK_INT(r.seconds, 9);
  CHECK_INT(sg_rotation_parse("a:5", &r), 0);
  CHECK_INT(r.seconds, 5);
  /* One time for every view, the status's included. */
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 4999, &l), S);
  CHECK_STR(at(&r, 5000, &l), "a");
  CHECK_STR(at(&r, 10000, &l), S);
  CHECK_INT(sg_rotation_parse("status:60 a", &r), 0);
  CHECK_INT(r.seconds, 60);
  CHECK_INT(sg_rotation_parse("status:60 a:60", &r), 0);
  CHECK_INT(r.seconds, 60);
  CHECK_INT(sg_rotation_parse("a:05", &r), 0);
  CHECK_INT(r.seconds, 5);
  /* Out of range, not a number, empty, or two different times: refused whole, and the result is "no line". */
  CHECK_INT(sg_rotation_parse("a:4", &r), -1);
  CHECK_INT(r.count, 0);
  CHECK_INT(r.seconds, 9);
  CHECK_INT(sg_rotation_parse("a:61", &r), -1);
  CHECK_INT(sg_rotation_parse("a:0", &r), -1);
  CHECK_INT(sg_rotation_parse("a:", &r), -1);
  CHECK_INT(sg_rotation_parse("a:x", &r), -1);
  CHECK_INT(sg_rotation_parse("a:+9", &r), -1);
  CHECK_INT(sg_rotation_parse("a:-9", &r), -1);
  CHECK_INT(sg_rotation_parse("a:9s", &r), -1);
  CHECK_INT(sg_rotation_parse("a:9:9", &r), -1);
  CHECK_INT(sg_rotation_parse("a:009", &r), -1);
  CHECK_INT(sg_rotation_parse("a:99999999999999999999", &r), -1);
  CHECK_INT(sg_rotation_parse(":9", &r), -1);
  CHECK_INT(sg_rotation_parse("a:5 b:6", &r), -1);
  CHECK_INT(r.count, 0);
  CHECK_INT(r.seconds, 9);
}

static void test_pending_inserts_status_every_second_view(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b", "c"};
  sg_rotation_live l = live_of(ids, 3);
  unsigned index, count;
  /* The status's own place in the line is not used. */
  CHECK_INT(sg_rotation_parse("a b status c", &r), 0);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 0, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 6);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 9000, 0, &l), "a");
  CHECK_INT(sg_rotation_progress(&r, 9000, &index, &count), 0);
  CHECK_INT(index, 1);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 18000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 18000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 27000, 0, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 36000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 45000, 0, &l), "c");
  CHECK_INT(sg_rotation_progress(&r, 45000, &index, &count), 0);
  CHECK_INT(index, 5);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 54000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 54000, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 63000, 0, &l), "a");
  /* With one local view: status, it, status, it. */
  l = live_of(ids, 1);
  sg_rotation_init(&r);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 0, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 9000, 0, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 18000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 27000, 0, &l), "a");
  /* A level that turns from calm to pending starts the turn again from the status. */
  l = live_of(ids, 3);
  CHECK_INT(sg_rotation_parse("a b c", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 10000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 19000, 0, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 28000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 37000, 0, &l), "b");
}

static void test_critical_shows_only_status_same_call(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  sg_rotation_live l = live_of(ids, 2);
  unsigned index = 99, count = 99;
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  /* Two seconds into a's time: no time of a's is honoured. */
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 11000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 11000, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 0);
  /* Time does not move it. */
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 100000, 0, &l), S);
  /* Back to calm: the turn starts from the status, for its whole time. */
  CHECK_STR(at(&r, 200000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 200000, &index, &count), 0);
  CHECK_INT(count, 3);
  CHECK_STR(at(&r, 208999, &l), S);
  CHECK_STR(at(&r, 209000, &l), "a");
  /* A level the core does not know is not calm. */
  CHECK_STR(sg_rotation_showing(&r, (sg_level)42, 1, 210000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 210000, &index, &count), 0);
  CHECK_INT(count, 0);
}

static const char *crit(sg_rotation *r, uint64_t ms, int input, const sg_rotation_live *l) {
  return sg_rotation_showing(r, SG_LEVEL_CRITICAL, 1, ms, input, l);
}

static void test_critical_turns_by_hand(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"}, *const hub_ids[] = {"hub-one", "hub-two"}, *const one[] = {"hub-two"};
  sg_rotation_live l = live_with(ids, 1, hub_ids, 2), fewer = live_with(ids, 1, one, 1);
  unsigned index = 99, count = 99;
  sg_rotation_init(&r);
  /* The input of the call that turns critical is not taken: it was for the screen before. */
  CHECK_STR(crit(&r, 0, 1, &l), S);
  /* The order of a calm turn, both ways, wrapping. */
  CHECK_STR(crit(&r, 1000, 1, &l), "hub-one");
  CHECK_STR(crit(&r, 2000, 1, &l), "hub-two");
  CHECK_STR(crit(&r, 3000, 1, &l), "a");
  CHECK_STR(crit(&r, 4000, 1, &l), S);
  CHECK_STR(crit(&r, 5000, -1, &l), "a");
  CHECK_STR(crit(&r, 6000, -1, &l), "hub-two");
  /* It stands until 15 s after the last input, not the turn's 9, and the status then stays. */
  CHECK_INT(sg_rotation_progress(&r, 13500, &index, &count), 500);
  CHECK_INT(index, 2);
  CHECK_INT(count, 4);
  CHECK_STR(crit(&r, 20999, 0, &l), "hub-two");
  CHECK_STR(crit(&r, 21000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 28000, &index, &count), 0);
  CHECK_STR(crit(&r, 36000, 0, &l), S);
  CHECK_STR(crit(&r, 99000, 0, &l), S);
  /* The view on the screen goes: the status, and the next input starts from it. */
  CHECK_STR(crit(&r, 100000, 1, &l), "hub-one");
  CHECK_STR(crit(&r, 100001, 0, &fewer), S);
  CHECK_STR(crit(&r, 100002, 1, &fewer), "hub-two");
  /* No view to turn to, a status that is not fresh: the status. */
  CHECK_STR(crit(&r, 100003, 1, NULL), S);
  CHECK_STR(crit(&r, 100004, 0, &l), S);
  CHECK_STR(crit(&r, 100005, 1, &l), "hub-one");
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 0, 100006, 1, &l), S);
  /* The alert is over: the turn starts from the status. */
  CHECK_STR(crit(&r, 100007, 0, &l), S);
  CHECK_STR(crit(&r, 100008, 1, &l), "hub-one");
  CHECK_STR(at(&r, 100009, &l), S);
}

static void test_a_new_alert_brings_the_status_back(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  sg_rotation_live l = live_of(ids, 2);
  sg_rotation_init(&r);
  sg_rotation_alerts(&r, 1);
  CHECK_STR(crit(&r, 0, 0, &l), S);
  CHECK_STR(crit(&r, 1000, 1, &l), "a");
  /* The same number again changes nothing. */
  sg_rotation_alerts(&r, 1);
  CHECK_STR(crit(&r, 2000, 0, &l), "a");
  /* One more: the status, and an input of that very call was for the view, not for the alert. */
  sg_rotation_alerts(&r, 2);
  CHECK_STR(crit(&r, 3000, 1, &l), S);
  CHECK_STR(crit(&r, 4000, 1, &l), "a");
}

static void test_unknown_or_stale_shows_only_status(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"};
  sg_rotation_live l = live_of(ids, 1);
  unsigned index, count;
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_UNKNOWN, 1, 9001, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 9001, &index, &count), 0);
  CHECK_INT(count, 0);
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_UNKNOWN, 1, 9002, 1, &l), S);
  CHECK_STR(at(&r, 10000, &l), S);
  CHECK_STR(at(&r, 19000, &l), "a");
  /* A calm status that is not fresh is no status to turn with. */
  CHECK_STR(sg_rotation_showing(&r, CALM, 0, 19001, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 19001, &index, &count), 0);
  CHECK_INT(count, 0);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 0, 19002, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 0, 50000, -1, &l), S);
}

static void test_dead_views_are_skipped(void) {
  sg_rotation r;
  static const char *const ac[] = {"a", "c"};
  static const char *const bc[] = {"c", "b"};
  static const char *const abc[] = {"a", "b", "c"};
  sg_rotation_live l = live_of(ac, 2);
  unsigned index, count;
  CHECK_INT(sg_rotation_parse("status a b c", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(count, 3);
  CHECK_STR(at(&r, 9000, &l), "a");
  /* b is passed over without waiting. */
  CHECK_STR(at(&r, 18000, &l), "c");
  CHECK_INT(sg_rotation_progress(&r, 18000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(at(&r, 27000, &l), S);
  CHECK_STR(at(&r, 36000, &l), "a");
  /* a goes while it is on the screen: the status at once, for its whole time, and then the turn goes on after a. */
  l = live_of(bc, 2);
  CHECK_STR(at(&r, 38000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 38000, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_STR(at(&r, 46999, &l), S);
  CHECK_STR(at(&r, 47000, &l), "b");
  CHECK_STR(at(&r, 56000, &l), "c");
  /* Taking a card off and putting it back changes nobody's turn. */
  l = live_of(abc, 3);
  CHECK_STR(at(&r, 65000, &l), S);
  CHECK_STR(at(&r, 74000, &l), "a");
  /* The last view goes while it is on the screen: the status has stood in its place, and is not shown twice in a
   * row where its own place comes next. */
  CHECK_STR(at(&r, 83000, &l), "b");
  CHECK_STR(at(&r, 92000, &l), "c");
  l = live_of(abc, 2);
  CHECK_STR(at(&r, 93000, &l), S);
  CHECK_STR(at(&r, 102000, &l), "a");
  /* The same with no line, where the order is the ids'. */
  sg_rotation_init(&r);
  l = live_of(abc, 3);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(at(&r, 18000, &l), "b");
  l = live_of(ac, 2);
  CHECK_STR(at(&r, 19000, &l), S);
  CHECK_STR(at(&r, 28000, &l), "c");
  /* Under a pending decision a local view that goes gives way to the status too, and the turn goes on after it. */
  CHECK_INT(sg_rotation_parse("a b c", &r), 0);
  l = live_of(abc, 3);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 0, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 9000, 0, &l), "a");
  l = live_of(bc, 2);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 10000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 10000, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 4);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 19000, 0, &l), "b");
}

static void test_nothing_live_means_status_and_no_progress(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"};
  static const char *const other[] = {"x"};
  sg_rotation_live none = live_of(NULL, 0);
  sg_rotation_live l = live_of(ids, 1);
  unsigned index = 99, count = 99;
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &none), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 0);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 50000, 1, &none), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 60000, -1, &none), S);
  CHECK_INT(sg_rotation_progress(&r, 60000, &index, &count), 0);
  CHECK_INT(count, 0);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 70000, 0, NULL), S);
  CHECK_INT(sg_rotation_progress(&r, 70000, &index, &count), 0);
  CHECK_INT(count, 0);
  /* A live view appears: the turn starts from the status, which stands for its whole time from then. */
  CHECK_STR(at(&r, 100000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 100000, &index, &count), 0);
  CHECK_INT(count, 2);
  CHECK_STR(at(&r, 108999, &l), S);
  CHECK_STR(at(&r, 109000, &l), "a");
  /* A line whose local views are none of the live ones turns nothing. */
  CHECK_INT(sg_rotation_parse("status a", &r), 0);
  l = live_of(other, 1);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 9000, 1, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 9000, &index, &count), 0);
  CHECK_INT(count, 0);
}

static void test_input_next_prev_wraps(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  sg_rotation_live l = live_of(ids, 2);
  CHECK_INT(sg_rotation_parse("status a b", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 1000, 1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 2000, 1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 3000, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 4000, -1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 5000, -1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 6000, -1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 7000, -1, &l), "b");
  /* The view chosen stands for its whole time from the input, and the turn goes on from it. */
  CHECK_STR(at(&r, 15999, &l), "b");
  CHECK_STR(at(&r, 16000, &l), S);
  /* Only 1 and -1 are inputs. */
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 17000, 2, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 18000, -7, &l), S);
  /* Under a pending decision the inputs walk the same turn the time does. */
  sg_rotation_init(&r);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 0, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 1000, 1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 2000, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 3000, 1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 4000, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 5000, 1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 6000, -1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 7000, -1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 8000, -1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 9000, -1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 10000, -1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 11000, -1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 20000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 29000, 0, &l), "a");
  /* An input in the call in which the turn starts belongs to a screen that is gone. */
  sg_rotation_init(&r);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 0, 1, &l), S);
}

static void test_status_cannot_be_removed(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  sg_rotation_live l = live_of(ids, 2);
  char line[1024];
  size_t n;
  int i;
  /* Not named: it is put first. */
  CHECK_INT(sg_rotation_parse("a b", &r), 0);
  CHECK_INT(r.count, 3);
  CHECK_STR(r.ids[0], S);
  CHECK_STR(r.ids[1], "a");
  CHECK_STR(r.ids[2], "b");
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(at(&r, 18000, &l), "b");
  CHECK_STR(at(&r, 27000, &l), S);
  /* Named twice, or an id named twice: it counts at its first place. */
  CHECK_INT(sg_rotation_parse("  b\tstatus  a b status a  ", &r), 0);
  CHECK_INT(r.count, 3);
  CHECK_STR(r.ids[0], "b");
  CHECK_STR(r.ids[1], S);
  CHECK_STR(r.ids[2], "a");
  /* Twelve views, the status among them, is the most; the status put first counts. */
  CHECK_INT(sg_rotation_parse("a b c d e f g h i j k", &r), 0);
  CHECK_INT(r.count, 12);
  CHECK_INT(sg_rotation_parse("a b c d e f g h i j k l", &r), -1);
  CHECK_INT(sg_rotation_parse("status a b c d e f g h i j k l", &r), -1);
  CHECK_INT(sg_rotation_parse("a b c d e f g h i j k a b c status", &r), 0);
  CHECK_INT(r.count, 12);
  /* The longest line: twelve ids of 24, each with its time, spaces between. */
  line[0] = '\0';
  for (i = 0; i < 12; i++) {
    char id[40];
    if (i == 0) snprintf(id, sizeof id, "status:60");
    else snprintf(id, sizeof id, " %c%023d:60", 'a' + i, i);
    strcat(line, id);
  }
  CHECK_INT(sg_rotation_parse(line, &r), 0);
  CHECK_INT(r.count, 12);
  CHECK_INT(r.seconds, 60);
  CHECK_INT((long long)strlen(r.ids[11]), 24);
  /* Pad it with spaces to the most a line may be, then one byte more. */
  n = strlen(line);
  while (n < SG_ROTATION_LINE_MAX) line[n++] = ' ';
  line[n] = '\0';
  CHECK_INT(sg_rotation_parse(line, &r), 0);
  line[n++] = ' ';
  line[n] = '\0';
  CHECK_INT(sg_rotation_parse(line, &r), -1);
  CHECK_INT(r.count, 0);
  /* A line far longer than any, of one id repeated, is refused without being read to its end. */
  memset(line, 'a', sizeof line - 1);
  line[sizeof line - 1] = '\0';
  CHECK_INT(sg_rotation_parse(line, &r), -1);
  for (i = 0; i + 2 < (int)sizeof line; i += 2) { line[i] = 'a'; line[i + 1] = ' '; }
  CHECK_INT(sg_rotation_parse(line, &r), -1);
  /* An id of 25, an id that is not one, an empty line, no line. */
  CHECK_INT(sg_rotation_parse("abcdefghijklmnopqrstuvwxy", &r), -1);
  CHECK_INT(sg_rotation_parse("abcdefghijklmnopqrstuvwx", &r), 0);
  CHECK_INT(sg_rotation_parse("a B", &r), -1);
  CHECK_INT(sg_rotation_parse("a_b", &r), -1);
  CHECK_INT(sg_rotation_parse("a,b", &r), -1);
  CHECK_INT(sg_rotation_parse("a\nb", &r), -1);
  CHECK_INT(sg_rotation_parse("", &r), -1);
  CHECK_INT(sg_rotation_parse("   ", &r), -1);
  CHECK_INT(sg_rotation_parse(NULL, &r), -1);
  CHECK_INT(r.count, 0);
  CHECK_INT(r.seconds, 9);
  /* The status alone is a line: nothing turns. */
  CHECK_INT(sg_rotation_parse("status", &r), 0);
  CHECK_INT(r.count, 1);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 0, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 50000, 0, &l), S);
}

static void test_no_line_means_all_live_cards_by_id(void) {
  sg_rotation r;
  static const char *const ids[] = {"zeta", "alpha", "m-1", "Bad", "abcdefghijklmnopqrstuvwxy", "", NULL, "alpha", "m"};
  sg_rotation_live l = live_of(ids, 9);
  unsigned index, count;
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  /* status, alpha, m, m-1, zeta: byte order, each once, and nothing that is not an id. */
  CHECK_INT(count, 5);
  CHECK_STR(at(&r, 9000, &l), "alpha");
  CHECK_STR(at(&r, 18000, &l), "m");
  CHECK_STR(at(&r, 27000, &l), "m-1");
  CHECK_INT(sg_rotation_progress(&r, 27000, &index, &count), 0);
  CHECK_INT(index, 3);
  CHECK_STR(at(&r, 36000, &l), "zeta");
  CHECK_STR(at(&r, 45000, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 46000, -1, &l), "zeta");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 47000, 1, &l), S);
  /* A refused line is no line. */
  CHECK_INT(sg_rotation_parse("zeta:4", &r), -1);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "alpha");
}

static void test_card_named_status_is_refused(void) {
  sg_rotation r;
  static const char *const only[] = {"status"};
  static const char *const with[] = {"status", "a", "status"};
  sg_rotation_live l = live_of(only, 1);
  unsigned index, count;
  /* A live id "status" is no card: it is not a second status view, and alone it turns nothing. */
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(count, 0);
  l = live_of(with, 3);
  CHECK_STR(at(&r, 1000, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 1000, &index, &count), 0);
  CHECK_INT(count, 2);
  CHECK_STR(at(&r, 10000, &l), "a");
  CHECK_STR(at(&r, 19000, &l), S);
  CHECK_STR(at(&r, 28000, &l), "a");
  /* The same under a line that names the status. */
  CHECK_INT(sg_rotation_parse("a status", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(count, 2);
  CHECK_STR(at(&r, 9000, &l), "a");
  CHECK_STR(at(&r, 18000, &l), S);
  /* The status view's id with a capital, or as part of a longer one, is just an id. */
  CHECK_INT(sg_rotation_parse("Status", &r), -1);
  CHECK_INT(sg_rotation_parse("status-1", &r), 0);
  CHECK_INT(r.count, 2);
  CHECK_STR(r.ids[0], S);
  CHECK_STR(r.ids[1], "status-1");
}

/* ---- hub views ---- */

/* The views shown one turn after another from `ms`, `n` of them, each 9 seconds, at `level`. */
static int turn_is(sg_rotation *r, sg_level level, uint64_t ms, const sg_rotation_live *l, const char *const *want, unsigned n) {
  unsigned i;
  int same = 1;
  for (i = 0; i < n; i++) {
    const char *got = sg_rotation_showing(r, level, 1, ms + 9000u * i, 0, l);
    if (strcmp(got, want[i]) != 0) {
      printf("  turn %u: got \"%s\" want \"%s\"\n", i, got, want[i]);
      same = 0;
    }
  }
  return same;
}

static void test_hub_views_stand_after_the_status(void) {
  sg_rotation r;
  static const char *const ids[] = {"b", "a"};
  static const char *const hubs[] = {"hub-z", "hub-y"};
  static const char *const calm[] = {S, "hub-z", "hub-y", "a", "b", S, "hub-z"};
  sg_rotation_live l = live_with(ids, 2, hubs, 2);
  unsigned index, count;
  /* In the order the hub sent them, never sorted; then the local views in the order of their ids. */
  sg_rotation_init(&r);
  CHECK(turn_is(&r, CALM, 0, &l, calm, 7));
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 5);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  CHECK_INT(sg_rotation_progress(&r, 9000, &index, &count), 0);
  CHECK_INT(index, 1);
  CHECK_STR(at(&r, 18000, &l), "hub-y");
  CHECK_INT(sg_rotation_progress(&r, 18000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(at(&r, 27000, &l), "a");
  CHECK_INT(sg_rotation_progress(&r, 27000, &index, &count), 0);
  CHECK_INT(index, 3);
  /* With no local view the hub views turn by themselves. */
  {
    static const char *const only[] = {S, "hub-z", "hub-y", S};
    sg_rotation_live h = live_with(NULL, 0, hubs, 2);
    sg_rotation_init(&r);
    CHECK(turn_is(&r, CALM, 0, &h, only, 4));
  }
}

static void test_hub_views_with_a_line(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "b"};
  static const char *const hubs[] = {"hub-z", "hub-y"};
  static const char *const first[] = {S, "hub-z", "hub-y", "b", "a", S};
  static const char *const middle[] = {S, "hub-z", "hub-y", "a", "b", S, "hub-z"};
  static const char *const unnamed[] = {S, "hub-z", "hub-y", "b", S};
  sg_rotation_live l = live_with(ids, 2, hubs, 2);
  unsigned index, count;
  /* A line does not hide the hub views: they stand right after the status. */
  CHECK_INT(sg_rotation_parse("status b a", &r), 0);
  CHECK(turn_is(&r, CALM, 0, &l, first, 6));
  /* Wherever the line puts the status: b, the status, the hub views, a; the turn starts from the status. */
  CHECK_INT(sg_rotation_parse("b status a", &r), 0);
  CHECK(turn_is(&r, CALM, 0, &l, middle, 7));
  CHECK_INT(sg_rotation_parse("b status a", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(index, 1);
  CHECK_INT(count, 5);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  CHECK_INT(sg_rotation_progress(&r, 9000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(at(&r, 18000, &l), "hub-y");
  CHECK_INT(sg_rotation_progress(&r, 18000, &index, &count), 0);
  CHECK_INT(index, 3);
  CHECK_STR(at(&r, 27000, &l), "a");
  CHECK_INT(sg_rotation_progress(&r, 27000, &index, &count), 0);
  CHECK_INT(index, 4);
  CHECK_STR(at(&r, 36000, &l), "b");
  CHECK_INT(sg_rotation_progress(&r, 36000, &index, &count), 0);
  CHECK_INT(index, 0);
  /* A local view the line does not name is not shown; the hub views are. */
  CHECK_INT(sg_rotation_parse("b", &r), 0);
  CHECK(turn_is(&r, CALM, 0, &l, unnamed, 5));
  /* Next and previous walk the same turn, wrapping, the hub views included. */
  CHECK_INT(sg_rotation_parse("b status a", &r), 0);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 1000, -1, &l), "b");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 2000, -1, &l), "a");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 3000, -1, &l), "hub-y");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 4000, -1, &l), "hub-z");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 5000, -1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 6000, 1, &l), "hub-z");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 7000, 1, &l), "hub-y");
  CHECK_STR(sg_rotation_showing(&r, CALM, 1, 8000, 1, &l), "a");
}

static void test_hub_views_under_a_pending_decision(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"};
  static const char *const hubs[] = {"hub-z", "hub-y"};
  static const char *const pending[] = {S, "hub-z", S, "hub-y", S, "a", S, "hub-z"};
  static const char *const no_local[] = {S, "hub-z", S, "hub-y", S, "hub-z"};
  static const char *const line[] = {S, "a", S, "hub-z", S, "hub-y", S, "a"};
  sg_rotation_live l = live_with(ids, 1, hubs, 2);
  unsigned index, count;
  sg_rotation_init(&r);
  CHECK(turn_is(&r, PENDING, 0, &l, pending, 8));
  sg_rotation_init(&r);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 0, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 0, &index, &count), 0);
  CHECK_INT(index, 0);
  CHECK_INT(count, 6);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 9000, 0, &l), "hub-z");
  CHECK_INT(sg_rotation_progress(&r, 9000, &index, &count), 0);
  CHECK_INT(index, 1);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 18000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 18000, &index, &count), 0);
  CHECK_INT(index, 2);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 27000, 0, &l), "hub-y");
  CHECK_INT(sg_rotation_progress(&r, 27000, &index, &count), 0);
  CHECK_INT(index, 3);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 36000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 36000, &index, &count), 0);
  CHECK_INT(index, 4);
  CHECK_STR(sg_rotation_showing(&r, PENDING, 1, 45000, 0, &l), "a");
  CHECK_INT(sg_rotation_progress(&r, 45000, &index, &count), 0);
  CHECK_INT(index, 5);
  {
    sg_rotation_live h = live_with(NULL, 0, hubs, 2);
    sg_rotation_init(&r);
    CHECK(turn_is(&r, PENDING, 0, &h, no_local, 6));
  }
  /* A line that puts the status after a local view: the hub views still come right after the status's place. */
  CHECK_INT(sg_rotation_parse("a status", &r), 0);
  CHECK(turn_is(&r, PENDING, 0, &l, line, 8));
}

static void test_hub_views_only_while_views_turn(void) {
  sg_rotation r;
  static const char *const hubs[] = {"hub-z"};
  sg_rotation_live l = live_with(NULL, 0, hubs, 1);
  unsigned index = 99, count = 99;
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  /* Critical and unknown: the status, in this very call, and nothing turns. */
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 10000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 10000, &index, &count), 0);
  CHECK_INT(count, 0);
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 50000, 0, &l), S);
  CHECK_STR(at(&r, 60000, &l), S);
  CHECK_STR(at(&r, 69000, &l), "hub-z");
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_UNKNOWN, 1, 70000, 0, &l), S);
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_UNKNOWN, 1, 99000, 1, &l), S);
  /* A status that is not fresh. */
  CHECK_STR(at(&r, 100000, &l), S);
  CHECK_STR(at(&r, 109000, &l), "hub-z");
  CHECK_STR(sg_rotation_showing(&r, CALM, 0, 110000, 0, &l), S);
  CHECK_INT(sg_rotation_progress(&r, 110000, &index, &count), 0);
  CHECK_INT(count, 0);
}

static void test_hub_views_that_go(void) {
  sg_rotation r;
  static const char *const ids[] = {"a"};
  static const char *const zy[] = {"hub-z", "hub-y", "hub-x"};
  static const char *const zx[] = {"hub-z", "hub-x"};
  sg_rotation_live l = live_with(ids, 1, zy, 3);
  sg_rotation_live none = live_with(ids, 1, NULL, 0);
  sg_rotation_live fewer = live_with(ids, 1, zx, 2);
  unsigned index, count;
  /* The device drops its hub views while one is on the screen: the status at once, for its whole time; then the
   * turn goes on with the local views. */
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  CHECK_STR(at(&r, 12000, &none), S);
  CHECK_INT(sg_rotation_progress(&r, 12000, &index, &count), 0);
  CHECK_INT(count, 2);
  CHECK_STR(at(&r, 20999, &none), S);
  CHECK_STR(at(&r, 21000, &none), "a");
  CHECK_STR(at(&r, 30000, &none), S);
  /* With the only views gone, nothing turns. */
  {
    sg_rotation_live only = live_with(NULL, 0, zy, 3);
    sg_rotation_live gone = live_with(NULL, 0, NULL, 0);
    sg_rotation_init(&r);
    CHECK_STR(at(&r, 0, &only), S);
    CHECK_STR(at(&r, 9000, &only), "hub-z");
    CHECK_STR(at(&r, 9500, &gone), S);
    CHECK_INT(sg_rotation_progress(&r, 9500, &index, &count), 0);
    CHECK_INT(count, 0);
  }
  /* An answer taken without the view on the screen: the status at once, then the one that took its place. */
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  CHECK_STR(at(&r, 18000, &l), "hub-y");
  CHECK_STR(at(&r, 19000, &fewer), S);
  CHECK_STR(at(&r, 28000, &fewer), "hub-x");
  CHECK_STR(at(&r, 37000, &fewer), "a");
  /* An answer that holds the view on the screen again keeps it there, and its time goes on. */
  sg_rotation_init(&r);
  CHECK_STR(at(&r, 0, &l), S);
  CHECK_STR(at(&r, 9000, &l), "hub-z");
  CHECK_STR(at(&r, 12000, &fewer), "hub-z");
  CHECK_STR(at(&r, 17999, &fewer), "hub-z");
  CHECK_STR(at(&r, 18000, &fewer), "hub-x");
}

static void test_hub_ids_are_checked(void) {
  sg_rotation r;
  static const char *const ids[] = {"a", "hub-z"};
  static const char *const hubs[] = {"hub-z", NULL, "b", "hub-z", "hub-y", "status", "hub-"};
  static const char *const want[] = {S, "hub-z", "hub-y", "a", S};
  sg_rotation_live l = live_with(ids, 2, hubs, 7);
  /* A hub view's id among the local views is not a local view; a hub list entry that is not a hub view's id, or is
   * there twice, is passed over. */
  sg_rotation_init(&r);
  CHECK(turn_is(&r, CALM, 0, &l, want, 5));
  /* A line cannot name a hub view. */
  CHECK_INT(sg_rotation_parse("status hub-x a", &r), -1);
  CHECK_INT(r.count, 0);
  CHECK_INT(sg_rotation_parse("hub-x", &r), -1);
  CHECK_INT(sg_rotation_parse("a hub-a:10", &r), -1);
  CHECK_INT(sg_rotation_parse("a hub", &r), 0);
  CHECK_INT(sg_rotation_parse("a hubx", &r), 0);
}

/* The example of the spec (10.5): the rotation `a status b` with two hub views. */
static void test_the_spec_example(void) {
  sg_rotation r;
  static const char *const ids[] = {"b", "a"};
  static const char *const hubs[] = {"hub-one", "hub-two"};
  static const char *const calm[] = {S, "hub-one", "hub-two", "b", "a", S};
  static const char *const pending[] = {S, "a", S, "hub-one", S, "hub-two", S, "b", S, "a"};
  sg_rotation_live l = live_with(ids, 2, hubs, 2);
  CHECK_INT(sg_rotation_parse("a status b", &r), 0);
  CHECK(turn_is(&r, CALM, 0, &l, calm, 6));
  CHECK_INT(sg_rotation_parse("a status b", &r), 0);
  CHECK(turn_is(&r, PENDING, 0, &l, pending, 10));
}

void test_rotation(void) {
  test_calm_turns_in_order();
  test_default_9s_and_bounds_5_60();
  test_pending_inserts_status_every_second_view();
  test_critical_shows_only_status_same_call();
  test_critical_turns_by_hand();
  test_a_new_alert_brings_the_status_back();
  test_unknown_or_stale_shows_only_status();
  test_dead_views_are_skipped();
  test_nothing_live_means_status_and_no_progress();
  test_input_next_prev_wraps();
  test_status_cannot_be_removed();
  test_no_line_means_all_live_cards_by_id();
  test_card_named_status_is_refused();
  test_hub_views_stand_after_the_status();
  test_hub_views_with_a_line();
  test_hub_views_under_a_pending_decision();
  test_hub_views_only_while_views_turn();
  test_hub_views_that_go();
  test_hub_ids_are_checked();
  test_the_spec_example();
}
