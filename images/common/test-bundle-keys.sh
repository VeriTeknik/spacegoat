#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The TEST bundle keys: an X.509 keyring and a signing certificate for RAUC, made from the published test key bytes of
# spec/README.md (0, 1, ... 31 for the keyring's certificate, 32, 33, ... 63 for the signer), each taken as a P-256
# private scalar. Their private bytes are public, so a device whose keyring holds these installs whatever anyone signs
# with them: test images only. A production image is given its own keyring, and the build refuses this one
# (build-rootfs.sh --production).
#
# P-256 rather than Ed25519: RAUC 1.13 cannot sign a bundle with an Ed25519 key ("CMS_sign_ex: add signer error").
# The certificates are signed with deterministic ECDSA (RFC 6979) and every field is fixed, so the same files come out
# on every run: the keyring is part of the root file system, whose bytes must not depend on when it was built.
#
#   test-bundle-keys.sh <out-dir>   writes test-keyring.pem, test-signer.pem, test-signer.key
set -eu
out=${1:?usage: test-bundle-keys.sh <out-dir>}
mkdir -p "$out"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# A P-256 private key (PEM) whose scalar is 32 bytes, the first being $1 and each next one more.
key_from() {
  hex=$(i=$1; while [ "$i" -lt $(($1 + 32)) ]; do printf '%02x' "$i"; i=$((i + 1)); done)
  printf 'asn1=SEQUENCE:k\n[k]\nv=INTEGER:1\np=FORMAT:HEX,OCTETSTRING:%s\nc=EXPLICIT:0,OID:prime256v1\n' "$hex" > "$work/k.cnf"
  openssl asn1parse -genconf "$work/k.cnf" -out "$work/k.der" -noout
  openssl ec -inform DER -in "$work/k.der" -out "$2" 2>/dev/null
}

key_from 0 "$work/ca.key"
key_from 32 "$out/test-signer.key"
chmod 0600 "$out/test-signer.key"

cat > "$work/ca.cnf" <<'EOF'
[req]
distinguished_name = dn
prompt = no
[dn]
CN = test-spacegoat-bundle-keyring
[ca]
basicConstraints = critical, CA:TRUE
keyUsage = critical, keyCertSign
subjectKeyIdentifier = hash
[signer]
basicConstraints = critical, CA:FALSE
keyUsage = critical, digitalSignature
extendedKeyUsage = codeSigning
subjectKeyIdentifier = hash
authorityKeyIdentifier = keyid
EOF

openssl req -new -x509 -config "$work/ca.cnf" -extensions ca -key "$work/ca.key" -set_serial 1 -sigopt nonce-type:1 \
  -not_before 20260101000000Z -not_after 20360101000000Z -out "$out/test-keyring.pem"
openssl req -new -config "$work/ca.cnf" -key "$out/test-signer.key" -subj /CN=test-spacegoat-bundle-signer -out "$work/signer.csr"
openssl x509 -req -in "$work/signer.csr" -CA "$out/test-keyring.pem" -CAkey "$work/ca.key" -set_serial 2 -sigopt nonce-type:1 \
  -not_before 20260101000000Z -not_after 20360101000000Z -extfile "$work/ca.cnf" -extensions signer -out "$out/test-signer.pem" 2>/dev/null
