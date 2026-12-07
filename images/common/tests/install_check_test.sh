#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# RAUC's pre-install handler (images/common/rootfs/usr/lib/spacegoat/install-check), with the environment RAUC gives it
# and a stand-in for unsquashfs: it lets a bundle through only when its counter is above the device's `confirmed` and
# `lastFailed` and equals the counter the bundle's own image embeds, and it refuses (exit 10 or more) whatever it cannot
# read. It also lets a bundle through only when its counter is the one sg-update judged and wrote, just before the
# install, to its own runtime directory (a file of sg-update's, 0600, not a link). Runs anywhere with a POSIX sh.
set -u
here=$(cd "$(dirname "$0")" && pwd)
hook="$here/../rootfs/usr/lib/spacegoat/install-check"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin" "$work/bundle"
: > "$work/bundle/rootfs.img"
# unsquashfs -cat <image> etc/spacegoat/image prints what $work/embedded holds; a missing file is a failed read.
cat > "$work/bin/unsquashfs" <<'EOF'
#!/bin/sh
[ "$1" = "-cat" ] && [ -f "$2" ] && [ "$3" = "etc/spacegoat/image" ] && [ -f "$EMBEDDED" ] || exit 1
cat "$EMBEDDED"
EOF
chmod +x "$work/bin/unsquashfs"

me=$(id -un)
failed=0
checked=0
# run <expect: pass|refuse> <state file text or "none"> <meta counter or "unset"> <embedded counter or "none"> <what>
run() {
  expect=$1 state=$2 meta=$3 embedded=$4 what=$5
  rm -f "$work/state" "$work/embedded" "$work/installing" "$work/real-installing"
  # The judged counter, as sg-update writes it: the bundle's counter unless a case says otherwise.
  case ${judged-same} in
    none) ;;
    same) printf '%s\n' "$meta" > "$work/installing" ;;
    link) printf '%s\n' "$meta" > "$work/real-installing"; ln -s "$work/real-installing" "$work/installing" ;;
    *) printf '%b' "$judged" > "$work/installing" ;;
  esac
  [ -e "$work/installing" ] && [ ! -L "$work/installing" ] && chmod "${judged_mode:-0600}" "$work/installing"
  [ "$state" = none ] || printf '%b' "$state" > "$work/state"
  [ "$embedded" = none ] || printf 'family=gosterge\nmodel=test-model\ncounter=%s\nversion=1.0.0\n' "$embedded" > "$work/embedded"
  if [ "$meta" = unset ]; then
    env -u RAUC_META_SPACEGOAT_COUNTER PATH="$work/bin:$PATH" EMBEDDED="$work/embedded" SG_STATE_FILE="$work/state" \
      SG_INSTALLING_FILE="$work/installing" SG_INSTALLING_OWNER="${owner:-$me}" RAUC_BUNDLE_MOUNT_POINT="$work/bundle" sh "$hook" > "$work/out" 2>&1
  else
    env PATH="$work/bin:$PATH" EMBEDDED="$work/embedded" SG_STATE_FILE="$work/state" RAUC_META_SPACEGOAT_COUNTER="$meta" \
      SG_INSTALLING_FILE="$work/installing" SG_INSTALLING_OWNER="${owner:-$me}" RAUC_BUNDLE_MOUNT_POINT="$work/bundle" sh "$hook" > "$work/out" 2>&1
  fi
  rc=$?
  checked=$((checked + 1))
  if [ "$expect" = pass ] && [ "$rc" -eq 0 ]; then return; fi
  if [ "$expect" = refuse ] && [ "$rc" -ge 10 ] && grep -q 'install-check: ' "$work/out"; then return; fi
  failed=$((failed + 1))
  echo "FAIL: $what (exit $rc, expected $expect)"
  sed 's/^/  /' "$work/out"
}

run pass   '12 - -\n'   13 13 'a greater counter installs'
run pass   '12 - 13\n'  14 14 'above lastFailed too'
run pass   '0 - -\n'    1  1  'from a build that is not a release'
run refuse '12 - -\n'   12 12 'the confirmed counter again'
run refuse '12 - -\n'   11 11 'a lower counter'
run refuse '12 - 14\n'  14 14 'the counter that failed'
run refuse '12 - 14\n'  13 13 'below the counter that failed'
run refuse '12 - -\n'   13 14 'a manifest counter the image does not embed'
run refuse '12 - -\n'   13 none 'an image that embeds no description'
run refuse '12 - -\n'   unset 13 'a bundle without the counter'
run refuse '12 - -\n'   '' 13 'an empty counter'
run refuse '12 - -\n'   013 13 'a counter with a leading zero'
run refuse '12 - -\n'   '13 ' 13 'a counter with a space'
run refuse '12 - -\n'   1e3 1e3 'a counter that is not decimal'
run refuse '12 - -\n'   9007199254740992 9007199254740992 'a counter above 2^53 - 1'
run pass   '12 - -\n'   9007199254740991 9007199254740991 'the greatest counter'
run refuse none         13 13 'no state file (the updater has not run its start-up rule)'
run refuse ''           13 13 'an empty state file'
run refuse '12 - -'     13 13 'a state file without its newline'
run refuse '12 - -\n\n' 13 13 'a state file with a second line'
run refuse 'x - -\n'    13 13 'a state file that is not counters'
run refuse '12 13\n'    14 14 'a state file of two fields'
run refuse '12 -  -\n'  13 13 'a state file with two spaces'
run pass   '12 13 -\n'  14 14 'trying is not looked at'

# The counter sg-update judged (spec/update.md section 4) must be the bundle's own.
judged=none; run refuse '12 - -\n' 13 13 'no judged counter from sg-update'; unset judged
judged='14\n'; run refuse '12 - -\n' 13 13 'a bundle whose counter is not the judged one (judged 14, bundle 13)'; unset judged
judged='13'; run refuse '12 - -\n' 13 13 'a judged counter file without its newline'; unset judged
judged='13\n13\n'; run refuse '12 - -\n' 13 13 'a judged counter file of two lines'; unset judged
judged=link; run refuse '12 - -\n' 13 13 'a judged counter that is a link'; unset judged
judged_mode=0644; run refuse '12 - -\n' 13 13 'a judged counter file others may read'; unset judged_mode
owner=nobody; run refuse '12 - -\n' 13 13 'a judged counter file that is not the updater user'"'"'s'; unset owner
judged='13\n'; run pass '12 - -\n' 13 13 'the judged counter, the bundle and its image agree'; unset judged

echo "$((checked - failed))/$checked checks passed"
[ "$failed" -eq 0 ]
