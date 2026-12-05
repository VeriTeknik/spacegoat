#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The card command's bodies, without a card service: `sg-card set ... --print` writes the body it would send, and
# card_check says whether the device would take it (sg_card_parse and sg_view_from_card).
#   tests/card_cli_test.sh path/to/build      (the directory that holds sg-card and card_check)
# The texts with $(...) and backticks in single quotes are meant to stay as they are.
# shellcheck disable=SC2016
set -u
B="${1:?usage: tests/card_cli_test.sh path/to/build}"
CARD="$B/sg-card"
CHECK="$B/card_check"
if [ ! -x "$CARD" ] || [ ! -x "$CHECK" ]; then echo "build sg-card and card_check first (in $B)"; exit 2; fi
T=$(mktemp -d) || exit 2
trap 'rm -rf "$T"' EXIT
failures=0
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; failures=$((failures + 1)); }

# body NAME EXPECTED ARGS...: sg-card set ARGS --print prints EXPECTED, exits 0, and the device takes it.
body() {
  name="$1" want="$2"
  shift 2
  got=$("$CARD" set "$@" --print 2>"$T/err")
  rc=$?
  if [ "$rc" != 0 ]; then fail "$name (exit $rc: $(cat "$T/err"))"; return; fi
  if [ "$got" != "$want" ]; then fail "$name"; printf '  want %s\n  got  %s\n' "$want" "$got"; return; fi
  if ! printf '%s\n' "$got" | "$CHECK"; then fail "$name (the device would not take it)"; return; fi
  pass "$name"
}

# refused NAME EXIT WORDS ARGS...: sg-card exits EXIT, prints nothing on stdout, and says WORDS on stderr.
refused() {
  name="$1" want="$2" words="$3"
  shift 3
  got=$("$CARD" set "$@" --print 2>"$T/err")
  rc=$?
  if [ "$rc" != "$want" ]; then fail "$name (exit $rc, wanted $want)"; return; fi
  if [ -n "$got" ]; then fail "$name (printed a body)"; return; fi
  if ! grep -qF -- "$words" "$T/err"; then fail "$name (said: $(cat "$T/err"))"; return; fi
  pass "$name"
}

# rep TEXT N: TEXT N times.
rep() {
  r="" k=0
  while [ "$k" -lt "$2" ]; do r="$r$1"; k=$((k + 1)); done
  printf '%s' "$r"
}

E=$(printf '\360\237\230\200')   # a letter of four bytes (U+1F600)

# The first format, as it always was.
body "first format, every field" \
  '{"title":"Quota","value":"62%","note":"resets 14:00","bar":62,"ttl_s":900}' \
  q --title Quota --value "62%" --note "resets 14:00" --bar 62
body "first format, the least it can be" \
  '{"title":"Build","value":"2*3 passed","note":"","bar":null,"ttl_s":600}' \
  b --title Build --value "2*3 passed" --ttl 600

# The second format, every shape.
body "horizon" \
  '{"eyebrow":"Build","line":"main passed","shape":{"kind":"horizon"},"ttl_s":600}' \
  b --eyebrow Build --line "main passed" --horizon --ttl 600
body "ring, emphasis, more and a figure" \
  '{"eyebrow":"Quota","line":"*62%* of the week used","more":"Resets on Monday.","figures":[{"value":"62%","label":"used"}],"shape":{"kind":"ring","fill":62},"ttl_s":3600}' \
  q --eyebrow Quota --line "*62%* of the week used" --more "Resets on Monday." --figure "62%:used" --ring 62 --ttl 3600
body "stream" \
  '{"eyebrow":"Traffic","line":"Well under the limit","shape":{"kind":"stream","fill":0,"peak":100},"ttl_s":900}' \
  t --eyebrow Traffic --line "Well under the limit" --stream 0:100
body "row" \
  '{"eyebrow":"Backups","line":"Step 3 *failed*","shape":{"kind":"row","steps":[{"ok":true},{"ok":true},{"ok":false},{"ok":true}]},"ttl_s":900}' \
  r --eyebrow Backups --line "Step 3 *failed*" --row 1101
body "bodies, a size given and one left out" \
  '{"eyebrow":"Disks","line":"web-1 is *filling*","figures":[{"value":"81%","label":"web-1"},{"value":"40%","label":"web-2"}],"shape":{"kind":"bodies","bodies":[{"name":"web-1","fill":81,"size":2},{"name":"web-2","fill":40,"size":1}]},"ttl_s":300}' \
  d --eyebrow Disks --line "web-1 is *filling*" --figure 81%:web-1 --figure 40%:web-2 --body web-1:81:2 --body web-2:40 --ttl 300
body "constellation" \
  '{"eyebrow":"Services","line":"All answer","shape":{"kind":"constellation","nodes":[{"name":"mail","count":3},{"name":"web","count":0}]},"ttl_s":900}' \
  s --eyebrow Services --line "All answer" --node mail:3 --node web:0
body "the flags in any order" \
  '{"eyebrow":"Build","line":"ok","shape":{"kind":"ring","fill":5},"ttl_s":900}' \
  b --ring 5 --line ok --eyebrow Build

# Colons: the last colon separates, so a value (or a name) may hold colons and a label may not.
body "a figure whose value holds a colon" \
  '{"eyebrow":"Next","line":"Backup at night","figures":[{"value":"02:30","label":"start"}],"shape":{"kind":"horizon"},"ttl_s":900}' \
  n --eyebrow Next --line "Backup at night" --figure 02:30:start --horizon
body "a body and a node whose name holds a colon" \
  '{"eyebrow":"Ports","line":"ok","shape":{"kind":"bodies","bodies":[{"name":"eth0:1","fill":7,"size":3}]},"ttl_s":900}' \
  p --eyebrow Ports --line ok --body eth0:1:7:3
refused "a figure without a colon" 64 "--figure is VALUE:LABEL" x --eyebrow A --line b --figure 62 --horizon
refused "a figure with an empty label" 1 "--figure: the label" x --eyebrow A --line b --figure "62:" --horizon

# Texts: quotes and backslashes are escaped; what a card cannot carry is refused, naming the flag.
body "quotes and backslashes" \
  '{"eyebrow":"Say \"hi\"","line":"C:\\temp\\x","more":"\\\"","shape":{"kind":"horizon"},"ttl_s":900}' \
  x --eyebrow 'Say "hi"' --line 'C:\temp\x' --more '\"' --horizon
body "shell metacharacters are text" \
  '{"eyebrow":"$(id) *","line":"`id`; & | > < ? ~","shape":{"kind":"horizon"},"ttl_s":900}' \
  x --eyebrow '$(id) *' --line '`id`; & | > < ? ~' --horizon
body "a value that starts with a dash is a value" \
  '{"eyebrow":"-x","line":"--ring","shape":{"kind":"horizon"},"ttl_s":900}' \
  x --eyebrow -x --line --ring --horizon
refused "a line break" 1 "--line has a control character" x --eyebrow A --line "$(printf 'a\nb')" --horizon
refused "a tab" 1 "--more has a control character" x --eyebrow A --line b --more "$(printf 'a\tb')" --horizon
refused "a bar over 100" 1 "--bar is a whole number from 0 to 100" x --title A --value b --bar 101
refused "a line break in the first format" 1 "--title has a control character" x --title "$(printf 'a\nb')" --value v
refused "invalid UTF-8" 1 "--eyebrow is not valid UTF-8" x --eyebrow "$(printf 'a\377b')" --line b --horizon
refused "an overlong encoding" 1 "--line is not valid UTF-8" x --eyebrow A --line "$(printf '\300\257')" --horizon
refused "a surrogate" 1 "--figure is not valid UTF-8" x --eyebrow A --line b --figure "$(printf '\355\240\200'):x" --horizon

# The longest texts, in letters of four bytes.
body "eyebrow of 32 and line of 48 letters of four bytes" \
  "{\"eyebrow\":\"$(rep "$E" 32)\",\"line\":\"$(rep "$E" 48)\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":900}" \
  x --eyebrow "$(rep "$E" 32)" --line "$(rep "$E" 48)" --horizon
body "a line of 48 letters of four bytes and its two marks" \
  "{\"eyebrow\":\"A\",\"line\":\"*$(rep "$E" 48)*\",\"shape\":{\"kind\":\"horizon\"},\"ttl_s\":900}" \
  x --eyebrow A --line "*$(rep "$E" 48)*" --horizon
body "more of 96 letters of four bytes, figures at their longest" \
  "{\"eyebrow\":\"A\",\"line\":\"b\",\"more\":\"$(rep "$E" 96)\",\"figures\":[{\"value\":\"$(rep "$E" 8)\",\"label\":\"$(rep "$E" 12)\"}],\"shape\":{\"kind\":\"ring\",\"fill\":100},\"ttl_s\":900}" \
  x --eyebrow A --line b --more "$(rep "$E" 96)" --figure "$(rep "$E" 8):$(rep "$E" 12)" --ring 100
refused "an eyebrow of 33 letters" 1 "--eyebrow is 1 to 32 letters" x --eyebrow "$(rep "$E" 33)" --line b --horizon
refused "a line of 49 letters" 1 "--line is 1 to 48 letters" x --eyebrow A --line "$(rep "$E" 49)" --horizon
refused "a figure label of 13 letters" 1 "--figure: the label is 1 to 12 letters" x --eyebrow A --line b --figure "1:$(rep a 13)" --horizon
refused "over 1024 bytes, every text within its bound" 1 "at most 1024 bytes" \
  x --eyebrow "$(rep "$E" 32)" --line "$(rep "$E" 48)" --more "$(rep "$E" 96)" \
  --figure "$(rep "$E" 8):$(rep "$E" 12)" --figure "$(rep "$E" 8):$(rep "$E" 12)" --figure "$(rep "$E" 8):$(rep "$E" 12)" --horizon

# Emphasis.
refused "one asterisk" 1 "--line has one '*'" x --eyebrow A --line "*ok" --horizon
refused "two pairs" 1 "--line has 4 '*'" x --eyebrow A --line "*a* and *b*" --horizon
refused "an empty pair" 1 "nothing but spaces between" x --eyebrow A --line "ok * *" --horizon

# Numbers and shapes.
refused "a ring over 100" 1 "--ring is a whole number from 0 to 100" x --eyebrow A --line b --ring 101
refused "a ring with a sign" 1 "--ring is a whole number from 0 to 100" x --eyebrow A --line b --ring -1
refused "a stream without its peak" 1 "--stream is FILL:PEAK" x --eyebrow A --line b --stream 5
refused "a row of 10 steps" 1 "--row is 1 to 9 steps" x --eyebrow A --line b --row 1111111111
refused "a row of other characters" 1 "--row is 1 to 9 steps" x --eyebrow A --line b --row 11x
refused "a body of size 4" 1 "--body: the size is 1 to 3" x --eyebrow A --line b --body a:5:4
refused "seven bodies" 1 "at most 6 --body" x --eyebrow A --line b --body a:1 --body a:1 --body a:1 --body a:1 --body a:1 --body a:1 --body a:1
refused "one node" 1 "2 to 7 --node" x --eyebrow A --line b --node a:1
refused "a node count over 999" 1 "--node: the count is a whole number from 0 to 999" x --eyebrow A --line b --node a:1 --node b:1000
refused "four figures" 1 "at most 3 --figure" x --eyebrow A --line b --figure 1:a --figure 1:a --figure 1:a --figure 1:a --horizon
refused "a time to live under 60" 1 "--ttl is 60 to 86400" x --eyebrow A --line b --horizon --ttl 59

# How the command is used.
refused "the two formats mixed" 64 "one or the other" x --title A --value b --ring 5
refused "the two formats mixed, the other way" 64 "one or the other" x --eyebrow A --line b --horizon --bar 5
refused "two shapes" 64 "one shape" x --eyebrow A --line b --ring 5 --horizon
refused "no shape" 64 "one shape" x --eyebrow A --line b
refused "no line" 64 "--eyebrow and --line" x --eyebrow A --horizon
refused "a flag twice" 64 "--eyebrow is given twice" x --eyebrow A --eyebrow B --line b --horizon
refused "an unknown flag" 64 "usage" x --eyebrow A --line b --horizon --tone calm
refused "the id status" 1 "not \"status\"" status --eyebrow A --line b --horizon
refused "an id with a capital" 1 "the id is" Status --eyebrow A --line b --horizon

# card_check itself refuses what it should, so that the checks above mean something.
if printf '%s' '{"eyebrow":"A","line":"b","shape":{"kind":"sphere"},"ttl_s":900}' | "$CHECK"; then
  fail "card_check refuses a sphere"
else
  pass "card_check refuses a sphere"
fi

echo
if [ "$failures" = 0 ]; then echo "card_cli_test: all passed"; else echo "card_cli_test: $failures failed"; fi
[ "$failures" = 0 ]
