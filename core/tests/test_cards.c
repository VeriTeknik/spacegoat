/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "sg/core.h"
#include "t.h"

#define FULL "{\"title\":\"Claude\",\"value\":\"62%\",\"note\":\"resets 14:00\",\"bar\":62,\"ttl_s\":900}"
#define MIN "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60}"

static int parse(const char *body, sg_card *out) { return sg_card_parse(body, strlen(body), out); }

static void test_id(void) {
  CHECK(sg_card_id_ok("claude"));
  CHECK(sg_card_id_ok("a"));
  CHECK(sg_card_id_ok("build-7-status"));
  CHECK(sg_card_id_ok("abcdefghijklmnopqrstuvwx")); /* 24 */
  CHECK(!sg_card_id_ok("abcdefghijklmnopqrstuvwxy"));
  CHECK(!sg_card_id_ok(""));
  CHECK(!sg_card_id_ok("Claude"));
  CHECK(!sg_card_id_ok("a b"));
  CHECK(!sg_card_id_ok("a/b"));
  CHECK(!sg_card_id_ok(".."));
  CHECK(!sg_card_id_ok("a_b"));
  CHECK(!sg_card_id_ok(NULL));
  /* The prefix "hub-" is the hub service's, refused as the status view's id is. */
  CHECK(!sg_card_id_ok("status"));
  CHECK(!sg_card_id_ok("hub-x"));
  CHECK(!sg_card_id_ok("hub-"));
  CHECK(!sg_card_id_ok("hub-abcdefghij0123456789"));
  CHECK(sg_card_id_ok("hub"));
  CHECK(sg_card_id_ok("hubx"));
  CHECK(sg_card_id_ok("x-hub-"));
  CHECK(sg_card_id_ok("my-hub-1"));
}

static void test_parse(void) {
  sg_card c;
  CHECK_INT(parse(FULL, &c), 0);
  CHECK_STR(c.title, "Claude");
  CHECK_STR(c.value, "62%");
  CHECK_STR(c.note, "resets 14:00");
  CHECK_INT(c.bar, 62);
  CHECK_INT(c.ttl_s, 900);
  CHECK_INT(parse(MIN, &c), 0);
  CHECK_STR(c.note, "");
  CHECK_INT(c.bar, -1);
  /* Any order, spaces, an empty note, a bar that says "none". */
  CHECK_INT(parse(" { \"ttl_s\" : 86400 , \"bar\" : null , \"note\" : \"\" , \"value\" : \"0\" , \"title\" : \"\xc3\x87\xc4\xb1kt\xc4\xb1\" } ", &c), 0);
  CHECK_STR(c.title, "\xc3\x87\xc4\xb1kt\xc4\xb1");
  CHECK_INT(c.bar, -1);
  CHECK_INT(parse("{\"title\":\"T\",\"value\":\"V\",\"bar\":0,\"ttl_s\":60}", &c), 0);
  CHECK_INT(c.bar, 0);
  CHECK_INT(parse("{\"title\":\"T\",\"value\":\"V\",\"bar\":100,\"ttl_s\":60}", &c), 0);
  CHECK_INT(c.bar, 100);
}

static void test_refused(void) {
  static const char *const bad[] = {
    "",
    "[]",
    "{}",
    "{\"title\":\"T\",\"value\":\"V\"}",                               /* no ttl */
    "{\"title\":\"T\",\"ttl_s\":60}",                                  /* no value */
    "{\"value\":\"V\",\"ttl_s\":60}",                                  /* no title */
    "{\"title\":\"\",\"value\":\"V\",\"ttl_s\":60}",                   /* empty title */
    "{\"title\":\"T\",\"value\":\"\",\"ttl_s\":60}",                   /* empty value */
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":59}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":86401}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":\"60\"}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60.0}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":-60}",
    "{\"title\":\"T\",\"value\":\"V\",\"bar\":101,\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"bar\":-1,\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"bar\":\"50\",\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"bar\":true,\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60,\"colour\":\"red\"}", /* an unknown field */
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60,\"id\":\"x\"}",       /* the id is in the address, not here */
    "{\"title\":\"T\",\"title\":\"U\",\"value\":\"V\",\"ttl_s\":60}",    /* twice */
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60,\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60} x",                 /* something after it */
    "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60}{}",
    "{\"title\":\"T\\n\",\"value\":\"V\",\"ttl_s\":60}",                /* an escape that is not \" or \\ */
    "{\"title\":\"T\\u0041\",\"value\":\"V\",\"ttl_s\":60}",
    "{\"title\":\"T\x01\",\"value\":\"V\",\"ttl_s\":60}",               /* a control character */
    "{\"title\":\"T\xff\",\"value\":\"V\",\"ttl_s\":60}",               /* not UTF-8 */
    "{\"title\":123,\"value\":\"V\",\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":[\"V\"],\"ttl_s\":60}",
    "{\"title\":\"T\",\"value\":\"V\",\"note\":null,\"ttl_s\":60}",
    "{\"title\":\"123456789012345678901234567890123\",\"value\":\"V\",\"ttl_s\":60}", /* 33 */
    "{\"title\":\"T\",\"value\":\"1234567890123456789012345\",\"ttl_s\":60}",         /* 25 */
    "{\"title\":\"T\",\"value\":\"V\",\"note\":\"1234567890123456789012345678901234567890123456789\",\"ttl_s\":60}", /* 49 */
  };
  sg_card c;
  size_t i, k;
  for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
    memset(&c, 0x55, sizeof c);
    CHECK(parse(bad[i], &c) != 0);
    /* Nothing of a refused card is left to be used. */
    for (k = 0; k < sizeof c; k++) if (((const unsigned char *)&c)[k]) break;
    CHECK_INT(k, sizeof c);
  }
  /* The limits themselves are allowed, counted in letters and not in bytes. */
  CHECK_INT(parse("{\"title\":\"\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e"
                  "\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\xc5\x9e\","
                  "\"value\":\"123456789012345678901234\",\"ttl_s\":60}", &c), 0);
  /* Too long a body is refused before it is read. */
  {
    static char big[SG_CARD_BODY_MAX + 64];
    size_t n = (size_t)snprintf(big, sizeof big, "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60");
    while (n < SG_CARD_BODY_MAX) big[n++] = ' ';
    big[n++] = '}';
    CHECK(sg_card_parse(big, n, &c) != 0);
    CHECK_INT(sg_card_parse(big, SG_CARD_BODY_MAX - 1, &c) != 0, 1); /* cut short */
  }
}

static sg_card card(const char *title, uint32_t ttl) {
  sg_card c;
  char body[160];
  snprintf(body, sizeof body, "{\"title\":\"%s\",\"value\":\"1\",\"ttl_s\":%u}", title, (unsigned)ttl);
  CHECK_INT(parse(body, &c), 0);
  return c;
}

static void test_table(void) {
  sg_cards t;
  sg_card c = card("A", 60);
  char id[16];
  int i;
  sg_cards_init(&t);
  CHECK_INT(t.count, 0);
  CHECK_INT(sg_cards_set(&t, "Bad Id", &c, 100), SG_CARDS_BAD);
  CHECK_INT(sg_cards_set(&t, "a", &c, 100), SG_CARDS_OK);
  CHECK_INT(t.count, 1);
  /* The same id again takes the place of the first. */
  c = card("B", 120);
  CHECK_INT(sg_cards_set(&t, "a", &c, 110), SG_CARDS_OK);
  CHECK_INT(t.count, 1);
  CHECK_STR(t.cards[0].title, "B");
  for (i = 1; i < SG_CARDS_MAX; i++) {
    snprintf(id, sizeof id, "c%d", i);
    CHECK_INT(sg_cards_set(&t, id, &c, 110), SG_CARDS_OK);
  }
  CHECK_INT(t.count, SG_CARDS_MAX);
  /* The ninth is refused; one already there can still be replaced. */
  CHECK_INT(sg_cards_set(&t, "ninth", &c, 110), SG_CARDS_FULL);
  CHECK_INT(sg_cards_set(&t, "c3", &c, 110), SG_CARDS_OK);
  CHECK_INT(t.count, SG_CARDS_MAX);
  CHECK_INT(sg_cards_clear(&t, "c3"), 1);
  CHECK_INT(sg_cards_clear(&t, "c3"), 0);
  CHECK_INT(sg_cards_clear(&t, "nope"), 0);
  CHECK_INT(t.count, SG_CARDS_MAX - 1);
  CHECK_INT(sg_cards_set(&t, "ninth", &c, 110), SG_CARDS_OK);
  /* A card lives for its time and not a second longer. */
  sg_cards_expire(&t, 110 + 119);
  CHECK_INT(t.count, SG_CARDS_MAX);
  sg_cards_expire(&t, 110 + 120);
  CHECK_INT(t.count, 0);
  {
    /* Nothing of an expired card stays in memory. */
    size_t k;
    for (k = 0; k < sizeof t.cards; k++) if (((const unsigned char *)t.cards)[k]) break;
    CHECK_INT(k, sizeof t.cards);
  }
  {
    /* The id may be the held card's own field: a card that expires as it is set, and moves the others in the table,
     * does not change which id is set. */
    sg_card short_lived = card("S", 60), kept = card("K", 120);
    sg_cards_init(&t);
    CHECK_INT(sg_cards_set(&t, "a", &short_lived, 0), SG_CARDS_OK);
    CHECK_INT(sg_cards_set(&t, "b", &kept, 0), SG_CARDS_OK);
    CHECK_INT(sg_cards_set(&t, t.cards[1].id, &kept, 60), SG_CARDS_OK);
    CHECK_INT(t.count, 1);
    CHECK_STR(t.cards[0].id, "b");
  }
}

static void test_turns(void) {
  sg_cards t;
  sg_card a = card("A", 3600), b = card("B", 3600);
  const sg_card *shown;
  sg_cards_init(&t);
  /* No cards: the status, always. */
  CHECK(sg_cards_showing(&t, 0, 0, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 100, 100000, 1, 0) == NULL);
  sg_cards_set(&t, "a", &a, 0);
  sg_cards_set(&t, "b", &b, 0);
  /* The status stands for 20 seconds first, counted from when a card could first be shown. */
  CHECK(sg_cards_showing(&t, 1, 1000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 20, 20999, 1, 0) == NULL);
  shown = sg_cards_showing(&t, 21, 21000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->title, "A") == 0);
  /* A card stands for 8 seconds, then the status again for 20, then the next card. */
  CHECK(sg_cards_showing(&t, 28, 28999, 1, 0) == shown);
  CHECK(sg_cards_showing(&t, 29, 29000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 48, 48999, 1, 0) == NULL);
  shown = sg_cards_showing(&t, 49, 49000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->title, "B") == 0);
  CHECK(sg_cards_showing(&t, 57, 57000, 1, 0) == NULL);
  shown = sg_cards_showing(&t, 77, 77000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->title, "A") == 0);

  /* The moment the status is not calm, fresh and confirmed, the card is gone; and the 20 seconds start over
   * when it is again. */
  CHECK(sg_cards_showing(&t, 78, 78000, 0, 0) == NULL);
  CHECK(sg_cards_showing(&t, 79, 79000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 98, 98999, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 99, 99000, 1, 0) != NULL);
  /* Anything the person does brings the status back, and it stays for its 20 seconds. */
  CHECK(sg_cards_showing(&t, 100, 100000, 1, 1) == NULL);
  CHECK(sg_cards_showing(&t, 119, 119999, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 120, 120000, 1, 0) != NULL);
  /* The card on the screen is cleared: the status, at once. */
  shown = sg_cards_showing(&t, 121, 121000, 1, 0);
  CHECK(shown != NULL);
  {
    /* Which one it is is read before it is cleared: clearing wipes what `shown` points at. */
    const char *id = shown && strcmp(shown->title, "A") == 0 ? "a" : "b";
    sg_cards_clear(&t, id);
  }
  CHECK(sg_cards_showing(&t, 122, 122000, 1, 0) == NULL);
  /* A card that runs out while it is shown goes too. */
  sg_cards_init(&t);
  a = card("A", 60);
  sg_cards_set(&t, "a", &a, 0);
  CHECK(sg_cards_showing(&t, 0, 0, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 59, 20000, 1, 0) != NULL);
  CHECK(sg_cards_showing(&t, 60, 21000, 1, 0) == NULL);
  CHECK_INT(t.count, 0);
  /* A clock that went backwards shows the status. */
  sg_cards_init(&t);
  a = card("A", 3600);
  sg_cards_set(&t, "a", &a, 1000);
  CHECK(sg_cards_showing(&t, 1000, 500000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1021, 520000, 1, 0) != NULL);
  CHECK(sg_cards_showing(&t, 1022, 100, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1023, 200, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1043, 20100, 1, 0) != NULL);
  /* Also while the status is standing: no card comes early. */
  sg_cards_init(&t);
  sg_cards_set(&t, "a", &a, 1000);
  CHECK(sg_cards_showing(&t, 1000, 500000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1001, 100, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1002, 20099, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 1021, 20100, 1, 0) != NULL);
  /* The status is on the screen at least 70 percent of the time. */
  {
    unsigned card_ms = 0, total = 0;
    uint64_t ms;
    sg_cards_init(&t);
    sg_cards_set(&t, "a", &a, 0);
    sg_cards_set(&t, "b", &b, 0);
    for (ms = 0; ms < 600000; ms += 100) {
      if (sg_cards_showing(&t, ms / 1000, ms, 1, 0)) card_ms += 100;
      total += 100;
    }
    CHECK(card_ms * 100u <= total * 30u);
    CHECK(card_ms > 0);
  }
}

static void test_edges(void) {
  sg_cards t;
  sg_card c, a = card("A", 3600), b = card("B", 3600), d = card("C", 3600);
  const sg_card *shown;
  /* The ends of the id alphabet. */
  CHECK(sg_card_id_ok("az09-"));
  CHECK(!sg_card_id_ok("a{"));
  CHECK(!sg_card_id_ok("a`"));
  CHECK(!sg_card_id_ok("a/"));
  CHECK(!sg_card_id_ok("a:"));
  /* A note of exactly 48 letters; a body of exactly 1024 bytes. */
  CHECK_INT(parse("{\"title\":\"T\",\"value\":\"V\",\"note\":\"123456789012345678901234567890123456789012345678\",\"ttl_s\":60}", &c), 0);
  {
    static char big[SG_CARD_BODY_MAX + 8];
    size_t n = (size_t)snprintf(big, sizeof big, "{\"title\":\"T\",\"value\":\"V\",\"ttl_s\":60");
    while (n < SG_CARD_BODY_MAX - 1) big[n++] = ' ';
    big[n++] = '}';
    CHECK_INT(n, SG_CARD_BODY_MAX);
    CHECK_INT(sg_card_parse(big, n, &c), 0);
  }
  /* A card that did not come through the parser is checked all the same. */
  sg_cards_init(&t);
  c = a; c.title[0] = 0;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.value[0] = 0;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.bar = 101;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.bar = -2;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.ttl_s = 59;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.ttl_s = 86401;
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  /* The first format's names say what the view says, or the card is not taken: a screen that draws one and a screen
   * that draws the other would show two different cards. */
  c = a; c.title[0] = 'Z';
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.value[0] = 'Z';
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; memcpy(c.note, "Z", 2);
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  c = a; c.bar = (int16_t)(c.bar == 50 ? 51 : 50);
  CHECK_INT(sg_cards_set_left(&t, "x", &c, 0, 1), SG_CARDS_BAD);
  c = a; c.view.eyebrow[0] = 'Z';
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_BAD);
  CHECK_INT(sg_cards_set(&t, "x", NULL, 0), SG_CARDS_BAD);
  CHECK_INT(t.count, 0);
  CHECK_INT(sg_cards_set(&t, "x", &a, 0), SG_CARDS_OK);
  CHECK_INT(sg_cards_clear(&t, NULL), 0);
  CHECK_INT(t.count, 1);

  /* The limits themselves are allowed here too, as they are in the parser. */
  sg_cards_init(&t);
  CHECK_INT(parse("{\"title\":\"A\",\"value\":\"1\",\"bar\":100,\"ttl_s\":86400}", &c), 0);
  CHECK_INT(sg_cards_set(&t, "x", &c, 0), SG_CARDS_OK);
  CHECK_INT(sg_cards_set_left(&t, "y", &c, 0, 1), SG_CARDS_OK);
  sg_cards_expire(&t, 0);
  CHECK_INT(t.count, 2);
  sg_cards_expire(&t, 1);
  CHECK_INT(t.count, 1);
  /* A card copied out of the table carries an id of its own; the id it is put under is the one that counts. */
  c = t.cards[0];
  CHECK_INT(sg_cards_set(&t, "y", &c, 0), SG_CARDS_OK);
  CHECK_STR(t.cards[1].id, "y");
  c = t.cards[0];
  CHECK_INT(sg_cards_set(&t, "a-much-longer-id-than-x", &c, 0), SG_CARDS_OK);
  c = t.cards[2];
  CHECK_INT(sg_cards_set(&t, "q", &c, 0), SG_CARDS_OK);
  CHECK_STR(t.cards[3].id, "q");

  /* A full table makes room for a new card when one of its cards has had its time, without anyone asking first. */
  sg_cards_init(&t);
  {
    int i;
    char id[16];
    c = card("short", 60);
    CHECK_INT(sg_cards_set(&t, "old", &c, 0), SG_CARDS_OK);
    for (i = 1; i < SG_CARDS_MAX; i++) {
      snprintf(id, sizeof id, "k%d", i);
      CHECK_INT(sg_cards_set(&t, id, &a, 0), SG_CARDS_OK);
    }
    CHECK_INT(sg_cards_set(&t, "new", &a, 59), SG_CARDS_FULL);
    CHECK_INT(sg_cards_set(&t, "new", &a, 60), SG_CARDS_OK);
  }

  /* A card handed on with part of its life already spent lives only for what is left. */
  sg_cards_init(&t);
  CHECK_INT(sg_cards_set_left(&t, "a", &a, 1000, 5), SG_CARDS_OK);
  sg_cards_expire(&t, 1004);
  CHECK_INT(t.count, 1);
  sg_cards_expire(&t, 1005);
  CHECK_INT(t.count, 0);
  /* Never longer than it asked for, never for no time. */
  CHECK_INT(sg_cards_set_left(&t, "a", &a, 1000, 3601), SG_CARDS_BAD);
  CHECK_INT(sg_cards_set_left(&t, "a", &a, 1000, 0), SG_CARDS_BAD);

  /* Turns go by the cards' ids, so that taking a card off and putting it back does not change whose turn it is:
   * a sender that clears and sets again every few seconds starves no card, its own included. */
  sg_cards_init(&t);
  sg_cards_set(&t, "a", &a, 0);
  sg_cards_set(&t, "b", &b, 0);
  sg_cards_set(&t, "c", &d, 0);
  CHECK(sg_cards_showing(&t, 0, 0, 1, 0) == NULL);
  shown = sg_cards_showing(&t, 20, 20000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->id, "a") == 0);
  CHECK(sg_cards_showing(&t, 28, 28000, 1, 0) == NULL);
  /* "b" is next. It is cleared and set again, and so are the others, in another order. */
  sg_cards_clear(&t, "b");
  sg_cards_clear(&t, "a");
  sg_cards_set(&t, "b", &b, 30);
  sg_cards_set(&t, "a", &a, 30);
  shown = sg_cards_showing(&t, 48, 48000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->id, "b") == 0);
  CHECK(sg_cards_showing(&t, 56, 56000, 1, 0) == NULL);
  /* The card whose turn is next is gone: the one after it. */
  sg_cards_clear(&t, "c");
  shown = sg_cards_showing(&t, 76, 76000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->id, "a") == 0);
  /* The card on the screen is sent again: it stays for the rest of its 8 seconds, not longer and not shorter. */
  sg_cards_set(&t, "a", &a, 78);
  CHECK(sg_cards_showing(&t, 80, 80000, 1, 0) != NULL);
  CHECK(sg_cards_showing(&t, 84, 83999, 1, 0) != NULL);
  CHECK(sg_cards_showing(&t, 84, 84000, 1, 0) == NULL);
  /* It is cleared while it is on the screen: the status at once, and for its full 20 seconds. */
  shown = sg_cards_showing(&t, 104, 104000, 1, 0);
  CHECK(shown != NULL && strcmp(shown->id, "b") == 0);
  sg_cards_clear(&t, "b");
  CHECK(sg_cards_showing(&t, 105, 105000, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 124, 124999, 1, 0) == NULL);
  CHECK(sg_cards_showing(&t, 125, 125000, 1, 0) != NULL);
  /* Two frames in one millisecond are one moment. */
  CHECK(sg_cards_showing(&t, 125, 125000, 1, 0) != NULL);
}

void test_cards(void) {
  test_id();
  test_parse();
  test_refused();
  test_table();
  test_turns();
  test_edges();
}
