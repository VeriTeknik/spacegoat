/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

#define V1 "\"v\":1"
#define CO "\"company\":{\"name\":\"Acme\"}"
#define REV "\"revision\":\"3f9a0c51d2e47b86\""
#define ITEM "{\"kind\":\"vps\",\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"}"
#define CRIT "\"headline\":{\"level\":\"critical\",\"label\":\"unreachable\",\"count\":1," REV ",\"items\":[" ITEM "]}"
#define CALM "\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7," REV ",\"items\":[]}"
#define MON "\"monitored\":{\"total\":7,\"reachable\":6,\"notLive\":0}"
#define FRESH "\"fresh\":true"
#define NAMES "\"showNames\":true"
#define GEN "\"generatedAt\":\"2026-12-01T09:15:30.123Z\""
#define POLL "\"nextPollSeconds\":15"
#define TAIL FRESH "," NAMES "," GEN "," POLL

static char buf[4096];
static sg_status_body out;

static sg_parse_result parse(const char *body) { return sg_status_parse(body, strlen(body), &out); }

/* A body with the given headline object fields and one item list. */
static const char *headline(const char *level, const char *label, const char *count, const char *items) {
  snprintf(buf, sizeof buf, "{" V1 "," CO ",\"headline\":{\"level\":\"%s\",\"label\":\"%s\",\"count\":%s," REV ",\"items\":[%s]}," MON "," TAIL "}",
           level, label, count, items);
  return buf;
}
static const char *company(const char *name) {
  snprintf(buf, sizeof buf, "{" V1 ",\"company\":{\"name\":\"%s\"}," CALM "," MON "," TAIL "}", name);
  return buf;
}
static const char *item(const char *fields) {
  snprintf(buf, sizeof buf, "{" V1 "," CO ",\"headline\":{\"level\":\"critical\",\"label\":\"unreachable\",\"count\":1," REV ",\"items\":[{%s}]}," MON "," TAIL "}", fields);
  return buf;
}
static void repeat(char *dst, const char *unit, unsigned times) {
  dst[0] = 0;
  while (times--) strcat(dst, unit);
}
static int all_zero(const sg_status_body *b) {
  const unsigned char *p = (const unsigned char *)b;
  size_t i;
  for (i = 0; i < sizeof *b; i++) if (p[i]) return 0;
  return 1;
}

static void hint_body(const char *field) {
  snprintf(buf, sizeof buf, "{" V1 "," CO "," CALM "," MON "," TAIL "%s}", field);
}

/* spec/update.md section 6: the hint is read when it is of its form, and a malformed one is skipped as any unknown
 * field is: the body stays a status. */
static void test_update_hint(void) {
  static const char *skipped[] = {",\"update\":{\"counter\":0}", ",\"update\":{\"counter\":-1}", ",\"update\":{\"counter\":1.0}",
                                  ",\"update\":{\"counter\":1e3}", ",\"update\":{\"counter\":\"13\"}", ",\"update\":{\"counter\":13,\"x\":1}",
                                  ",\"update\":{}", ",\"update\":13", ",\"update\":null", ",\"update\":[13]",
                                  ",\"update\":{\"counter\":9007199254740992}", ",\"update\":{\"Counter\":13}",
                                  ",\"update\":{\"counter\":13},\"update\":{\"counter\":13}"};
  size_t i;
  hint_body("");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK_INT(out.update_counter, 0);
  CHECK_INT(out.update_malformed, 0);
  hint_body(",\"update\":{\"counter\":13}");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK_INT(out.update_counter, 13);
  CHECK_INT(out.update_malformed, 0);
  hint_body(", \"update\" : { \"counter\" : 9007199254740991 } ");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK_INT(out.update_counter, 9007199254740991LL);
  CHECK_INT(out.update_malformed, 0);
  /* A skipped field is told apart from an absent one: a hint already held is not dropped for it. */
  for (i = 0; i < sizeof skipped / sizeof skipped[0]; i++) {
    hint_body(skipped[i]);
    CHECK_INT(parse(buf), SG_PARSE_OK);
    CHECK_INT(out.update_counter, 0);
    CHECK_INT(out.update_malformed, 1);
  }
  /* A value that is not JSON at all still makes the body malformed, as for any field. */
  hint_body(",\"update\":{\"counter\":13");
  CHECK_INT(parse(buf), SG_PARSE_MALFORMED);
  hint_body(",\"update\":{\"counter\":013}");
  CHECK_INT(parse(buf), SG_PARSE_MALFORMED);
}

/* The settings field: spec/device.md 7.8. */
static void settings_body(const char *field) {
  snprintf(buf, sizeof buf, "{" V1 "," CO "," CALM "," MON "," TAIL "%s}", field);
}
static int is_default(const sg_device_settings *s) { return s->sound == SG_LOUDNESS_NORMAL && s->quiet == 0 && s->screen_off_s == 0; }

static void test_settings(void) {
  static const struct {
    const char *field;
    sg_loudness sound;
    unsigned quiet, screen_off_s;
  } read[] = {
      {",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600}", SG_LOUDNESS_LOW, 1, 600},
      {",\"settings\":{\"sound\":\"off\",\"quiet\":false,\"screenOff\":0}", SG_LOUDNESS_OFF, 0, 0},
      {",\"settings\":{\"sound\":\"normal\",\"quiet\":false,\"screenOff\":300}", SG_LOUDNESS_NORMAL, 0, 300},
      {",\"settings\":{\"sound\":\"high\",\"quiet\":true,\"screenOff\":1800}", SG_LOUDNESS_HIGH, 1, 1800},
      /* Any order, and the white space JSON allows. */
      {", \"settings\" : { \"screenOff\" : 1800 , \"quiet\" : true , \"sound\" : \"high\" } ", SG_LOUDNESS_HIGH, 1, 1800},
  };
  /* Well-formed within 7.3, but not of the shape: skipped whole, the defaults hold, the body is still a status. */
  static const char *skipped[] = {
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true}",                                   /* a field missing */
      ",\"settings\":{\"sound\":\"low\",\"screenOff\":600}",
      ",\"settings\":{\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"sound\":\"low\"}", /* repeated */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"quiet\":true}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"x\":1}",          /* extra */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"Sound\":\"low\"}",
      ",\"settings\":{\"sou\\u006ed\":\"low\",\"quiet\":true,\"screenOff\":600}",           /* a key spelt otherwise */
      ",\"settings\":{\"sound\":\"loud\",\"quiet\":true,\"screenOff\":600}",                 /* outside the table */
      ",\"settings\":{\"sound\":\"LOW\",\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"\",\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"lo\\u0077\",\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":601}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":900}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":4294967295}",
      ",\"settings\":{\"sound\":1,\"quiet\":true,\"screenOff\":600}",                        /* another type */
      ",\"settings\":{\"sound\":null,\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":[\"low\"],\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":\"true\",\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":1,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":null,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":\"600\"}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600.0}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":6e2}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":-300}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":-0}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":null}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":99999999999}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":{\"s\":600}}",
      ",\"settings\":{}",
      ",\"settings\":null",
      ",\"settings\":true",
      ",\"settings\":600",
      ",\"settings\":\"low\"",
      ",\"settings\":[{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600}]",
      /* `settings` itself twice: neither holds, even when both are of the shape. */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600},\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600},\"settings\":null",
      ",\"settings\":null,\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600}",
  };
  /* A body that breaks a rule of 7.3 inside the field is not a status, wherever it breaks it. */
  static const char *broken[] = {
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":0600}", /* not a JSON number */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600",   /* not closed */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":tru,\"screenOff\":600}",
      ",\"settings\":{\"sound\":\"lo\\qw\",\"quiet\":true,\"screenOff\":600}", /* an escape JSON does not have */
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,}",
      ",\"settings\":{\"sound\":\"low\",\"quiet\":true,\"screenOff\":600,\"x\":[[[[[[[[1]]]]]]]]}", /* ten levels deep */
  };
  size_t i;
  settings_body("");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK(is_default(&out.settings));
  for (i = 0; i < sizeof read / sizeof read[0]; i++) {
    settings_body(read[i].field);
    CHECK_INT(parse(buf), SG_PARSE_OK);
    CHECK_INT(out.settings.sound, read[i].sound);
    CHECK_INT(out.settings.quiet, read[i].quiet);
    CHECK_INT(out.settings.screen_off_s, read[i].screen_off_s);
  }
  for (i = 0; i < sizeof skipped / sizeof skipped[0]; i++) {
    settings_body(skipped[i]);
    CHECK_INT(parse(buf), SG_PARSE_OK);
    CHECK(is_default(&out.settings));
    CHECK_INT(out.level, SG_LEVEL_CALM);
  }
  for (i = 0; i < sizeof broken / sizeof broken[0]; i++) {
    settings_body(broken[i]);
    CHECK_INT(parse(buf), SG_PARSE_MALFORMED);
    CHECK(all_zero(&out));
  }
  /* Before the required fields, as well as after them. */
  snprintf(buf, sizeof buf, "{\"settings\":{\"sound\":\"off\",\"quiet\":false,\"screenOff\":300}," V1 "," CO "," CRIT "," MON "," TAIL "}");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK_INT(out.settings.sound, SG_LOUDNESS_OFF);
  CHECK_INT(out.settings.screen_off_s, 300);
  /* Only a version 1 status carries settings: nothing is taken from a body that is not one, or of another version. */
  snprintf(buf, sizeof buf, "{" V1 "," CO "," CALM "," MON "," FRESH "," NAMES "," POLL ",\"settings\":{\"sound\":\"off\",\"quiet\":true,\"screenOff\":300}}");
  CHECK_INT(parse(buf), SG_PARSE_MALFORMED);
  CHECK(all_zero(&out));
  CHECK_INT(parse("{\"v\":2,\"settings\":{\"sound\":\"off\",\"quiet\":true,\"screenOff\":300}}"), SG_PARSE_VERSION);
  CHECK(all_zero(&out));
  /* The longest field the hub sends fits beside the rest. */
  settings_body(",\"settings\":{\"sound\":\"normal\",\"quiet\":false,\"screenOff\":1800}");
  CHECK_INT(parse(buf), SG_PARSE_OK);
  CHECK_INT(out.settings.screen_off_s, 1800);
}

static void test_example(void) {
  /* The body of the contract's example, byte for byte as the hub sends it (no spaces). */
  static const char body[] =
      "{\"v\":1,\"company\":{\"name\":\"\xc3\x96rnek Teknoloji A.\xc5\x9e.\"},\"headline\":{\"level\":\"critical\","
      "\"label\":\"unreachable\",\"count\":1,\"revision\":\"3f9a0c51d2e47b86\",\"items\":[{\"kind\":\"vps\","
      "\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"}]},\"monitored\":{\"total\":7,\"reachable\":6,"
      "\"notLive\":0},\"fresh\":true,\"showNames\":true,\"generatedAt\":\"2026-12-01T09:15:30.123Z\","
      "\"nextPollSeconds\":15}";
  CHECK_INT(parse(body), SG_PARSE_OK);
  CHECK_STR(out.company, "\xc3\x96rnek Teknoloji A.\xc5\x9e.");
  CHECK_INT(out.level, SG_LEVEL_CRITICAL);
  CHECK_INT(out.label, SG_LABEL_UNREACHABLE);
  CHECK_INT(out.count, 1);
  CHECK_STR(out.revision, "3f9a0c51d2e47b86");
  CHECK_INT(out.item_count, 1);
  CHECK_INT(out.items[0].kind, SG_KIND_VPS);
  CHECK_STR(out.items[0].name, "web-1");
  CHECK_INT(out.items[0].since_unix, 1796116320);
  CHECK_INT(out.total, 7);
  CHECK_INT(out.reachable, 6);
  CHECK_INT(out.not_live, 0);
  CHECK_INT(out.fresh, 1);
  CHECK_INT(out.show_names, 1);
  CHECK_INT(out.next_poll_s, 15);
}

static void test_vocabulary(void) {
  CHECK_INT(parse(headline("calm", "all_calm", "7", "")), SG_PARSE_OK);
  CHECK_INT(out.level, SG_LEVEL_CALM);
  CHECK_INT(out.label, SG_LABEL_ALL_CALM);
  CHECK_INT(parse(headline("decision_pending", "decisions_pending", "2", "")), SG_PARSE_OK);
  CHECK_INT(out.level, SG_LEVEL_DECISION_PENDING);
  CHECK_INT(out.count, 2);
  CHECK_INT(parse(headline("unknown", "no_monitoring", "0", "")), SG_PARSE_OK);
  CHECK_INT(out.label, SG_LABEL_NO_MONITORING);
  CHECK_INT(parse(headline("unknown", "monitoring_paused", "3", "")), SG_PARSE_OK);
  CHECK_INT(out.label, SG_LABEL_MONITORING_PAUSED);
  CHECK_INT(parse(headline("unknown", "monitoring_stale", "0", "")), SG_PARSE_OK);
  CHECK_INT(out.label, SG_LABEL_MONITORING_STALE);
  CHECK_INT(parse(headline("critical", "unreachable", "9", "")), SG_PARSE_OK); /* shrunk: no items */
  CHECK_INT(out.item_count, 0);
  CHECK_INT(out.count, 9);

  /* A word outside the vocabulary, or a pair the contract does not list, is not drawn. */
  CHECK_INT(parse(headline("fine", "all_calm", "7", "")), SG_PARSE_MALFORMED);
  CHECK(all_zero(&out));
  CHECK_INT(parse(headline("calm", "everything", "7", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "unreachable", "7", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("critical", "all_calm", "7", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("unknown", "decisions_pending", "1", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("Calm", "all_calm", "7", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("ca\\\\lm", "all_calm", "7", "")), SG_PARSE_MALFORMED);

  /* Items belong to a critical headline only; elsewhere they are not kept. */
  CHECK_INT(parse(headline("calm", "all_calm", "7", ITEM)), SG_PARSE_OK);
  CHECK_INT(out.item_count, 0);

  /* Stale monitoring data is never calm. */
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON ",\"fresh\":false," NAMES "," GEN "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CRIT "," MON ",\"fresh\":false," NAMES "," GEN "," POLL "}"), SG_PARSE_OK);
  CHECK_INT(out.fresh, 0);
}

static void test_shape(void) {
  /* Any order, JSON white space. */
  CHECK_INT(parse(" {\n\t" POLL " , " GEN ", " NAMES ",\r\n" FRESH ", " MON ", " CALM ", " CO ", " V1 " } \n"), SG_PARSE_OK);
  CHECK_STR(out.company, "Acme");
  CHECK_INT(out.count, 7);
  CHECK_INT(parse("{" V1 ",\"company\":{ \"name\" : \"Acme\" }," CALM ",\"monitored\":{\"notLive\":1,\"total\":3,\"reachable\":2}," TAIL "}"), SG_PARSE_OK);
  CHECK_INT(out.not_live, 1);

  /* A field this version does not know is skipped, whatever it holds. */
  CHECK_INT(parse("{" V1 ",\"later\":{\"a\":[1,{\"b\":null},\"x\\u0041\\n\"],\"c\":-1.5e3}," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_OK);
  CHECK_INT(parse("{" V1 ",\"company\":{\"name\":\"Acme\",\"id\":7}," CALM "," MON "," TAIL ",\"x\":true}"), SG_PARSE_OK);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"ref\":\"abc\",\"name\":null,\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  /* ... as long as it is well-formed JSON: an escape or a number JSON does not have is not. */
  CHECK_INT(parse("{" V1 ",\"later\":\"\\x41\"," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":\"\\u00g1\"," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":1.2.3," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":-," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":01," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":1e," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":[-0.5E-2,1e+9,0]," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_OK);
  /* ... but not without end: nesting deeper than the parser follows is refused. */
  CHECK_INT(parse("{" V1 ",\"later\":[[[[[[[[[1]]]]]]]]]," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":[[[[[[[1]]]]]]]," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_OK);
  CHECK_INT(parse("{" V1 ",\"later\":[[[[[[[[1]]]]]]]]," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"later\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":{\"a\":1}}}}}}}," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_OK);

  /* The same depth is allowed wherever the unknown field sits. */
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"later\":[[[[[[[1]]]]]]],\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7," REV ",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_OK);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"later\":[[[[[[[[1]]]]]]]],\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7," REV ",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);

  /* A known field twice is not a body to choose from. */
  CHECK_INT(parse("{" V1 "," CO "," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," TAIL "," FRESH "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"company\":{\"name\":\"Acme\",\"name\":\"Other\"}," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);

  /* Every field of the contract must be there. */
  CHECK_INT(parse("{" V1 "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," NAMES "," GEN "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," FRESH "," GEN "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," FRESH "," NAMES "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," FRESH "," NAMES "," GEN "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"company\":{}," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7," REV "}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\"," REV ",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM ",\"monitored\":{\"total\":7,\"reachable\":6}," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"name\":\"web-1\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"web-1\"")), SG_PARSE_MALFORMED);

  /* Wrong types. */
  CHECK_INT(parse("{" V1 ",\"company\":\"Acme\"," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 ",\"company\":{\"name\":7}," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON ",\"fresh\":1," NAMES "," GEN "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," FRESH ",\"showNames\":\"true\"," GEN "," POLL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "\"7\"", "")), SG_PARSE_MALFORMED);

  /* Not an object, cut short, or followed by something. */
  CHECK_INT(parse(""), SG_PARSE_MALFORMED);
  CHECK_INT(parse("[]"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," TAIL), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," TAIL "}x"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," TAIL ",}"), SG_PARSE_MALFORMED);
  CHECK_INT(sg_status_parse(NULL, 0, &out), SG_PARSE_MALFORMED);
}

static void test_version(void) {
  /* A version this software does not know is told apart from a broken body, whatever else it holds. */
  CHECK_INT(parse("{\"v\":2,\"anything\":{\"else\":[1,2]}}"), SG_PARSE_VERSION);
  CHECK(all_zero(&out));
  CHECK_INT(parse("{" CO "," CALM "," MON "," TAIL ",\"v\":2}"), SG_PARSE_VERSION);
  CHECK_INT(parse("{\"v\":0}"), SG_PARSE_VERSION);
  CHECK_INT(parse("{" CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{\"v\":\"1\"," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{\"v\":1.0," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{\"v\":1,\"v\":2," CO "," CALM "," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{\"v\":2,\"broken\":}"), SG_PARSE_MALFORMED);
}

static void test_size(void) {
  static char big[SG_STATUS_BODY_MAX + 64];
  size_t base, n;
  /* Exactly the limit is read; one byte more is refused unread. White space pads it. */
  snprintf(big, sizeof big, "{" V1 "," CO "," CALM "," MON "," TAIL "}");
  base = strlen(big);
  for (n = base; n < SG_STATUS_BODY_MAX; n++) big[n] = ' ';
  big[SG_STATUS_BODY_MAX] = 0;
  CHECK_INT(sg_status_parse(big, SG_STATUS_BODY_MAX, &out), SG_PARSE_OK);
  big[SG_STATUS_BODY_MAX] = ' ';
  CHECK_INT(sg_status_parse(big, SG_STATUS_BODY_MAX + 1, &out), SG_PARSE_MALFORMED);
  /* The length is the caller's word: nothing past it is read. */
  CHECK_INT(sg_status_parse(big, base, &out), SG_PARSE_OK);
  CHECK_INT(sg_status_parse(big, base - 1, &out), SG_PARSE_MALFORMED);
}

static void test_items(void) {
  char five[1024], six[1024];
  repeat(five, ITEM ",", 4);
  strcat(five, ITEM);
  repeat(six, ITEM ",", 5);
  strcat(six, ITEM);
  CHECK_INT(parse(headline("critical", "unreachable", "12", five)), SG_PARSE_OK);
  CHECK_INT(out.item_count, 5);
  CHECK_INT(out.count, 12);
  CHECK_STR(out.items[4].name, "web-1");
  CHECK_INT(parse(headline("critical", "unreachable", "12", six)), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("critical", "unreachable", "1", ITEM ",")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("critical", "unreachable", "1", "7")), SG_PARSE_MALFORMED);

  /* Kinds: the four of this version, and anything else is a service. */
  CHECK_INT(parse(item("\"kind\":\"server\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  CHECK_INT(out.items[0].kind, SG_KIND_SERVER);
  CHECK_INT(parse(item("\"kind\":\"domain\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  CHECK_INT(out.items[0].kind, SG_KIND_DOMAIN);
  CHECK_INT(parse(item("\"kind\":\"contract_item\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  CHECK_INT(out.items[0].kind, SG_KIND_CONTRACT_ITEM);
  CHECK_INT(parse(item("\"kind\":\"mailbox\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  CHECK_INT(out.items[0].kind, SG_KIND_SERVICE);
  CHECK_INT(parse(item("\"kind\":7,\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_MALFORMED);

  /* No name: hidden, absent or dropped for size. */
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":null,\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_OK);
  CHECK_STR(out.items[0].name, "");
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"\",\"since\":\"2026-12-01T09:12:00.000Z\"")), SG_PARSE_MALFORMED);

  /* A count smaller than the items listed is a headline that contradicts itself. */
  CHECK_INT(parse(headline("critical", "unreachable", "0", ITEM)), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("critical", "unreachable", "1", ITEM "," ITEM)), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("critical", "unreachable", "2", ITEM "," ITEM)), SG_PARSE_OK);
  CHECK_INT(parse(headline("critical", "unreachable", "0", "")), SG_PARSE_MALFORMED);

  /* "Show service names" off: no name is kept, whatever the body carries. */
  CHECK_INT(parse("{" V1 "," CO "," CRIT "," MON "," FRESH ",\"showNames\":false," GEN "," POLL "}"), SG_PARSE_OK);
  CHECK_INT(out.show_names, 0);
  CHECK_INT(out.item_count, 1);
  CHECK_STR(out.items[0].name, "");
  CHECK_INT(parse("{\"showNames\":false," V1 "," CO "," CRIT "," MON "," FRESH "," GEN "," POLL "}"), SG_PARSE_OK);
  CHECK_STR(out.items[0].name, "");

  /* The time is the one format the hub writes. */
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.00Z\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00.0000Z\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"a\",\"since\":\"2026-12-01T09:12:00+03:00\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"a\",\"since\":\"2026-13-01T09:12:00.000Z\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(item("\"kind\":\"vps\",\"name\":\"a\",\"since\":null")), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO "," CALM "," MON "," FRESH "," NAMES ",\"generatedAt\":\"yesterday\"," POLL "}"), SG_PARSE_MALFORMED);
}

static void test_text(void) {
  char name[512], body[1024];
  /* 64 code points of four bytes each fit; 65 do not. */
  repeat(name, "\xf0\x9f\x90\x90", 64);
  CHECK_INT(parse(company(name)), SG_PARSE_OK);
  CHECK_INT(strlen(out.company), 256);
  repeat(name, "\xf0\x9f\x90\x90", 65);
  CHECK_INT(parse(company(name)), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("")), SG_PARSE_MALFORMED);

  repeat(name, "\xc5\x9e", 48);
  snprintf(body, sizeof body, "\"kind\":\"vps\",\"name\":\"%s\",\"since\":\"2026-12-01T09:12:00.000Z\"", name);
  CHECK_INT(parse(item(body)), SG_PARSE_OK);
  CHECK_INT(strlen(out.items[0].name), 96);
  repeat(name, "\xc5\x9e", 49);
  snprintf(body, sizeof body, "\"kind\":\"vps\",\"name\":\"%s\",\"since\":\"2026-12-01T09:12:00.000Z\"", name);
  CHECK_INT(parse(item(body)), SG_PARSE_MALFORMED);

  /* The two escapes the hub writes are undone; any other escape is not this hub's body. */
  CHECK_INT(parse(company("A \\\"B\\\" C\\\\D")), SG_PARSE_OK);
  CHECK_STR(out.company, "A \"B\" C\\D");
  CHECK_INT(parse(company("A\\nB")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("\\u0041")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("A\\/B")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("A\\")), SG_PARSE_MALFORMED);

  /* Raw control bytes and bytes that are not UTF-8 never reach the screen. */
  CHECK_INT(parse(company("A\tB")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("A\x7f" "B")), SG_PARSE_OK); /* DEL is not a JSON control character; the hub strips it */
  CHECK_INT(parse(company("\xc3")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("\xc3(")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("\x80")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(company("\xc0\xaf")), SG_PARSE_MALFORMED);         /* overlong */
  CHECK_INT(parse(company("\xe0\x80\xaf")), SG_PARSE_MALFORMED);     /* overlong */
  CHECK_INT(parse(company("\xed\xa0\x80")), SG_PARSE_MALFORMED);     /* surrogate */
  CHECK_INT(parse(company("\xf4\x90\x80\x80")), SG_PARSE_MALFORMED); /* past U+10FFFF */
  CHECK_INT(parse(company("\xf0\x9f\x90")), SG_PARSE_MALFORMED);
  {
    /* A NUL inside the body ends nothing: the length does. */
    static const char with_nul[] = "{\"v\":1,\"company\":{\"name\":\"A\0B\"}}";
    CHECK_INT(sg_status_parse(with_nul, sizeof with_nul - 1, &out), SG_PARSE_MALFORMED);
  }

  /* The revision is sixteen lower-case hex digits. */
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"3f9a0c51d2e47b8\",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"3F9A0C51D2E47B86\",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
  CHECK_INT(parse("{" V1 "," CO ",\"headline\":{\"level\":\"calm\",\"label\":\"all_calm\",\"count\":7,\"revision\":\"3f9a0c51d2e47b860\",\"items\":[]}," MON "," TAIL "}"), SG_PARSE_MALFORMED);
}

static void test_numbers(void) {
  CHECK_INT(parse(headline("calm", "all_calm", "0", "")), SG_PARSE_OK);
  CHECK_INT(parse(headline("calm", "all_calm", "4294967295", "")), SG_PARSE_OK);
  CHECK_INT(out.count, 4294967295u);
  CHECK_INT(parse(headline("calm", "all_calm", "4294967296", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "99999999999999999999", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "-1", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "1.5", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "1e3", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "07", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "+7", "")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(headline("calm", "all_calm", "null", "")), SG_PARSE_MALFORMED);
}

/* A field this version does not know: refused only for what JSON itself does not have. */
static const char *later(const char *value) {
  snprintf(buf, sizeof buf, "{" V1 ",\"later\":%s," CO "," CALM "," MON "," TAIL "}", value);
  return buf;
}

static void test_unknown_field_json(void) {
  CHECK_INT(parse(later("\"\\a\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later("\"\\u12\"")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later("+1")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later(".5")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later("1.")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later("--1")), SG_PARSE_MALFORMED);
  CHECK_INT(parse(later("\"a\\/b\"")), SG_PARSE_OK);
  CHECK_INT(parse(later("\"\xc3\xa7\"")), SG_PARSE_OK);
  CHECK_INT(parse(later("\"\\ud83d\\ude00\"")), SG_PARSE_OK);
  CHECK_INT(parse(later("-0")), SG_PARSE_OK);
  CHECK_INT(parse(later("1E3")), SG_PARSE_OK);
  CHECK_INT(parse(later("0.5")), SG_PARSE_OK);
}

void test_status_parse(void) {
  test_example();
  test_vocabulary();
  test_shape();
  test_version();
  test_size();
  test_items();
  test_text();
  test_numbers();
  test_unknown_field_json();
  test_update_hint();
  test_settings();
}
