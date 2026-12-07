#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# A production image never carries a test key: build-rootfs.sh --production refuses a RAUC keyring named `test-` or
# holding a certificate whose subject is `test-`, and an updater that embeds the published test release keys; a test
# build takes both. Only the argument checks run (--check-only): nothing is downloaded or built. Needs openssl 3.4 or
# later (test-bundle-keys.sh: -not_before, deterministic ECDSA), as in Debian trixie.
set -u
here=$(cd "$(dirname "$0")" && pwd)
build="$here/../build-rootfs.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

sh "$here/../test-bundle-keys.sh" "$work/test" >/dev/null 2>&1 || { echo "FAIL: test keys could not be made"; exit 1; }
# A keyring that is not named or subjected as the test one, from the third published test key's bytes (64 ... 95,
# spec/README.md): what a production keyring looks like to the check, made here and never kept.
hex=$(i=64; while [ "$i" -lt 96 ]; do printf '%02x' "$i"; i=$((i + 1)); done)
printf 'asn1=SEQUENCE:k\n[k]\nv=INTEGER:1\np=FORMAT:HEX,OCTETSTRING:%s\nc=EXPLICIT:0,OID:prime256v1\n' "$hex" > "$work/k.cnf"
openssl asn1parse -genconf "$work/k.cnf" -out "$work/k.der" -noout && openssl ec -inform DER -in "$work/k.der" -out "$work/k.key" 2>/dev/null &&
  openssl req -new -x509 -key "$work/k.key" -subj /CN=spacegoat-bundle-keyring -days 1 -out "$work/keyring.pem" >/dev/null 2>&1 ||
  { echo "FAIL: the other keyring could not be made"; exit 1; }
cp "$work/keyring.pem" "$work/test-renamed.pem"
cp "$work/test/test-keyring.pem" "$work/renamed.pem"
mkdir -p "$work/prog-test" "$work/prog-release" "$work/prog-none"
printf 'ELF...test-release-primary\0test-release-backup\0' > "$work/prog-test/sg-update"
printf 'ELF...release-primary\0release-backup\0' > "$work/prog-release/sg-update"

failed=0
checked=0
# run <expect: pass|refuse> <what> <arguments...>
run() {
  expect=$1 what=$2
  shift 2
  sh "$build" --check-only --model test-model --counter 1 --version 1.0.0 --bootloader custom --slots /dev/null "$@" \
    > "$work/out" 2>&1
  rc=$?
  checked=$((checked + 1))
  if [ "$expect" = pass ] && [ "$rc" -eq 0 ]; then return; fi
  if [ "$expect" = refuse ] && [ "$rc" -ne 0 ] && grep -qi 'production' "$work/out"; then return; fi
  failed=$((failed + 1))
  echo "FAIL: $what (exit $rc, expected $expect)"
  sed 's/^/  /' "$work/out"
}

run pass   'a test build with the test keyring and test release keys' \
  --keyring "$work/test/test-keyring.pem" --programs "$work/prog-test"
run pass   'a production build with its own keyring and release keys' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-release"
run refuse 'production with the test keyring' \
  --production --keyring "$work/test/test-keyring.pem" --programs "$work/prog-release"
run refuse 'production with a keyring file named test-' \
  --production --keyring "$work/test-renamed.pem" --programs "$work/prog-release"
run refuse 'production with the test keyring under another name' \
  --production --keyring "$work/renamed.pem" --programs "$work/prog-release"
run refuse 'production with an updater that embeds the test release keys' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-test"
run refuse 'production with no updater' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-none"
run refuse 'production with no programs at all' \
  --production --keyring "$work/keyring.pem"

echo "$((checked - failed))/$checked checks passed"
[ "$failed" -eq 0 ]
