#!/usr/bin/env python3
"""Build spec/vectors/update.json, the vectors of spec/update.md.

    python3 spec/vectors/gen_update.py > spec/vectors/update.json

The output is deterministic: Ed25519 signatures are deterministic, every
value is fixed, and nothing reads the clock. Running it twice gives the
same bytes.

It signs with the three PUBLISHED TEST KEYS of spec/README.md. Never
register them anywhere real. Their private bytes are derived here, never
written into the JSON.

This script uses the `cryptography` package. It is a tool for building
the vectors; no device and no checker depends on it.
"""

import base64
import hashlib
import json
import sys

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

PREFIX = b"spacegoat-release/v1\n"
L = 2**252 + 27742317777372353535851937790883648493
MAX_ENVELOPE = 2048

PRIMARY_ID = "test-release-primary"
BACKUP_ID = "test-release-backup"

# Must equal the public key of vector-key-1 in signing.json.
VECTOR_KEY_1_PUBLIC = "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"


def b64u(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def key(first):
    return Ed25519PrivateKey.from_private_bytes(bytes(range(first, first + 32)))


def public_text(private):
    raw = private.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    return "ed25519:" + b64u(raw)


PRIMARY = key(0)
BACKUP = key(32)
UNKNOWN = key(64)


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False)


def sign(private, manifest):
    return private.sign(PREFIX + canonical(manifest).encode("utf-8"))


def sig_text(key_id, sig_bytes):
    return "ed25519:" + key_id + ":" + b64u(sig_bytes)


def envelope_text(manifest, signature):
    return canonical({"manifest": manifest, "signature": signature})


# The file every vector manifest describes: 64 bytes of 0x5a.
ARTIFACT_BYTES = bytes([0x5A]) * 64
ARTIFACT_SHA = hashlib.sha256(ARTIFACT_BYTES).hexdigest()

PUBLISHED_AT = "2026-12-01T09:00:00.000Z"


def manifest(**changes):
    """A display-device esp-app manifest, counter 12, with changes applied."""
    m = {
        "family": "gosterge",
        "model": "cores3",
        "version": "1.4.0",
        "counter": 12,
        "minSourceCounter": 0,
        "securityFix": False,
        "chipSecurityVersion": 0,
        "artifact": {"sha256": ARTIFACT_SHA, "size": len(ARTIFACT_BYTES), "format": "esp-app"},
        "publishedAt": PUBLISHED_AT,
    }
    for name, value in changes.items():
        if name.startswith("artifact_"):
            m["artifact"] = dict(m["artifact"])
            m["artifact"][name[len("artifact_"):]] = value
        else:
            m[name] = value
    return m


def rauc(**changes):
    base = {"model": "rpi-display", "chipSecurityVersion": None, "artifact_format": "rauc-bundle"}
    base.update(changes)
    return manifest(**base)


def signed(m, private=PRIMARY, key_id=PRIMARY_ID):
    return envelope_text(m, sig_text(key_id, sign(private, m)))


def signature_of(text):
    return json.loads(text)["signature"]


envelopes = {}


def add(name, text, note=None):
    """text is a str (stored as envelopeText) or bytes that are not valid UTF-8 (stored as envelopeHex)."""
    assert name not in envelopes, name
    if isinstance(text, bytes):
        try:
            text.decode("utf-8")
            raise AssertionError("envelopeHex is only for bytes that are not valid UTF-8: " + name)
        except UnicodeDecodeError:
            pass
        entry = {"name": name, "envelopeHex": text.hex()}
    else:
        entry = {"name": name, "envelopeText": text}
    if note:
        entry["note"] = note
    envelopes[name] = entry
    return name


# Well-formed envelopes ----------------------------------------------------

M12 = manifest()
add("primary-12", signed(M12), "Counter 12, signed with test-release-primary.")
add("backup-12", signed(M12, BACKUP, BACKUP_ID), "The same manifest, signed with test-release-backup.")
add("unknown-signer-12", signed(M12, UNKNOWN, "test-release-other"),
    "Signed with the third published key under an id the device does not embed.")
add("known-id-wrong-key-12", signed(M12, UNKNOWN, PRIMARY_ID),
    "Signed with the third published key, but labelled test-release-primary.")
add("prefix-key-id-12", signed(M12, PRIMARY, "test-release-primary-2"),
    "Signed with the primary key under an id that only starts with the primary's id.")
add("production-key-id-12", signed(M12, PRIMARY, "release-primary"),
    "Signed with the primary key under the production id, which a test build does not embed.")

primary_text = envelopes["primary-12"]["envelopeText"]
sha_at = primary_text.index(ARTIFACT_SHA)
flip_at = sha_at + 10
flipped_char = "0" if primary_text[flip_at] != "0" else "1"
add("flipped-manifest-byte-12",
    primary_text[:flip_at] + flipped_char + primary_text[flip_at + 1:],
    "primary-12 with one hex digit of artifact.sha256 changed after signing; still well formed.")

# S + L: well formed, 64 bytes, canonical spelling, but S is not below L.
sig = base64.urlsafe_b64decode(signature_of(primary_text).split(":")[2] + "==")
s_plus_l = (int.from_bytes(sig[32:], "little") + L).to_bytes(32, "little")
add("high-s-12", envelope_text(M12, sig_text(PRIMARY_ID, sig[:32] + s_plus_l)),
    "primary-12 with S replaced by S + L.")

add("primary-12-unsorted-spaced",
    '{ "signature" : ' + json.dumps(signature_of(primary_text)) + ',\n  "manifest" : '
    + json.dumps(M12, indent=1) + " }\n",
    "primary-12 with keys out of order and whitespace; the device rebuilds the canonical form.")

escaped = primary_text.replace('"family":"gosterge"', '"family":"\\u0067osterge"')
escaped = escaped.replace('"model":"cores3"', '"m\\u006fdel":"cores3"')
assert escaped != primary_text
add("primary-12-escaped", escaped,
    "primary-12 with an escape in one key and one value; compared after decoding.")

pad_2048 = MAX_ENVELOPE - len(primary_text.encode("utf-8"))
add("primary-12-padded-2048", primary_text + " " * pad_2048,
    "primary-12 followed by spaces to exactly 2048 bytes.")
add("primary-12-padded-2049", primary_text + " " * (pad_2048 + 1),
    "primary-12 followed by spaces to 2049 bytes.")

M13 = manifest(counter=13)
add("primary-13", signed(M13), "Counter 13.")
M14 = manifest(counter=14)
add("primary-14", signed(M14), "Counter 14.")
M20 = manifest(counter=20, minSourceCounter=15)
add("primary-20-min-15", signed(M20), "Counter 20, minSourceCounter 15.")
M30 = manifest(counter=30, version="0.0.1")
add("primary-30-low-version", signed(M30), "Counter 30 with version 0.0.1: the version is never compared.")
add("primary-rauc-12", signed(rauc()), "A rauc-bundle release for model rpi-display, chipSecurityVersion null.")
add("primary-hub-12",
    signed(manifest(family="hub", model="rpi-hub", chipSecurityVersion=None, artifact_format="rauc-bundle")),
    "A hub release for model rpi-hub.")
add("cores3-rauc-12",
    signed(manifest(chipSecurityVersion=None, artifact_format="rauc-bundle")),
    "Family gosterge and model cores3, but artifact.format rauc-bundle, which cores3 does not install.")
add("rpi-display-esp-12", signed(manifest(model="rpi-display")),
    "Model rpi-display, but artifact.format esp-app, which rpi-display does not install.")
add("primary-max-counter",
    signed(manifest(counter=2**53 - 1, minSourceCounter=2**53 - 2, securityFix=True, chipSecurityVersion=15,
                    artifact_size=4294967295)),
    "Every bound at its greatest allowed value.")

# Malformed envelopes ------------------------------------------------------


def m_signed(name, m, note):
    """A malformed manifest with a signature that verifies over its canonical form."""
    return add(name, signed(m), note)


ext = manifest()
ext["channel"] = "stable"
m_signed("extra-field", ext, "A tenth manifest field, inside the signature.")
art_ext = manifest()
art_ext["artifact"]["url"] = "https://downloads.example/a"
m_signed("artifact-extra-field", art_ext, "A fourth artifact field, inside the signature.")
missing = manifest()
del missing["securityFix"]
m_signed("missing-field", missing, "securityFix left out, inside the signature.")

# Hand-built texts carrying exactly one defect over a signature for M12.
sig12 = signature_of(primary_text)
add("float-counter", primary_text.replace('"counter":12,', '"counter":12.0,'),
    "counter written 12.0; the signature is for the integer 12.")
assert envelopes["float-counter"]["envelopeText"] != primary_text
add("duplicate-key", primary_text.replace('"counter":12,', '"counter":12,"counter":12,'),
    "counter twice with the same value: any parser that keeps one of them verifies the signature.")
assert envelopes["duplicate-key"]["envelopeText"] != primary_text
add("negative-zero", envelope_text(manifest(minSourceCounter=0), sig12).replace(
    '"minSourceCounter":0,', '"minSourceCounter":-0,'),
    "minSourceCounter written -0.")
add("trailing-value", primary_text + " {}", "A second JSON value after the envelope.")
add("byte-order-mark", "﻿" + primary_text, "primary-12 preceded by a UTF-8 byte order mark.")
add("not-an-object", "[" + primary_text + "]", "The envelope inside an array.")
add("lone-surrogate", primary_text.replace('"version":"1.4.0"', '"version":"1.4.0\\ud800"'),
    "A lone surrogate escape in version.")

# Non-canonical base64url: the last of 86 characters carries 4 unused low bits.
s86 = sig12.split(":")[2]
alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
last = alphabet.index(s86[-1])
assert last & 0x0F == 0
noncanon = s86[:-1] + alphabet[last | 0x01]
assert base64.urlsafe_b64decode(noncanon + "==") == base64.urlsafe_b64decode(s86 + "==")
add("noncanonical-signature", envelope_text(M12, "ed25519:" + PRIMARY_ID + ":" + noncanon),
    "The valid signature of primary-12, its last character with a nonzero unused bit.")
add("padded-signature", envelope_text(M12, sig12 + "=="), "The valid signature of primary-12 with base64 padding.")
add("bad-key-id-grammar", envelope_text(M12, sig12.replace(PRIMARY_ID, "Test-Release-Primary")),
    "A key id with capital letters, outside the grammar.")

m_signed("chip-version-on-rauc", rauc(chipSecurityVersion=0), "A rauc-bundle release with chipSecurityVersion 0.")
m_signed("chip-version-null-on-esp-app", manifest(chipSecurityVersion=None),
         "An esp-app display release with chipSecurityVersion null.")
m_signed("chip-version-16", manifest(chipSecurityVersion=16), "chipSecurityVersion 16, above 15.")
m_signed("min-source-equals-counter", manifest(minSourceCounter=12), "minSourceCounter equal to counter.")
m_signed("counter-zero", manifest(counter=0), "counter 0.")
m_signed("counter-beyond-max", manifest(counter=2**53, minSourceCounter=0), "counter 2^53.")
m_signed("size-zero", manifest(artifact_size=0), "artifact.size 0.")
m_signed("size-beyond-max", manifest(artifact_size=4294967296), "artifact.size 4294967296.")
m_signed("uppercase-sha256", manifest(artifact_sha256=ARTIFACT_SHA.upper()), "artifact.sha256 in capital hex.")
m_signed("unknown-format", manifest(artifact_format="tar"), "artifact.format not one of the two.")
m_signed("unknown-family", manifest(family="sensor"), "family not one of the two.")
m_signed("model-one-char", manifest(model="c"), "model of one character.")
m_signed("version-five-digits", manifest(version="1.10000.0"), "version with a five-digit part.")
m_signed("counter-as-string", manifest(counter="12"), "counter as a string.")
m_signed("security-fix-as-integer", manifest(securityFix=0), "securityFix as 0, not a boolean.")
m_signed("published-at-no-millis", manifest(publishedAt="2026-12-01T09:00:00Z"), "publishedAt without milliseconds.")
m_signed("published-at-day-not-in-calendar", manifest(publishedAt="2026-02-29T09:00:00.000Z"),
         "publishedAt on 29 February of a year that is not a leap year.")
m_signed("published-at-hour-24", manifest(publishedAt="2026-12-01T24:00:00.000Z"), "publishedAt at hour 24.")
m_signed("published-at-offset", manifest(publishedAt="2026-12-01T09:00:00.000+00:00"),
         "publishedAt with an offset instead of Z.")

primary_bytes = primary_text.encode("utf-8")
add("invalid-utf8-in-version", primary_bytes.replace(b'"version":"1.4.0"', b'"version":"1.4\xff.0"'),
    "A lone 0xff byte inside the version string: not valid UTF-8.")
add("overlong-utf8", primary_bytes.replace(b'"version":"1.4.0"', b'"version":"1.4\xc0\xaf.0"'),
    "An overlong two-byte encoding of '/' (0xc0 0xaf) inside the version string: not valid UTF-8.")

# Small order: A is the identity point (encoding 01 00 ... 00). With R the identity encoding and S = 0,
# [S]B - [k]A is the identity whatever k is, so the cofactorless equation holds for any message.
IDENTITY = bytes([1]) + bytes(31)
SMALL_ORDER_KEY_TEXT = "ed25519:" + b64u(IDENTITY)
add("small-order-signature-12", envelope_text(M12, sig_text(PRIMARY_ID, IDENTITY + bytes(32))),
    "Counter 12 with R = the identity encoding and S = 0: it verifies, cofactorless, under the identity key.")

# Forged R: S = k * a, so [S]B - [k]A is the neutral point R' whatever R is (k depends on R; A = [a]B is the
# primary key). R must equal the encoding of R' byte for byte (update.md section 3, the cofactorless equation),
# so only R = the identity encoding satisfies the equation, and the rule on an R of small order refuses it. In the
# other three a cofactored check, or one that decodes R, would take the signature: R is the point of order 2 (of
# small order, so that rule refuses it too), or another spelling of R', which only the equation refuses.
PRIMARY_SEED = bytes(range(0, 32))
_h = hashlib.sha512(PRIMARY_SEED).digest()
PRIMARY_SCALAR = (int.from_bytes(_h[:32], "little") & ((1 << 254) - 8)) | (1 << 254)
PRIMARY_PUBLIC = PRIMARY.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
M12_MESSAGE = PREFIX + canonical(M12).encode("utf-8")


def forged_neutral(r_bytes):
    k = int.from_bytes(hashlib.sha512(r_bytes + PRIMARY_PUBLIC + M12_MESSAGE).digest(), "little") % L
    return r_bytes + ((k * PRIMARY_SCALAR) % L).to_bytes(32, "little")


FORGED_R = {
    "forged-r-identity-12": (IDENTITY, "R is the identity encoding and S = k * a: [S]B - [k]A is the identity, "
                             "whose encoding R is, byte for byte. The equation holds; R is of small order."),
    "forged-r-order-2-12": (bytes([0xEC]) + bytes([0xFF]) * 30 + bytes([0x7F]),
                            "S = k * a, so [S]B - [k]A is the identity, but R is the point of order 2 (y = -1), "
                            "of small order. A cofactored check takes it; the encodings differ as well."),
    "forged-r-y-not-reduced-12": (bytes([0xEE]) + bytes([0xFF]) * 30 + bytes([0x7F]),
                                  "S = k * a, R the identity spelled with y = 1 + p, not below p. A check that "
                                  "decodes R and compares points takes it; the encodings differ."),
    "forged-r-sign-bit-12": (bytes([1]) + bytes(30) + bytes([0x80]),
                             "S = k * a, R the identity with the sign bit of x = 0 set: not canonical. A check "
                             "that decodes R and compares points takes it; the encodings differ."),
}
for _name, (_r, _note) in FORGED_R.items():
    add(_name, envelope_text(M12, sig_text(PRIMARY_ID, forged_neutral(_r))), _note)

# The same pair of checks apart from small order: nonce r = 1, so R' = B, and R = B + T where T = (0, -1) is the
# point of order 2. R is a point of order 2L, canonical and not of small order, so only the equation refuses it;
# [8](R' - R) = [8]T is the neutral point, so a cofactored check takes it. B + T = (-x_B, -y_B).
_P25519 = 2**255 - 19
_BX = 15112221349535400772501151409588531511454012693041857206046113283949847762202
_BY = 4 * pow(5, _P25519 - 2, _P25519) % _P25519
R_ORDER_2L = ((_P25519 - _BY) | (((_P25519 - _BX) & 1) << 255)).to_bytes(32, "little")


def forged_order_2l():
    k = int.from_bytes(hashlib.sha512(R_ORDER_2L + PRIMARY_PUBLIC + M12_MESSAGE).digest(), "little") % L
    return R_ORDER_2L + ((1 + k * PRIMARY_SCALAR) % L).to_bytes(32, "little")


add("forged-r-order-2l-12", envelope_text(M12, sig_text(PRIMARY_ID, forged_order_2l())),
    "Nonce 1, S = 1 + k * a, so [S]B - [k]A is B; R is B plus the point of order 2, not of small order itself. "
    "A cofactored check takes it; the encodings differ.")

# Cases --------------------------------------------------------------------


# The one artifact.format each model of the vectors installs (update.md section 10).
FORMAT_OF_MODEL = {"cores3": "esp-app", "rpi-display": "rauc-bundle", "rpi-hub": "rauc-bundle"}


def dev(family="gosterge", model="cores3", confirmed=11, trying=None, last_failed=None):
    return {"family": family, "model": model, "format": FORMAT_OF_MODEL[model], "confirmed": confirmed,
            "trying": trying, "lastFailed": last_failed}


cases = []


def case(name, env, device, expect, note=None, keys=None):
    assert env in envelopes, env
    c = {"name": name, "envelope": env, "device": device, "expect": expect}
    if keys:
        c["keys"] = keys
    if note:
        c["note"] = note
    cases.append(c)


D = dev()

# Brief cases.
case("primary-ok", "primary-12", D, "ok")
case("backup-ok", "backup-12", D, "ok")
case("unknown-signer", "unknown-signer-12", D, "unknown_key")
case("known-id-wrong-key", "known-id-wrong-key-12", D, "bad_signature")
case("flipped-manifest-byte", "flipped-manifest-byte-12", D, "bad_signature")
case("extra-field", "extra-field", D, "malformed")
case("float-counter", "float-counter", D, "malformed")
case("duplicate-key", "duplicate-key", D, "malformed")
case("noncanonical-signature", "noncanonical-signature", D, "malformed")
case("chip-version-on-rauc", "chip-version-on-rauc", dev(model="rpi-display"), "malformed")
case("other-family", "primary-12", dev(family="hub"), "wrong_family")
case("other-model", "primary-12", dev(model="rpi-display"), "wrong_model")
case("equal-counter", "primary-12", dev(confirmed=12), "not_newer")
case("older-counter", "primary-12", dev(confirmed=13), "not_newer")
case("last-failed", "primary-12", dev(last_failed=12), "failed_before")
case("older-than-failed", "primary-12", dev(confirmed=11, last_failed=13), "failed_before",
     "A failed counter refuses every counter at or below it: release 12 was published before the failed 13, "
     "so a fix is always published above 13 (update.md section 5, the failed counter).")
case("newer-than-failed", "primary-13", dev(confirmed=11, last_failed=12), "ok",
     "lastFailed is not cleared by the check; it clears when release 13 is confirmed (update.md section 5, "
     "confirming, step 3), leaving confirmed 13, trying empty, lastFailed empty.")
case("below-min-source", "primary-20-min-15", dev(confirmed=14), "needs_intermediate")
case("trying-refuses", "primary-13", dev(confirmed=11, trying=12), "busy")

# Order of the checks.
case("malformed-before-busy", "extra-field", dev(trying=12), "malformed")
case("busy-before-unknown-key", "unknown-signer-12", dev(trying=12), "busy")
case("busy-before-signature", "flipped-manifest-byte-12", dev(trying=12), "busy")
case("unknown-key-before-family", "unknown-signer-12", dev(family="hub", model="rpi-hub"), "unknown_key")
case("signature-before-family", "known-id-wrong-key-12", dev(family="hub", model="rpi-hub"), "bad_signature")
case("family-before-model", "primary-12", dev(family="hub", model="rpi-hub"), "wrong_family")
case("model-before-counter", "primary-12", dev(model="rpi-display", confirmed=20), "wrong_model")
case("format-not-the-models", "cores3-rauc-12", dev(), "wrong_model",
     "The model matches, but the format is not the one the device's model installs.")
case("format-not-the-models-rauc", "rpi-display-esp-12", dev(model="rpi-display"), "wrong_model",
     "An esp-app file for a rauc-bundle model.")
case("format-before-counter", "cores3-rauc-12", dev(confirmed=20), "wrong_model")
case("not-newer-before-failed", "primary-12", dev(confirmed=12, last_failed=12), "not_newer")
case("failed-before-intermediate", "primary-20-min-15", dev(confirmed=14, last_failed=20), "failed_before")

# Key ids.
case("prefix-key-id", "prefix-key-id-12", D, "unknown_key")
case("production-key-id-on-test-build", "production-key-id-12", D, "unknown_key")
case("bad-key-id-grammar", "bad-key-id-grammar", D, "malformed")
case("padded-signature", "padded-signature", D, "malformed")
case("high-s", "high-s-12", D, "bad_signature")

# Envelope form that is allowed.
case("unsorted-spaced-envelope-ok", "primary-12-unsorted-spaced", D, "ok")
case("escaped-names-ok", "primary-12-escaped", D, "ok")
case("padded-to-2048-ok", "primary-12-padded-2048", D, "ok")
case("padded-to-2049", "primary-12-padded-2049", D, "malformed")
case("trailing-value", "trailing-value", D, "malformed")
case("byte-order-mark", "byte-order-mark", D, "malformed")
case("not-an-object", "not-an-object", D, "malformed")
case("negative-zero", "negative-zero", D, "malformed")
case("lone-surrogate", "lone-surrogate", D, "malformed")
case("artifact-extra-field", "artifact-extra-field", D, "malformed")
case("missing-field", "missing-field", D, "malformed")

case("invalid-utf8-in-version", "invalid-utf8-in-version", D, "malformed")
case("overlong-utf8", "overlong-utf8", D, "malformed")
case("small-order-embedded-key", "small-order-signature-12", D, "bad_signature",
     "This case's keys replace the top-level keys: test-release-primary is the identity point, a key of small "
     "order. The signature verifies under it by the cofactorless equation; step 4 still refuses the key.",
     keys={PRIMARY_ID: SMALL_ORDER_KEY_TEXT, BACKUP_ID: public_text(BACKUP)})
case("forged-r-identity", "forged-r-identity-12", D, "bad_signature")
case("forged-r-order-2", "forged-r-order-2-12", D, "bad_signature")
case("forged-r-y-not-reduced", "forged-r-y-not-reduced-12", D, "bad_signature")
case("forged-r-sign-bit", "forged-r-sign-bit-12", D, "bad_signature")
case("forged-r-order-2l", "forged-r-order-2l-12", D, "bad_signature",
     "The one forged-R case no rule on small order refuses: only the cofactorless equation does.")

# Field bounds.
for env in ("chip-version-null-on-esp-app", "chip-version-16", "min-source-equals-counter", "counter-zero",
            "counter-beyond-max", "size-zero", "size-beyond-max", "uppercase-sha256", "unknown-format",
            "unknown-family", "model-one-char", "version-five-digits", "counter-as-string",
            "security-fix-as-integer", "published-at-no-millis", "published-at-day-not-in-calendar",
            "published-at-hour-24", "published-at-offset"):
    case(env, env, D, "malformed")

# Boundaries and other families.
case("max-bounds-ok", "primary-max-counter", dev(confirmed=2**53 - 2), "ok")
case("confirmed-equals-min-source-ok", "primary-20-min-15", dev(confirmed=15), "ok")
case("version-not-compared-ok", "primary-30-low-version", dev(confirmed=12), "ok")
case("rauc-ok", "primary-rauc-12", dev(model="rpi-display"), "ok")
case("hub-ok", "primary-hub-12", dev(family="hub", model="rpi-hub"), "ok")
case("rolled-back-older-than-confirmed", "primary-14", dev(confirmed=13, last_failed=12), "ok",
     "A lastFailed below confirmed does not block a newer release.")

names = [c["name"] for c in cases]
assert len(names) == len(set(names))

# Artifacts ----------------------------------------------------------------

other = bytearray(ARTIFACT_BYTES)
other[0] = 0x5B
artifacts = [
    {"name": "exact", "manifestName": "primary-12", "bytesHex": ARTIFACT_BYTES.hex(), "expect": "ok"},
    {"name": "one-byte-longer", "manifestName": "primary-12", "bytesHex": (ARTIFACT_BYTES + b"\x5a").hex(),
     "expect": "bad_artifact"},
    {"name": "one-byte-shorter", "manifestName": "primary-12", "bytesHex": ARTIFACT_BYTES[:-1].hex(),
     "expect": "bad_artifact"},
    {"name": "same-size-other-bytes", "manifestName": "primary-12", "bytesHex": bytes(other).hex(),
     "expect": "bad_artifact"},
]

# Self-checks --------------------------------------------------------------

assert public_text(PRIMARY) == VECTOR_KEY_1_PUBLIC
for entry in envelopes.values():
    assert ("envelopeText" in entry) != ("envelopeHex" in entry), entry["name"]


def cofactorless_verify(pub, sig, msg, mode="cofactorless"):
    """RFC 8032 cofactorless check, used here to show which vector signatures satisfy the equation.

    mode "r_prime" returns the encoding of [S]B - [k]A instead; mode "cofactored" returns whether
    [8]([S]B - [k]A - R) is the neutral point, R decoded (it must decode), as a cofactored check would.
    """
    p = 2**255 - 19
    d = -121665 * pow(121666, p - 2, p) % p
    sqrt_m1 = pow(2, (p - 1) // 4, p)

    def add_pt(P, Q):
        x1, y1, z1, t1 = P
        x2, y2, z2, t2 = Q
        a = (y1 - x1) * (y2 - x2) % p
        b = (y1 + x1) * (y2 + x2) % p
        c = 2 * t1 * t2 * d % p
        dd = 2 * z1 * z2 % p
        e, f, g, h = b - a, dd - c, dd + c, b + a
        return (e * f % p, g * h % p, f * g % p, e * h % p)

    def mul(s, P):
        Q = (0, 1, 1, 0)
        while s:
            if s & 1:
                Q = add_pt(Q, P)
            P = add_pt(P, P)
            s >>= 1
        return Q

    def decode(b):
        y = int.from_bytes(b, "little")
        sign = y >> 255
        y &= (1 << 255) - 1
        assert y < p
        x2 = (y * y - 1) * pow(d * y * y + 1, p - 2, p) % p
        x = pow(x2, (p + 3) // 8, p)
        if (x * x - x2) % p:
            x = x * sqrt_m1 % p
        assert (x * x - x2) % p == 0
        if x & 1 != sign:
            x = p - x
        return (x, y, 1, x * y % p)

    def encode(P):
        x, y, z, _ = P
        zi = pow(z, p - 2, p)
        x, y = x * zi % p, y * zi % p
        return (y | ((x & 1) << 255)).to_bytes(32, "little")

    gy = 4 * pow(5, p - 2, p) % p
    B = decode(gy.to_bytes(32, "little"))
    A = decode(pub)
    s = int.from_bytes(sig[32:], "little")
    assert s < L
    k = int.from_bytes(hashlib.sha512(sig[:32] + pub + msg).digest(), "little") % L
    neg_A = mul(k, A)
    neg_A = ((p - neg_A[0]) % p, neg_A[1], neg_A[2], (p - neg_A[3]) % p)
    r_prime = add_pt(mul(s, B), neg_A)
    if mode == "r_prime":
        return encode(r_prime)
    if mode == "r_small_order":
        return encode(mul(8, decode(sig[:32]))) == bytes([1]) + bytes(31)
    if mode == "cofactored":
        R = decode(sig[:32])
        neg_R = ((p - R[0]) % p, R[1], R[2], (p - R[3]) % p)
        return encode(mul(8, add_pt(r_prime, neg_R))) == bytes([1]) + bytes(31)
    return encode(r_prime) == sig[:32]


small = json.loads(envelopes["small-order-signature-12"]["envelopeText"])
small_sig = base64.urlsafe_b64decode(small["signature"].split(":")[2] + "==")
assert cofactorless_verify(IDENTITY, small_sig, PREFIX + canonical(small["manifest"]).encode("utf-8"))
# forged-r-identity-12 satisfying the equation shows PRIMARY_SCALAR is the primary key's scalar: [S]B - [k]A is the identity.
for _name in FORGED_R:
    _sig = base64.urlsafe_b64decode(signature_of(envelopes[_name]["envelopeText"]).split(":")[2] + "==")
    assert int.from_bytes(_sig[32:], "little") < L
    assert cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE) == (_name == "forged-r-identity-12"), _name
    assert cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE, "r_prime") == IDENTITY, _name
    assert _sig[:32] == FORGED_R[_name][0], _name
for _name in ("forged-r-order-2-12", "forged-r-order-2l-12"):
    _sig = base64.urlsafe_b64decode(signature_of(envelopes[_name]["envelopeText"]).split(":")[2] + "==")
    assert not cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE), _name
    assert cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE, "cofactored"), _name
_sig = base64.urlsafe_b64decode(signature_of(envelopes["forged-r-order-2l-12"]["envelopeText"]).split(":")[2] + "==")
assert cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE, "r_prime") != IDENTITY
assert not cofactorless_verify(PRIMARY_PUBLIC, _sig, M12_MESSAGE, "r_small_order")
primary_sig = base64.urlsafe_b64decode(signature_of(primary_text).split(":")[2] + "==")
pk1 = PRIMARY.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
assert cofactorless_verify(pk1, primary_sig, PREFIX + canonical(M12).encode("utf-8"))
for name in ("primary-12", "backup-12", "primary-13", "primary-14", "primary-20-min-15", "primary-30-low-version",
             "primary-rauc-12", "primary-hub-12", "cores3-rauc-12", "rpi-display-esp-12", "primary-max-counter"):
    text = envelopes[name]["envelopeText"]
    assert len(text.encode("utf-8")) <= MAX_ENVELOPE, name
    env = json.loads(text)
    key_id, sig_b64 = env["signature"].split(":")[1:]
    pub = {PRIMARY_ID: PRIMARY, BACKUP_ID: BACKUP}[key_id].public_key()
    pub.verify(base64.urlsafe_b64decode(sig_b64 + "=="), PREFIX + canonical(env["manifest"]).encode("utf-8"))

out = {
    "_comment": (
        "Test vectors for spec/update.md. Release manifests are signed with PUBLISHED TEST KEYS (see "
        "spec/README.md); never register them anywhere real. An envelope's bytes are the UTF-8 encoding of its "
        "envelopeText, or, for an envelope that is not valid UTF-8, the bytes of its envelopeHex; each envelope has exactly one of the two. A case judges the envelope it names, on a device whose family, model, format and counters are "
        "given (trying and lastFailed null when empty), embedding exactly the two keys of keys, or of the case's own keys when it has them; expect is the "
        "result of update.md section 4. unknownSigner is a key no device embeds. Each artifact is the file "
        "received for the manifest it names; expect is the result of the file checks of section 4. "
        "Built by gen_update.py."
    ),
    "keys": {PRIMARY_ID: public_text(PRIMARY), BACKUP_ID: public_text(BACKUP)},
    "unknownSigner": public_text(UNKNOWN),
    "envelopes": list(envelopes.values()),
    "cases": cases,
    "artifacts": artifacts,
}

# Bytes, not text: text-mode stdout would turn "\n" into "\r\n" on Windows.
sys.stdout.buffer.write((json.dumps(out, indent=2, ensure_ascii=True) + "\n").encode("utf-8"))
sys.stdout.buffer.flush()
