#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Refuses published test key material, by the keys themselves and never by their names (a test key relabelled is still
# a test key). Exit 0 when nothing published was found, 1 with one line per finding on stderr, 2 for a wrong call.
#
#   refuse-test-keys.sh --keyring FILE     every certificate OpenSSL reads from a RAUC keyring; a file with none, or one
#                                          OpenSSL cannot read, is refused
#   refuse-test-keys.sh --cert FILE        a bundle signer's certificate (PEM), the same way
#   refuse-test-keys.sh --sg-update FILE   an updater binary: none of the published Ed25519 keys may be embedded
#
# Published: the private bytes 0..31, 32..63 and 64..95 of spec/README.md, as P-256 scalars and as Ed25519 seeds (the
# TEST bundle keys of test-bundle-keys.sh are the first two as P-256), and every Ed25519 public key in
# spec/vectors/update.json. Needs openssl and python3.
set -u
here=$(cd "$(dirname "$0")" && pwd)
vectors="$here/../../spec/vectors/update.json"
mode=${1:-}
file=${2:-}
[ $# -eq 2 ] && [ -r "$file" ] || { echo "usage: refuse-test-keys.sh --keyring|--cert|--sg-update FILE" >&2; exit 2; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# The sha256 of the DER public key (SubjectPublicKeyInfo) of each published private key, one per line. Fails (exit
# non-zero) when any one cannot be derived: a public key that came out empty would hash to the sha256 of nothing,
# and comparing against that would let every key through.
pub_of() { # <private key DER file> <out>: its public key, DER, non-empty
  openssl pkey -inform DER -in "$1" -pubout -outform DER > "$2" 2>/dev/null && [ -s "$2" ]
}
published_spki() {
  for first in 0 32 64; do
    hex=$(i=$first; while [ "$i" -lt $((first + 32)) ]; do printf '%02x' "$i"; i=$((i + 1)); done)
    printf 'asn1=SEQUENCE:k\n[k]\nv=INTEGER:1\np=FORMAT:HEX,OCTETSTRING:%s\nc=EXPLICIT:0,OID:prime256v1\n' "$hex" > "$work/ec.cnf"
    openssl asn1parse -genconf "$work/ec.cnf" -out "$work/ec.der" -noout >/dev/null 2>&1 || return 1
    pub_of "$work/ec.der" "$work/pub.der" || return 1
    sha256sum < "$work/pub.der" | cut -c1-64
    printf '302e020100300506032b657004220420%s' "$hex" | python3 -c 'import sys; sys.stdout.buffer.write(bytes.fromhex(sys.stdin.read()))' > "$work/ed.der" || return 1
    pub_of "$work/ed.der" "$work/pub.der" || return 1
    sha256sum < "$work/pub.der" | cut -c1-64
  done
}

# The derived set, checked before anything is compared with it: six distinct sha256 values, none of them the sha256
# of empty input.
published_ok() { # <file>
  [ "$(wc -l < "$1" | tr -d ' ')" = 6 ] && [ "$(sort -u "$1" | wc -l | tr -d ' ')" = 6 ] || return 1
  ! grep -qvx '[0-9a-f]\{64\}' "$1" && ! grep -qx 'e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855' "$1"
}

certs() { # <file>: refuses the published keys among its certificates; a file with no certificate is refused too
  # The certificates as OpenSSL itself reads the file, with the reader RAUC's keyring goes through (X509_STORE's file
  # lookup, PEM_X509_INFO_read_bio: what crl2pkcs7 -certfile uses), never a parse of this script's own: whatever OpenSSL
  # takes from the file, whatever its spelling (a byte order mark, spaces after a BEGIN line, TRUSTED or X509
  # CERTIFICATE blocks), is what is checked. A file OpenSSL cannot read is refused. For a signer's certificate, the one
  # certificate `openssl x509` reads first (as a signer is loaded) is checked as well.
  if ! openssl crl2pkcs7 -nocrl -certfile "$1" -outform PEM -out "$work/all.p7" 2>/dev/null ||
    ! openssl pkcs7 -in "$work/all.p7" -print_certs -out "$work/all.pem" 2>/dev/null; then
    echo "refuse-test-keys: OpenSSL cannot read the certificates in $1; refused" >&2
    exit 1
  fi
  yielded=$(grep -c '^-----BEGIN CERTIFICATE-----$' "$work/all.pem")
  awk -v d="$work" '/^-----BEGIN CERTIFICATE-----$/{n++; f=d "/cert." n ".pem"} f {print > f} /^-----END CERTIFICATE-----$/{if (f) close(f); f=""}' "$work/all.pem"
  if [ "$mode" = --cert ]; then
    openssl x509 -in "$1" -out "$work/cert.first.pem" 2>/dev/null || { echo "refuse-test-keys: OpenSSL cannot read the certificate in $1; refused" >&2; exit 1; }
  fi
  if ! published_spki > "$work/published" || ! published_ok "$work/published"; then
    echo "refuse-test-keys: the published keys could not be derived; nothing is compared" >&2
    exit 1
  fi
  n=0 found=0
  for c in "$work"/cert.*.pem; do
    [ -s "$c" ] || continue
    subject=$(openssl x509 -in "$c" -noout -subject 2>/dev/null) || { echo "refuse-test-keys: a certificate in $1 cannot be read" >&2; exit 1; }
    # A public key that cannot be exported is refused: an empty export would hash to the sha256 of nothing and pass
    # as "not a published key". An EC key is compared as a named curve, in the uncompressed point form the published
    # references are derived in: the same key with a compressed (or hybrid) point, or with its curve written out as
    # explicit parameters, is the same key, and its encoding must not hide it. Ed25519 has one encoding.
    if ! openssl x509 -in "$c" -noout -pubkey > "$work/cert-pub.pem" 2>/dev/null || [ ! -s "$work/cert-pub.pem" ]; then
      : > "$work/cert-pub.der"
    elif ! openssl ec -pubin -in "$work/cert-pub.pem" -param_enc named_curve -conv_form uncompressed -outform DER \
        > "$work/cert-pub.der" 2>/dev/null || [ ! -s "$work/cert-pub.der" ]; then
      # Only a key positively known not to be EC, Ed25519 or RSA (RAUC takes RSA signers too), may be exported as it
      # is; any other key that cannot be put in the uncompressed form is refused, never compared in a form that could
      # hide it.
      if openssl pkey -pubin -in "$work/cert-pub.pem" -noout -text_pub 2>/dev/null | grep -q '^ED25519 Public-Key\|^Modulus:'; then
        openssl pkey -pubin -in "$work/cert-pub.pem" -outform DER > "$work/cert-pub.der" 2>/dev/null || : > "$work/cert-pub.der"
      else
        : > "$work/cert-pub.der"
      fi
    fi
    # What is compared must be a named curve, Ed25519 or RSA: a curve left as explicit parameters (one OpenSSL could
    # not name), or anything that cannot be read back, could hide a published scalar and is refused. (No published key
    # is RSA; an RSA key is compared as OpenSSL exports it.)
    if [ -s "$work/cert-pub.der" ]; then
      shown=$(openssl pkey -pubin -inform DER -in "$work/cert-pub.der" -noout -text_pub 2>/dev/null) || shown=
      if ! printf '%s\n' "$shown" | grep -q '^ED25519 Public-Key\|^Modulus:\|ASN1 OID: '; then
        echo "refuse-test-keys: the key of a certificate in $1 ($subject) is not on a named curve, Ed25519 or RSA; refused" >&2
        exit 1
      fi
    fi
    if [ ! -s "$work/cert-pub.der" ]; then
      echo "refuse-test-keys: the public key of a certificate in $1 ($subject) cannot be exported; refused" >&2
      exit 1
    fi
    spki=$(sha256sum < "$work/cert-pub.der" | cut -c1-64)
    n=$((n + 1))
    if grep -qx "$spki" "$work/published"; then
      echo "refuse-test-keys: $1 holds a published test key ($subject); its private bytes are public" >&2
      found=1
    fi
  done
  [ "$n" -gt 0 ] || { echo "refuse-test-keys: $1 holds no PEM certificate" >&2; exit 1; }
  # Every certificate OpenSSL yielded was examined (and, for a signer, the first one besides).
  examined=$((n - $([ "$mode" = --cert ] && echo 1 || echo 0)))
  [ "$examined" = "$yielded" ] || { echo "refuse-test-keys: OpenSSL read $yielded certificates in $1, $examined were checked; refused" >&2; exit 1; }
  [ "$found" = 0 ] || exit 1
}

case $mode in
  --keyring | --cert) certs "$file" ;;
  --sg-update)
    [ -r "$vectors" ] || { echo "refuse-test-keys: the published keys (spec/vectors/update.json) are not there" >&2; exit 1; }
    python3 - "$vectors" "$file" <<'EOF' || exit 1
import base64, re, sys
keys = set(re.findall(r'ed25519:([A-Za-z0-9_-]{43})(?![A-Za-z0-9_-])', open(sys.argv[1]).read()))
# Fail closed: at least the two test release keys and the unknown signer must have been read.
if len(keys) < 3:
    print('refuse-test-keys: the published keys could not be read from %s; nothing is compared' % sys.argv[1], file=sys.stderr)
    sys.exit(1)
blob = open(sys.argv[2], 'rb').read()
found = [k for k in sorted(keys) if base64.urlsafe_b64decode(k + '=') in blob]
for k in found:
    print('refuse-test-keys: %s embeds the published key %s; its private bytes are public' % (sys.argv[2], k), file=sys.stderr)
sys.exit(1 if found else 0)
EOF
    ;;
  *) echo "usage: refuse-test-keys.sh --keyring|--cert|--sg-update FILE" >&2; exit 2 ;;
esac
