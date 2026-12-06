#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# What deploy/install.sh takes as the hub address, checked before it looks at anything else on the machine:
#   tests/install_args_test.sh [path/to/install.sh]
# Run as a user that is not root: an address that is taken stops at "run as root", and nothing is installed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
INSTALL="${1:-$here/../deploy/install.sh}"
if [ "$(id -u)" = 0 ]; then
  echo "not as root: an address that is taken would be installed" >&2
  exit 2
fi
failures=0
nl='
'
# refused NAME ADDRESS: the address is refused as an address (usage, exit 2).
refused() {
  out=$(sh "$INSTALL" "$2" 2>&1)
  code=$?
  case "$code:$out" in
    2:usage:*) echo "ok   $1" ;;
    *) echo "FAIL $1 (exit $code: $out)"; failures=$((failures + 1)) ;;
  esac
}
# taken NAME ADDRESS: the address passes; the installer goes on to ask for root.
taken() {
  out=$(sh "$INSTALL" "$2" 2>&1)
  code=$?
  case "$code:$out" in
    "2:run as root") echo "ok   $1" ;;
    *) echo "FAIL $1 (exit $code: $out)"; failures=$((failures + 1)) ;;
  esac
}
taken "a host" "https://hub.example"
taken "a host and a port" "https://hub.example:8443"
refused "a second line that would be a second hub in the configuration" "https://hub.example${nl}hub = https://other.example"
refused "a line break at the end" "https://hub.example${nl}"
refused "a line break at the start" "${nl}https://hub.example"
refused "a port of 0" "https://hub.example:0"
refused "a port above 65535" "https://hub.example:65536"
refused "plain http" "http://hub.example"
echo "$failures failed"
[ "$failures" = 0 ]
