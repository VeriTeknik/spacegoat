#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# A production image never carries a test key, by the key and not by its name: build-rootfs.sh --production refuses a
# RAUC keyring holding a published test key under any name or subject, a keyring with no certificate, a keyring
# named `test-`, and an updater that embeds a published Ed25519 key under any id; refuse-test-keys.sh --cert does the
# same for a bundle signer's certificate. The production fixtures are keys made for this run and thrown away. Only the
# argument checks run (--check-only): nothing is downloaded or built. Needs openssl 3.4 or later (test-bundle-keys.sh:
# -not_before, deterministic ECDSA), as in Debian trixie, and python3.
set -u
here=$(cd "$(dirname "$0")" && pwd)
build="$here/../build-rootfs.sh"
refuse_keys="$here/../refuse-test-keys.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

sh "$here/../test-bundle-keys.sh" "$work/test" >/dev/null 2>&1 || { echo "FAIL: test keys could not be made"; exit 1; }
# A production keyring: a key made for this run, never kept.
openssl req -new -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$work/fresh.key" \
  -subj /CN=spacegoat-bundle-keyring -days 1 -out "$work/keyring.pem" >/dev/null 2>&1 || { echo "FAIL: no fresh key"; exit 1; }
# Published keys under a neutral subject: the scalar 0..31 (the test keyring's), 32..63 (the test signer's), 64..95,
# as P-256, and 0..31 as Ed25519.
relabel() { # <first byte> <ec|ed> <out>
  hex=$(i=$1; while [ "$i" -lt $(($1 + 32)) ]; do printf '%02x' "$i"; i=$((i + 1)); done)
  if [ "$2" = ec ]; then
    printf 'asn1=SEQUENCE:k\n[k]\nv=INTEGER:1\np=FORMAT:HEX,OCTETSTRING:%s\nc=EXPLICIT:0,OID:prime256v1\n' "$hex" > "$work/k.cnf"
    openssl asn1parse -genconf "$work/k.cnf" -out "$work/k.der" -noout
  else
    printf '302e020100300506032b657004220420%s' "$hex" | python3 -c 'import sys; sys.stdout.buffer.write(bytes.fromhex(sys.stdin.read()))' > "$work/k.der"
  fi
  openssl pkey -inform DER -in "$work/k.der" -out "$work/k.pem" 2>/dev/null
  openssl req -new -x509 -key "$work/k.pem" -subj /CN=prod-keyring -days 1 -out "$3" >/dev/null 2>&1
}
relabel 0 ec "$work/relabel-0.pem"
relabel 32 ec "$work/relabel-32.pem"
relabel 64 ec "$work/relabel-64.pem"
relabel 0 ed "$work/relabel-ed.pem"
# The first published P-256 key again, its point written compressed (and hybrid) in the certificate: the same key.
for form in compressed hybrid; do
  printf 'asn1=SEQUENCE:k\n[k]\nv=INTEGER:1\np=FORMAT:HEX,OCTETSTRING:%s\nc=EXPLICIT:0,OID:prime256v1\n' \
    "$(i=0; while [ "$i" -lt 32 ]; do printf '%02x' "$i"; i=$((i + 1)); done)" > "$work/k.cnf"
  openssl asn1parse -genconf "$work/k.cnf" -out "$work/k.der" -noout
  openssl ec -inform DER -in "$work/k.der" -conv_form "$form" -out "$work/k-$form.pem" 2>/dev/null
  openssl req -new -x509 -key "$work/k-$form.pem" -subj /CN=prod-keyring -days 1 -out "$work/relabel-0-$form.pem" >/dev/null 2>&1
done
# A fresh RSA keyring certificate (RAUC takes RSA signers): never a published key.
openssl req -new -x509 -newkey rsa:3072 -nodes -keyout "$work/rsa.key" -subj /CN=spacegoat-bundle-keyring -days 1 \
  -out "$work/rsa.pem" >/dev/null 2>&1 || { echo "FAIL: no fresh RSA key"; exit 1; }
# The same key with its curve written out as explicit parameters.
openssl ec -inform DER -in "$work/k.der" -param_enc explicit -out "$work/k-explicit.pem" 2>/dev/null
openssl req -new -x509 -key "$work/k-explicit.pem" -subj /CN=prod-keyring -days 1 -out "$work/relabel-0-explicit.pem" >/dev/null 2>&1
# The published key in the other certificate blocks OpenSSL reads from a keyring, and a fresh one as TRUSTED.
openssl x509 -in "$work/relabel-0.pem" -trustout -out "$work/relabel-0-trusted.pem"
sed 's/CERTIFICATE-----/X509 CERTIFICATE-----/' "$work/relabel-0.pem" > "$work/relabel-0-x509.pem"
openssl x509 -in "$work/keyring.pem" -trustout -out "$work/keyring-trusted.pem"
cat "$work/keyring.pem" "$work/relabel-0-trusted.pem" > "$work/mixed-trusted.pem"
# The published key with a byte order mark before it, with a space or a tab after its BEGIN line (OpenSSL reads all
# three), and first in a file with a fresh certificate after it.
{ printf '\357\273\277'; cat "$work/relabel-0.pem"; } > "$work/relabel-0-bom.pem"
sed '1s/$/ /' "$work/relabel-0.pem" > "$work/relabel-0-space.pem"
sed "1s/\$/$(printf '\t')/" "$work/relabel-0.pem" > "$work/relabel-0-tab.pem"
cat "$work/relabel-0.pem" "$work/keyring.pem" > "$work/published-first.pem"
# A keyring with a private key beside a fresh certificate (OpenSSL takes only the certificate), and one never closed.
cat "$work/keyring.pem" "$work/fresh.key" > "$work/with-key.pem"
{ cat "$work/keyring.pem"; echo '-----BEGIN CERTIFICATE-----'; echo 'MIIB'; } > "$work/unclosed.pem"
cat "$work/keyring.pem" "$work/relabel-0.pem" > "$work/mixed.pem"
cp "$work/keyring.pem" "$work/test-renamed.pem"
openssl x509 -in "$work/keyring.pem" -outform DER -out "$work/keyring.der"
: > "$work/empty.pem"

# Updaters: the published test pair under its own ids, the same pair under production ids (a build from a relabelled
# test.keys), the published unknown signer beside a fresh key, and two keys made for this run.
mkdir -p "$work/prog-test" "$work/prog-relabel" "$work/prog-unknown" "$work/prog-release" "$work/prog-none"
b64raw() { python3 -c 'import base64,sys; sys.stdout.buffer.write(base64.urlsafe_b64decode(sys.argv[1] + "="))' "$1"; }
fresh_raw() { openssl genpkey -algorithm ed25519 2>/dev/null | openssl pkey -pubout -outform DER 2>/dev/null | tail -c 32; }
{ printf 'ELF...test-release-primary\0'; b64raw A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg; printf 'test-release-backup\0'; b64raw Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc; } > "$work/prog-test/sg-update"
{ printf 'ELF...release-primary\0'; b64raw A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg; printf 'release-backup\0'; b64raw Kay64UG8yvCyLhqU000LxzYeUm0L_hLIl5S8kyKWbdc; } > "$work/prog-relabel/sg-update"
{ printf 'ELF...release-primary\0'; b64raw JUO5L_EJVRFHatyDadtt3JM2ZaEZeN2hQE7hBmypVZ0; printf 'release-backup\0'; fresh_raw; } > "$work/prog-unknown/sg-update"
{ printf 'ELF...release-primary\0'; fresh_raw; printf 'release-backup\0'; fresh_raw; } > "$work/prog-release/sg-update"

# A model overlay with the trial watchdog's hook, as a model gives it; production refuses a build without one.
mkdir -p "$work/model/usr/lib/spacegoat" "$work/nohook"
printf '#!/bin/sh\nexit 2\n' > "$work/model/usr/lib/spacegoat/boot-trial"
chmod 0755 "$work/model/usr/lib/spacegoat/boot-trial"
# An openssl that cannot derive a key from its private bytes (the published keys' derivation), and otherwise works.
mkdir -p "$work/brokenssl"
real_openssl=$(command -v openssl)
cat > "$work/brokenssl/openssl" <<EOF
#!/bin/sh
case " \$* " in *" pkey "*"-inform DER"*) exit 1 ;; esac
exec "$real_openssl" "\$@"
EOF
chmod 0755 "$work/brokenssl/openssl"
# An openssl that exports no public key from a certificate (empty output), and otherwise works.
mkdir -p "$work/nopubkey"
cat > "$work/nopubkey/openssl" <<EOF
#!/bin/sh
case " \$* " in *" x509 "*"-pubkey"*) exit 0 ;; esac
exec "$real_openssl" "\$@"
EOF
chmod 0755 "$work/nopubkey/openssl"

failed=0
checked=0
judge() { # <expect: pass|refuse> <what> <rc> <words a refusal names>
  checked=$((checked + 1))
  if [ "$1" = pass ] && [ "$3" -eq 0 ]; then return; fi
  if [ "$1" = refuse ] && [ "$3" -ne 0 ] && grep -qi "$4" "$work/out"; then return; fi
  failed=$((failed + 1))
  echo "FAIL: $2 (exit $3, expected $1)"
  sed 's/^/  /' "$work/out"
}
run() { # <expect> <what> <arguments...>
  expect=$1 what=$2
  shift 2
  sh "$build" --check-only --model test-model --counter 1 --version 1.0.0 --bootloader custom --slots /dev/null "$@" \
    > "$work/out" 2>&1
  judge "$expect" "$what" $? 'production\|published\|certificate'
}
# The updater cases carry a valid hook and name their own refusal: a missing hook must not be what refuses them.
run_why() { # <expect> <what> <words the refusal names> <arguments...>
  expect=$1 what=$2 words=$3
  shift 3
  sh "$build" --check-only --model test-model --counter 1 --version 1.0.0 --bootloader custom --slots /dev/null "$@" \
    > "$work/out" 2>&1
  judge "$expect" "$what" $? "$words"
}
cert() { # <expect> <what> <file>
  sh "$refuse_keys" --cert "$3" > "$work/out" 2>&1
  judge "$1" "$2" $? 'published\|certificate'
}

run pass   'a test build with the test keyring and test release keys' \
  --keyring "$work/test/test-keyring.pem" --programs "$work/prog-test"
run pass   'a production build with a fresh keyring, fresh release keys and a boot-trial hook' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-release" --overlay "$work/model"
run refuse 'production without a boot-trial hook (the trial watchdog would only log)' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-release" --overlay "$work/nohook"
run refuse 'production with the test keyring' \
  --production --keyring "$work/test/test-keyring.pem" --programs "$work/prog-release"
run refuse 'production with a keyring file named test-' \
  --production --keyring "$work/test-renamed.pem" --programs "$work/prog-release"
run refuse 'production with the test keyring key under another subject' \
  --production --keyring "$work/relabel-0.pem" --programs "$work/prog-release"
run refuse 'production with the test signer key as a keyring' \
  --production --keyring "$work/relabel-32.pem" --programs "$work/prog-release"
run refuse 'production with the third published key' \
  --production --keyring "$work/relabel-64.pem" --programs "$work/prog-release"
run_why refuse 'production with the test keyring key, its point compressed in the certificate' 'holds a published test key' \
  --production --keyring "$work/relabel-0-compressed.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key, its point in the hybrid form' 'holds a published test key' \
  --production --keyring "$work/relabel-0-hybrid.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key, its curve as explicit parameters' 'holds a published test key' \
  --production --keyring "$work/relabel-0-explicit.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key in a TRUSTED CERTIFICATE block' 'holds a published test key' \
  --production --keyring "$work/relabel-0-trusted.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key in an X509 CERTIFICATE block' 'holds a published test key' \
  --production --keyring "$work/relabel-0-x509.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with a fresh certificate and the test key as TRUSTED behind it' 'holds a published test key' \
  --production --keyring "$work/mixed-trusted.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why pass 'production with a fresh RSA keyring' '' \
  --production --keyring "$work/rsa.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why pass 'production with a fresh keyring certificate as TRUSTED CERTIFICATE' '' \
  --production --keyring "$work/keyring-trusted.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key after a byte order mark' 'holds a published test key' \
  --production --keyring "$work/relabel-0-bom.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key, a space after its BEGIN line' 'holds a published test key' \
  --production --keyring "$work/relabel-0-space.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key, a tab after its BEGIN line' 'holds a published test key' \
  --production --keyring "$work/relabel-0-tab.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with the test keyring key first and a fresh certificate after it' 'holds a published test key' \
  --production --keyring "$work/published-first.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why pass 'production with a fresh certificate and a private key beside it (only certificates are taken)' '' \
  --production --keyring "$work/with-key.pem" --programs "$work/prog-release" --overlay "$work/model"
run_why refuse 'production with a keyring whose last block is never closed' 'cannot read' \
  --production --keyring "$work/unclosed.pem" --programs "$work/prog-release" --overlay "$work/model"
run refuse 'production with a published key as Ed25519' \
  --production --keyring "$work/relabel-ed.pem" --programs "$work/prog-release"
run refuse 'production with a fresh key beside a published one' \
  --production --keyring "$work/mixed.pem" --programs "$work/prog-release"
run refuse 'production with a keyring that holds no PEM certificate (DER)' \
  --production --keyring "$work/keyring.der" --programs "$work/prog-release"
run refuse 'production with an empty keyring' \
  --production --keyring "$work/empty.pem" --programs "$work/prog-release"
run_why refuse 'production with an updater that embeds the test release keys' 'embeds the published test release keys' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-test" --overlay "$work/model"
run_why refuse 'production with an updater that embeds the test keys under production ids' 'embeds a published release key' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-relabel" --overlay "$work/model"
run_why refuse 'production with an updater that embeds the published unknown signer' 'embeds a published release key' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-unknown" --overlay "$work/model"
run_why refuse 'production with no updater' 'carries the updater' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-none" --overlay "$work/model"
run_why refuse 'production with no programs at all' 'carries the updater' \
  --production --keyring "$work/keyring.pem" --overlay "$work/model"
# The hook the image ends up with: a later overlay that gives a file that is not executable wins over an earlier one.
mkdir -p "$work/nonexec/usr/lib/spacegoat"
printf '#!/bin/sh\nexit 2\n' > "$work/nonexec/usr/lib/spacegoat/boot-trial"
chmod 0644 "$work/nonexec/usr/lib/spacegoat/boot-trial"
run_why refuse 'production whose last overlay replaces the hook with a file that is not executable' 'boot-trial hook' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-release" --overlay "$work/model" --overlay "$work/nonexec"
run_why pass 'production whose last overlay gives the executable hook' '' \
  --production --keyring "$work/keyring.pem" --programs "$work/prog-release" --overlay "$work/nonexec" --overlay "$work/model"
# The counter: up to 2^53 - 1 and no further, as the updater and install-check read it.
counter() { # <expect> <counter>
  sh "$build" --check-only --model test-model --counter "$2" --version 1.0.0 --bootloader custom --slots /dev/null \
    --keyring "$work/test/test-keyring.pem" --programs "$work/prog-test" > "$work/out" 2>&1
  judge "$1" "--counter $2" $? 'counter'
}
counter pass   9007199254740991
counter pass   0
counter refuse 9007199254740992
counter refuse 9999999999999999
counter refuse 10000000000000000
counter refuse 012
cert pass   'a fresh bundle signer' "$work/keyring.pem"
cert pass   'a fresh RSA bundle signer' "$work/rsa.pem"
cert refuse 'the test bundle signer' "$work/test/test-signer.pem"
cert refuse 'the test signer key under another subject' "$work/relabel-32.pem"
cert refuse 'the test keyring key with a compressed point' "$work/relabel-0-compressed.pem"
cert refuse 'a signer file with a byte order mark before the test key' "$work/relabel-0-bom.pem"
cert refuse 'a signer file whose first certificate is the test key' "$work/published-first.pem"
cert refuse 'a signer file with no certificate' "$work/empty.pem"
# Fail closed: when the published keys cannot be derived, nothing is compared and nothing passes.
PATH="$work/brokenssl:$PATH" sh "$refuse_keys" --cert "$work/keyring.pem" > "$work/out" 2>&1
judge refuse 'the published keys cannot be derived (a fresh signer is not passed unchecked)' $? 'derived'
PATH="$work/brokenssl:$PATH" sh "$build" --check-only --model test-model --counter 1 --version 1.0.0 --bootloader custom \
  --slots /dev/null --production --keyring "$work/keyring.pem" --programs "$work/prog-release" --overlay "$work/model" > "$work/out" 2>&1
judge refuse 'a production build whose published keys cannot be derived' $? 'derived'
# A certificate whose public key cannot be exported is refused, never taken for an unmatched key.
PATH="$work/nopubkey:$PATH" sh "$refuse_keys" --keyring "$work/keyring.pem" > "$work/out" 2>&1
judge refuse 'a keyring certificate whose public key cannot be exported' $? 'public key'

echo "$((checked - failed))/$checked checks passed"
[ "$failed" -eq 0 ]
