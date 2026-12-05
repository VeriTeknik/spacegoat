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
  /* Input does not move it, and time does not either. */
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 12000, 1, &l), S);
  CHECK_STR(sg_rotation_showing(&r, SG_LEVEL_CRITICAL, 1, 12001, -1, &l), S);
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

void test_rotation(void) {
  test_calm_turns_in_order();
  test_default_9s_and_bounds_5_60();
  test_pending_inserts_status_every_second_view();
  test_critical_shows_only_status_same_call();
  test_unknown_or_stale_shows_only_status();
  test_dead_views_are_skipped();
  test_nothing_live_means_status_and_no_progress();
  test_input_next_prev_wraps();
  test_status_cannot_be_removed();
  test_no_line_means_all_live_cards_by_id();
  test_card_named_status_is_refused();
}
