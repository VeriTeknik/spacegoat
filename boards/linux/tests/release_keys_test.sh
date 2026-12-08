#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The release-key builder (cmake/release-keys.cmake) takes the two keys of one set in canonical text and refuses
# everything else, writing no header: sh tests/release_keys_test.sh
set -u
here="$(cd "$(dirname "$0")/.." && pwd)"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
failures=0
P="test-release-primary ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"
B="test-release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"

run() { cmake -DIN="$work/keys" -DOUT="$work/keys.h" -P "$here/cmake/release-keys.cmake" >/dev/null 2>&1; }

accept() {
  printf '%s\n' "$2" > "$work/keys"; rm -f "$work/keys.h"
  if run && [ -f "$work/keys.h" ]; then echo "ok   accepts $1"; else echo "FAIL refused $1"; failures=$((failures + 1)); fi
}
refuse() {
  printf '%s\n' "$2" > "$work/keys"; rm -f "$work/keys.h"
  if run || [ -f "$work/keys.h" ]; then echo "FAIL accepted $1"; failures=$((failures + 1)); else echo "ok   refuses $1"; fi
}

nl='
'
accept "the test set" "$P$nl$B"
accept "comments and blank lines" "# a comment$nl$nl$B$nl$P"
grep -q '#define SG_RELEASE_KEYS_TEST 1' "$work/keys.h" && echo "ok   a test set says so" || { echo "FAIL a test set does not say so"; failures=$((failures + 1)); }
# A production set is two keys made for this run and thrown away: never a published key. Needs openssl.
fresh() {
  openssl genpkey -algorithm ed25519 -out "$work/k.pem" 2>/dev/null &&
    openssl pkey -in "$work/k.pem" -pubout -outform DER 2>/dev/null | tail -c 32 | base64 | tr '+/' '-_' | tr -d '=\n'
}
F1=$(fresh)
F2=$(fresh)
accept "a production set" "release-primary ed25519:$F1${nl}release-backup ed25519:$F2"
grep -q '#define SG_RELEASE_KEYS_TEST 0' "$work/keys.h" && echo "ok   a production set says so" || { echo "FAIL a production set does not say so"; failures=$((failures + 1)); }
# The published test keys are refused under the production ids, whatever they are called: by their bytes, against every
# key the published vectors name (spec/vectors/update.json).
refuse "the published test pair under the production ids" "release-primary ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg${nl}release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"
refuse "one published test key beside a fresh one" "release-primary ed25519:$F1${nl}release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"
refuse "the published unknown signer under a production id" "release-primary ed25519:JUO5L_EJVRFHatyDadtt3JM2ZaEZeN2hQE7hBmypVZ0${nl}release-backup ed25519:$F2"
refuse "one key" "$P"
refuse "a test id beside a production one" "$P${nl}release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"
refuse "an id twice" "$P$nl$P"
refuse "another id" "$P${nl}test-release-spare ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"
refuse "three keys" "$P$nl$B${nl}release-primary ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"
refuse "a non-canonical spelling (last bits set)" "$P${nl}test-release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdd"
refuse "padding" "$P${nl}test-release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc="
refuse "standard base64" "$P${nl}test-release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L/hLIl5S8kyKWbdc"
refuse "a short key" "$P${nl}test-release-backup ed25519:Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbd"
refuse "no ed25519: prefix" "$P${nl}test-release-backup Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc"
refuse "the same key twice" "$P${nl}test-release-backup ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"
refuse "a key of small order (the neutral element)" "$P${nl}test-release-backup ed25519:AQAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
refuse "a key of small order (order 8)" "$P${nl}test-release-backup ed25519:xxdqcD1N2E-6PAt2DRBnDyogU_osOczGTsf9d5KsA3o"
refuse "a y not below p" "$P${nl}test-release-backup ed25519:7v_______________________________________38"
[ "$failures" -eq 0 ] || { echo "$failures failed"; exit 1; }
echo "all passed"
