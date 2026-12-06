/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <stdio.h>
#include <string.h>

#include "setup_form.h"

static int failed, checked;
#define CHECK(cond) do { checked++; if (!(cond)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)

#define OWN "10.42.0.1"
#define TOKEN "00112233445566778899aabbccddeeff"
#define POST_HEAD(extra) "POST /save HTTP/1.1\r\nHost: " OWN "\r\nContent-Type: application/x-www-form-urlencoded\r\n" extra "\r\n"

static sg_setup_req head(const char *text, size_t *head_len, size_t *body_len) {
  return sg_setup_parse_head(text, strlen(text), OWN, head_len, body_len);
}

static int save(const char *body, sg_setup_entry *e) { return sg_setup_parse_save(body, strlen(body), TOKEN, e); }

int main(void) {
  size_t hl = 0, bl = 0;
  sg_setup_entry e;
  char page[8192];

  /* ---- the head of a request ---- */
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_PAGE);
  CHECK(hl == strlen("GET / HTTP/1.1\r\nHost: " OWN "\r\n\r\n"));
  CHECK(head("GET / HTTP/1.1\r\nhost:  " OWN " \r\nUser-Agent: x\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_PAGE);
  /* Not whole yet. */
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\n", &hl, &bl) == SG_SETUP_REQ_MORE);
  CHECK(head("", &hl, &bl) == SG_SETUP_REQ_MORE);
  /* A phone looking for the internet, or another path: sent to the page. */
  CHECK(head("GET /generate_204 HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_ELSEWHERE);
  CHECK(head("GET /hotspot-detect.html HTTP/1.0\r\nHost: captive.apple.com\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_ELSEWHERE);
  CHECK(head("GET /other HTTP/1.1\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_ELSEWHERE);
  CHECK(head("GET / HTTP/1.1\r\nHost: evil.example\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_ELSEWHERE);
  CHECK(head("GET / HTTP/1.1\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_ELSEWHERE);
  /* A GET with a body is nothing this page takes. */
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nContent-Length: 3\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);

  /* The form's save. */
  CHECK(head(POST_HEAD("Content-Length: 40\r\n"), &hl, &bl) == SG_SETUP_REQ_SAVE);
  CHECK(bl == 40 && hl == strlen(POST_HEAD("Content-Length: 40\r\n")));
  CHECK(head(POST_HEAD("Content-Length: 1024\r\n"), &hl, &bl) == SG_SETUP_REQ_SAVE);
  CHECK(head(POST_HEAD("Content-Length: 1025\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 0\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD(""), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nContent-Length: 41\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 4x\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nTransfer-Encoding: chunked\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  /* From this page only: the browser says where a form came from. */
  CHECK(head(POST_HEAD("Content-Length: 40\r\nOrigin: http://" OWN "\r\nSec-Fetch-Site: same-origin\r\n"), &hl, &bl) == SG_SETUP_REQ_SAVE);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nOrigin: http://evil.example\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nOrigin: null\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nSec-Fetch-Site: cross-site\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nSec-Fetch-Site: same-site\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  /* To this address, to this path, in this form. */
  CHECK(head("POST /save HTTP/1.1\r\nHost: evil.example\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 40\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("POST / HTTP/1.1\r\nHost: " OWN "\r\nContent-Type: application/x-www-form-urlencoded\r\nContent-Length: 40\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("POST /save HTTP/1.1\r\nHost: " OWN "\r\nContent-Type: text/plain\r\nContent-Length: 40\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("POST /save HTTP/1.1\r\nHost: " OWN "\r\nContent-Type: application/x-www-form-urlencoded; charset=UTF-8\r\nContent-Length: 40\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_SAVE);
  /* One Host and one Origin: with two, which one a browser meant is anyone's guess. A CR is the start of CR LF. */
  CHECK(head("GET / HTTP/1.1\r\nHost: evil.example\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head(POST_HEAD("Content-Length: 40\r\nOrigin: http://" OWN "\r\nOrigin: http://" OWN "\r\n"), &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nX-A: b\rHost: evil\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nTransfer-Encoding : chunked\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nno colon here\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  /* A lone LF inside a head is not a line end, and a head is judged the same whole as byte by byte. */
  CHECK(head("GET / HTTP/1.1\r\nHost: " OWN "\r\nX-A: b\nHost: evil\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  {
    static char at_limit[SG_SETUP_HEAD_MAX + 8];
    size_t n = (size_t)snprintf(at_limit, sizeof at_limit, "GET / HTTP/1.1\r\nHost: " OWN "\r\nX: ");
    memset(at_limit + n, 'a', SG_SETUP_HEAD_MAX - 4 - n);
    memcpy(at_limit + SG_SETUP_HEAD_MAX - 4, "\r\n\r\n", 4);
    CHECK(sg_setup_parse_head(at_limit, SG_SETUP_HEAD_MAX, OWN, &hl, &bl) == SG_SETUP_REQ_PAGE); /* exactly the limit */
    memmove(at_limit + n + 1, at_limit + n, SG_SETUP_HEAD_MAX - n);
    CHECK(sg_setup_parse_head(at_limit, SG_SETUP_HEAD_MAX + 1, OWN, &hl, &bl) == SG_SETUP_REQ_BAD); /* one more */
    CHECK(sg_setup_parse_head(at_limit, SG_SETUP_HEAD_MAX, OWN, &hl, &bl) == SG_SETUP_REQ_BAD);      /* and its start says the same */
  }
  /* No other verb; nothing that is not a request. */
  CHECK(head("PUT /save HTTP/1.1\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("DELETE / HTTP/1.1\r\nHost: " OWN "\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("hello\r\n\r\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  CHECK(head("GET / HTTP/1.1\nHost: " OWN "\n\n", &hl, &bl) == SG_SETUP_REQ_BAD);
  {
    /* A head that never ends is not waited for beyond its limit. */
    static char big[SG_SETUP_HEAD_MAX + 64];
    memset(big, 'a', sizeof big - 1);
    memcpy(big, "GET / HTTP/1.1\r\nX: ", 19);
    CHECK(sg_setup_parse_head(big, SG_SETUP_HEAD_MAX - 1, OWN, &hl, &bl) == SG_SETUP_REQ_MORE);
    CHECK(sg_setup_parse_head(big, SG_SETUP_HEAD_MAX + 1, OWN, &hl, &bl) == SG_SETUP_REQ_BAD);
  }

  /* ---- the form ---- */
  CHECK(save("token=" TOKEN "&ssid=Ev+Agi&pass=parola1234", &e) == 0);
  CHECK(strcmp(e.ssid, "Ev Agi") == 0 && strcmp(e.pass, "parola1234") == 0);
  CHECK(save("ssid=%C3%87ay%26Kahve&pass=a%2Bb%3Dc%25d+e1&token=" TOKEN, &e) == 0);
  CHECK(strcmp(e.ssid, "\xc3\x87" "ay&Kahve") == 0 && strcmp(e.pass, "a+b=c%d e1") == 0);
  /* No password: an open network. An empty one is the same. */
  CHECK(save("token=" TOKEN "&ssid=Acik", &e) == 0 && e.pass[0] == 0);
  CHECK(save("token=" TOKEN "&ssid=Acik&pass=", &e) == 0 && e.pass[0] == 0);
  /* A field without its "=" is not a field that is not there: it is a form that is not this page's. */
  CHECK(save("token=" TOKEN "&ssid=Acik&pass", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid", &e) != 0);
  /* A name that only starts like a field's is another field. */
  CHECK(save("token=" TOKEN "&ssidx=evil&ssid=good&pass=parola1234", &e) == 0 && strcmp(e.ssid, "good") == 0);
  CHECK(save("token=" TOKEN "&ssid=a%2fb&pass=parola%2F1234", &e) == 0 && strcmp(e.ssid, "a/b") == 0 && strcmp(e.pass, "parola/1234") == 0);
  CHECK(save("token=" TOKEN "&ssid=a%z4&pass=parola1234", &e) != 0);
  /* The token is this session's, whole. */
  CHECK(save("token=00112233445566778899aabbccddeef0&ssid=a&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "0&ssid=a&pass=parola1234", &e) != 0);
  CHECK(save("token=0011&ssid=a&pass=parola1234", &e) != 0);
  CHECK(save("ssid=a&pass=parola1234", &e) != 0);
  CHECK(e.ssid[0] == 0 && e.pass[0] == 0);
  /* The name: 1 to 32 bytes, nothing a terminal or a configuration line would act on. */
  CHECK(save("token=" TOKEN "&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=12345678901234567890123456789012&pass=parola1234", &e) == 0);
  CHECK(save("token=" TOKEN "&ssid=123456789012345678901234567890123&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a%0Ab&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a%00b&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a%7Fb&pass=parola1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=-a&pass=parola1234", &e) == 0); /* a name may start with anything; it is never an option */
  /* The password: 8 to 63 printable characters, 64 hexadecimal digits, or none. One that cannot be read is not "none". */
  CHECK(save("token=" TOKEN "&ssid=a&pass=1234567", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=12345678", &e) == 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=123456789012345678901234567890123456789012345678901234567890123", &e) == 0);
  /* 64 characters are a raw WPA2 key: taken when every one is a hexadecimal digit, and passed on as typed. */
  CHECK(save("token=" TOKEN "&ssid=a&pass=0123456789abcdefABCDEF0123456789abcdef0123456789abcdef0123456789", &e) == 0);
  CHECK(strcmp(e.pass, "0123456789abcdefABCDEF0123456789abcdef0123456789abcdef0123456789") == 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=0123456789abcdefABCDEF0123456789abcdef0123456789abcdef012345678g", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=0123456789abcdefABCDEF0123456789abcdef0123456789abcdef01234567+8", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=0123456789abcdefABCDEF0123456789abcdef0123456789abcdef01234567890", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola%0A1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola%C3%A71234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola%7F1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola+%7E1234", &e) == 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola%zz1234", &e) != 0);
  CHECK(save("token=" TOKEN "&ssid=a&pass=parola12%4", &e) != 0);
  CHECK(e.ssid[0] == 0 && e.pass[0] == 0);
  /* Only the bytes that were given are read. */
  CHECK(sg_setup_parse_save("token=" TOKEN "&ssid=abcdef&pass=parola1234XXXX", strlen("token=" TOKEN "&ssid=abcdef&pass=parola1234"), TOKEN, &e) == 0);
  CHECK(strcmp(e.pass, "parola1234") == 0);
  CHECK(sg_setup_parse_save("token=" TOKEN "&ssid=a", SG_SETUP_BODY_MAX + 1, TOKEN, &e) != 0);

  /* ---- the page ---- */
  {
    const char *names[] = {"Ev", "<b>&\"x'", "", NULL};
    size_t n = sg_setup_page(page, sizeof page, TOKEN, 0, names, 3);
    CHECK(n > 0 && n == strlen(page));
    CHECK(strncmp(page, "HTTP/1.1 200 OK\r\n", 17) == 0);
    CHECK(strstr(page, "name=\"token\" value=\"" TOKEN "\"") != NULL);
    CHECK(strstr(page, "<option value=\"Ev\">") != NULL);
    /* A network's name is someone else's text: it is never markup. */
    CHECK(strstr(page, "<b>") == NULL && strstr(page, "&lt;b&gt;&amp;&quot;x&#39;") != NULL);
    CHECK(strstr(page, "Cache-Control: no-store") != NULL && strstr(page, "X-Frame-Options: DENY") != NULL);
    CHECK(strstr(page, "name=\"lang\"") == NULL);
    CHECK(strstr(page, "class=\"e\"") == NULL);
    /* The password field takes a 64-digit key, and says what it takes in both languages. */
    CHECK(strstr(page, "maxlength=\"64\"") != NULL);
    CHECK(strstr(page, "8 ile 63 karakter ya da 64 haneli onaltılık anahtar.") != NULL);
    CHECK(strstr(page, "8 to 63 characters, or a 64-digit hexadecimal key.") != NULL);
    n = sg_setup_page(page, sizeof page, TOKEN, 1, NULL, 0);
    CHECK(n > 0 && strstr(page, "class=\"e\"") != NULL);
    /* The length the head declares is the length of what follows it. */
    {
      const char *cl = strstr(page, "Content-Length: "), *body = strstr(page, "\r\n\r\n");
      unsigned declared = 0;
      CHECK(cl && body && sscanf(cl, "Content-Length: %u", &declared) == 1 && declared == strlen(body + 4));
    }
    CHECK(sg_setup_page(page, 64, TOKEN, 0, NULL, 0) == 0);
    CHECK(sg_setup_saved(page, sizeof page) > 0 && strncmp(page, "HTTP/1.1 200 OK\r\n", 17) == 0);
    CHECK(sg_setup_redirect(page, sizeof page, OWN) > 0 && strstr(page, "Location: http://" OWN "/\r\n") != NULL);
    CHECK(strncmp(page, "HTTP/1.1 302 ", 13) == 0);
    CHECK(sg_setup_refusal(page, sizeof page) > 0 && strncmp(page, "HTTP/1.1 400 ", 13) == 0);
  }

  /* ---- the lines between the service and the display ---- */
  {
    sg_setup_state s;
    char line[96];
    CHECK(sg_setup_state_parse("closed", &s) == 0 && s.phase == SG_SETUP_CLOSED);
    CHECK(sg_setup_state_parse("want", &s) == 0 && s.phase == SG_SETUP_WANTED);
    CHECK(sg_setup_state_parse("trying", &s) == 0 && s.phase == SG_SETUP_TRYING);
    CHECK(sg_setup_state_parse("joined", &s) != 0);
    /* "joined" names the network that was joined, in hex: whoever is at the device sees which one it was. */
    CHECK(sg_setup_state_parse("joined 4576204167c4b1", &s) == 0 && s.phase == SG_SETUP_JOINED && strcmp(s.joined, "Ev Ag\xc4\xb1") == 0);
    CHECK(sg_setup_state_parse("joined 4576", &s) == 0 && strcmp(s.joined, "Ev") == 0);
    CHECK(sg_setup_state_parse("joined ", &s) != 0);
    CHECK(sg_setup_state_parse("joined 457", &s) != 0);
    CHECK(sg_setup_state_parse("joined 45zz", &s) != 0);
    CHECK(sg_setup_state_parse("joined 450a76", &s) != 0); /* nothing a screen would act on */
    CHECK(sg_setup_state_parse("joined 457f", &s) != 0);
    CHECK(sg_setup_state_parse("joined 4576 x", &s) != 0);
    CHECK(sg_setup_state_parse("joined 414141414141414141414141414141414141414141414141414141414141414141", &s) != 0); /* 33 bytes */
    CHECK(s.joined[0] == 0);
    CHECK(sg_setup_state_parse("unavailable", &s) == 0 && s.phase == SG_SETUP_UNAVAILABLE);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 900 0", &s) == 0 && s.phase == SG_SETUP_OPEN);
    CHECK(strcmp(s.name, "SpaceGoat-1234") == 0 && strcmp(s.password, "abcdefghjkmn") == 0 && s.left_s == 900 && s.failed == 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 12 1", &s) == 0 && s.left_s == 12 && s.failed == 1);
    /* Anything else is "closed": a display never shows a network that was not said whole. */
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 900", &s) != 0 && s.phase == SG_SETUP_CLOSED && s.password[0] == 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 short 900 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 901 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 9x 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 007 0", &s) != 0); /* a number is written one way */
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 0 0", &s) == 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 900 2", &s) != 0);
    CHECK(sg_setup_state_parse("open Other-1234 abcdefghjkmn 900 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-12<4 abcdefghjkmn 900 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefgh<kmn 900 0", &s) != 0);
    CHECK(sg_setup_state_parse("open SpaceGoat-1234 abcdefghjkmn 900 0 more", &s) != 0);
    CHECK(sg_setup_state_parse("opened", &s) != 0);
    CHECK(sg_setup_state_parse("", &s) != 0);
    CHECK(sg_setup_state_parse("closed ", &s) != 0);
    /* Written and read back. */
    memset(&s, 0, sizeof s);
    s.phase = SG_SETUP_OPEN;
    strcpy(s.name, "SpaceGoat-0042");
    strcpy(s.password, "abcdefghjkmn");
    s.left_s = 77;
    s.failed = 1;
    CHECK(sg_setup_state_line(line, sizeof line, &s) == strlen("open SpaceGoat-0042 abcdefghjkmn 77 1"));
    CHECK(strcmp(line, "open SpaceGoat-0042 abcdefghjkmn 77 1\n") == 0);
    s.phase = SG_SETUP_TRYING;
    CHECK(sg_setup_state_line(line, sizeof line, &s) == 6 && strcmp(line, "trying\n") == 0);
    memset(&s, 0, sizeof s);
    s.phase = SG_SETUP_JOINED;
    strcpy(s.joined, "Ev Ag\xc4\xb1");
    CHECK(sg_setup_state_line(line, sizeof line, &s) == strlen("joined 4576204167c4b1") && strcmp(line, "joined 4576204167c4b1\n") == 0);
    CHECK(sg_setup_state_line(line, 4, &s) == 0);
  }

  printf("%d checks, %d failed\n", checked, failed);
  return failed ? 1 : 0;
}
