#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# sg-send-number, with a stand-in sg-card on PATH that writes down its arguments and sends nothing.
#   tests/send_number_test.sh [path/to/sg-send-number]      (tools/sg-send-number by default)
# The script is run by sh, or by the shell named in $TEST_SHELL (TEST_SHELL=dash, for one without bash's habits).
# The texts with $(...) and backticks in single quotes are meant to stay as they are.
# shellcheck disable=SC2016
set -u
here=$(cd "$(dirname "$0")" && pwd)
SEND="${1:-$here/../tools/sg-send-number}"
T=$(mktemp -d) || exit 2
trap 'rm -rf "$T"' EXIT
mkdir "$T/bin" "$T/work"
# Each argument in brackets, so that spaces and empty arguments show. The stand-in exits as $T/rc says (0 if none).
cat > "$T/bin/sg-card" <<STANDIN
#!/bin/sh
for a in "\$@"; do printf '[%s]' "\$a"; done > "$T/args"
printf '\n' >> "$T/args"
exit "\$(cat "$T/rc" 2>/dev/null || echo 0)"
STANDIN
chmod 755 "$T/bin/sg-card"
PATH="$T/bin:$PATH"
export PATH
failures=0
pass() { echo "ok   $1"; }
fail() { echo "FAIL $1"; failures=$((failures + 1)); }

# sent NAME EXPECTED ARGS...: sg-send-number ARGS exits 0 and calls sg-card with EXPECTED.
sent() {
  name="$1" want="$2"
  shift 2
  rm -f "$T/args"
  (cd "$T/work" && "${TEST_SHELL:-sh}" "$SEND" "$@") 2>"$T/err"
  rc=$?
  if [ "$rc" != 0 ]; then fail "$name (exit $rc: $(cat "$T/err"))"; return; fi
  got=$(cat "$T/args" 2>/dev/null)
  if [ "$got" != "$want" ]; then fail "$name"; printf '  want %s\n  got  %s\n' "$want" "$got"; return; fi
  pass "$name"
}

# nothing NAME EXIT ARGS...: sg-send-number exits EXIT, says why in one line of its own on stderr (the command may
# say more), and sg-card is not called.
nothing() {
  name="$1" want="$2"
  shift 2
  rm -f "$T/args"
  (cd "$T/work" && "${TEST_SHELL:-sh}" "$SEND" "$@") 2>"$T/err"
  rc=$?
  if [ "$rc" != "$want" ]; then fail "$name (exit $rc, wanted $want)"; return; fi
  if [ -e "$T/args" ]; then fail "$name (sg-card was called: $(cat "$T/args"))"; return; fi
  if [ "$(grep -c '^sg-send-number: ' "$T/err")" != 1 ]; then fail "$name (did not say why in one line: $(cat "$T/err"))"; return; fi
  pass "$name"
}

sent "the first number, as a ring of its total" \
  '[set][quota][--eyebrow][Quota][--line][*62%* of the week used][--ring][62]' \
  quota --eyebrow Quota --line '*{p}%* of the week used' --of 100 -- echo "used 62 of 100"
sent "without --of: a horizon, the number as printed" \
  '[set][q][--eyebrow][Queue][--line][17 waiting][--horizon]' \
  q --eyebrow Queue --line '{n} waiting' -- printf 'queue: 17 jobs, 3 failed\n'
sent "a decimal" \
  '[set][d][--eyebrow][Disk][--line][62.5 GB, 31%][--ring][31]' \
  d --eyebrow Disk --line '{n} GB, {p}%' --of 200 -- echo "62.5"
sent "rounding" \
  '[set][d][--eyebrow][Disk][--line][33][--ring][33]' \
  d --eyebrow Disk --line '{p}' --of 3 -- echo 1
sent "half rounds up" \
  '[set][d][--eyebrow][Disk][--line][1][--ring][1]' \
  d --eyebrow Disk --line '{p}' --of 200 -- echo 1
sent "above 100 is 100" \
  '[set][d][--eyebrow][Disk][--line][250 of 200][--ring][100]' \
  d --eyebrow Disk --line '{n} of 200' --of 200 -- echo 250
sent "below 0 is 0" \
  '[set][d][--eyebrow][Balance][--line][-7, 0%][--ring][0]' \
  d --eyebrow Balance --line '{n}, {p}%' --of 10 -- echo "-7 left"
sent "a dash inside a word is not a sign" \
  '[set][d][--eyebrow][Disk][--line][1][--horizon]' \
  d --eyebrow Disk --line '{n}' -- echo "web-1 at 50"
sent "thousands separators are not read" \
  '[set][d][--eyebrow][Mail][--line][1][--horizon]' \
  d --eyebrow Mail --line '{n}' -- echo "1,234 messages"
sent "a template with no placeholder" \
  '[set][d][--eyebrow][Disk][--line][Disk is fine][--ring][40]' \
  d --eyebrow Disk --line 'Disk is fine' --of 50 -- echo 20
sent "a placeholder more than once, and in --more" \
  '[set][d][--eyebrow][Disk][--line][20 and 20][--more][40% of {total}][--ring][40][--ttl][600]' \
  d --eyebrow Disk --line '{n} and {n}' --more '{p}% of {total}' --of 50 --ttl 600 -- echo 20
sent "network options go to sg-card first" \
  '[--to][192.0.2.1][--sender][abcd1234][--secret-file][/x][set][d][--eyebrow][Disk][--line][5][--horizon]' \
  --to 192.0.2.1 --sender abcd1234 --secret-file /x d --eyebrow Disk --line '{n}' -- echo 5

# The output is data: nothing in it is run, expanded or read as an option.
sent "shell metacharacters in the output" \
  '[set][m][--eyebrow][M][--line][42][--horizon]' \
  m --eyebrow M --line '{n}' -- printf '%s\n' '$(touch made-by-dollar) `touch made-by-backtick`; touch made-by-semicolon * 42'
set -- "$T"/work/made*
if [ -e "$1" ]; then fail "the output was run"; else pass "the output was not run"; fi
sent "an output that starts with a dash" \
  '[set][m][--eyebrow][M][--line][-5][--horizon]' \
  m --eyebrow M --line '{n}' -- printf '%s\n' '-5 --ring 99'
sent "a template with metacharacters is text" \
  '[set][m][--eyebrow][$(id)][--line][`id` 3 *][--horizon]' \
  m --eyebrow '$(id)' --line '`id` {n} *' -- echo 3

# Nothing is sent.
nothing "no number in the output" 1 q --eyebrow Q --line '{n}' -- echo "no digits here"
nothing "no output at all" 1 q --eyebrow Q --line '{n}' -- true
nothing "a failing command" 1 q --eyebrow Q --line '{n}' -- sh -c 'echo 42; exit 3'
nothing "a number too long to compute with" 1 q --eyebrow Q --line '{p}' --of 100 -- echo 1234567890123456
nothing "a command that cannot be found" 1 q --eyebrow Q --line '{n}' -- ./no-such-command
nothing "{p} without --of" 64 q --eyebrow Q --line '{p}%' -- echo 5
nothing "--of that is not a number" 64 q --eyebrow Q --line '{p}' --of ten -- echo 5
nothing "--of zero" 64 q --eyebrow Q --line '{p}' --of 0 -- echo 5
nothing "no command" 64 q --eyebrow Q --line '{n}' --
nothing "no --" 64 q --eyebrow Q --line '{n}' echo 5
nothing "no --eyebrow" 64 q --line '{n}' -- echo 5

# Exponent forms are not read: nothing is sent. An "e" that is not one is text as before.
for out in "5e" "5 e3" "5east" "62errors" "5 events"; do
  want=${out%%[!0-9]*}
  sent "an e that is not an exponent: $out" "[set][x][--eyebrow][X][--line][$want][--horizon]" x --eyebrow X --line '{n}' -- echo "$out"
done
for out in "1.5e3" "1E-9" "2e+6" "1e999" "took 1.5e+06 s"; do
  nothing "an exponent form: $out" 1 x --eyebrow X --line '{n}' -- echo "$out"
  if grep -q 'exponent' "$T/err"; then pass "  and it says so"; else fail "  and it says so (said: $(cat "$T/err"))"; fi
done

# A card program that is not there, or cannot be run: said in our words, and the command is not run.
for card in "$T/no-such-card" "$T/not-executable" "no-such-sg-card-anywhere"; do
  : > "$T/not-executable"
  rm -f "$T/work/ran"
  rm -f "$T/args"
  (cd "$T/work" && SG_CARD="$card" "${TEST_SHELL:-sh}" "$SEND" x --eyebrow X --line '{n}' -- sh -c 'touch ran; echo 5') 2>"$T/err"
  rc=$?
  if [ "$rc" = 1 ] && [ ! -e "$T/work/ran" ] && [ "$(wc -l < "$T/err" | tr -d ' ')" = 1 ] && grep -qF "$card" "$T/err"; then
    pass "no card program at $card: exit 1, the command not run, one line naming it"
  else
    fail "no card program at $card (exit $rc, ran: $([ -e "$T/work/ran" ] && echo yes || echo no), said: $(cat "$T/err"))"
  fi
done

# sg-card's refusal is passed on.
echo 1 > "$T/rc"
rm -f "$T/args"
(cd "$T/work" && "${TEST_SHELL:-sh}" "$SEND" q --eyebrow Q --line '{n}' -- echo 5) 2>/dev/null
rc=$?
if [ "$rc" = 1 ] && [ -e "$T/args" ]; then pass "sg-card's exit is the script's"; else fail "sg-card's exit is the script's (exit $rc)"; fi
rm -f "$T/rc"

echo
if [ "$failures" = 0 ]; then echo "send_number_test: all passed"; else echo "send_number_test: $failures failed"; fi
[ "$failures" = 0 ]
