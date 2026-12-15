#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reference checker for SpaceGoat release envelopes and their files (spec/update.md, version 1).

Built from spec/update.md, spec/protocol.md section 2, spec/export.md sections 4 and 5, and RFC 8032 alone. It does
not read the vector generator or any device code, and it imports nothing from spacegoat_verify.py: the Ed25519 routine
below is a copy, so that each file can be read alone.
Python 3.9 or later, standard library only.

    check_envelope(envelope_text, device, keys) -> one of the eleven codes of update.md section 4
    check_artifact(manifest, data)              -> "ok" or "bad_artifact"

The checker only reads. There is no signing code and no private key handling here: Ed25519 below is verification
only.

Section references: "U" is spec/update.md, "P" is spec/protocol.md, "E" is spec/export.md, "RFC" is RFC 8032.
"""

import base64
import hashlib
import json
import re

MAX_INT = 2**53 - 1  # P2, E4, U2: integers stay within +-(2^53 - 1)
MAX_ENVELOPE_BYTES = 2048  # U4 rules of form, U7
MAX_ARTIFACT_SIZE = 4294967295  # U2 artifact.size
MAX_CHIP_SECURITY_VERSION = 15  # U2 chipSecurityVersion
RELEASE_DOMAIN = b"spacegoat-release/v1\n"  # U3: the signed message starts with this text and one line feed
BOM = b"\xef\xbb\xbf"

# U4: the eleven codes, in the order of the table, and bad_artifact for the file.
ENVELOPE_CODES = (
    "malformed",
    "busy",
    "unknown_key",
    "bad_signature",
    "wrong_family",
    "wrong_model",
    "not_newer",
    "failed_before",
    "needs_intermediate",
    "ok",
    "bad_artifact",
)

# =====================================================================================================================
# Ed25519 verification, RFC 8032 section 5.1 (verification only), copied from spacegoat_verify.py
# =====================================================================================================================

_P = 2**255 - 19  # RFC 5.1: the field prime
_L = 2**252 + 27742317777372353535851937790883648493  # RFC 5.1: the group order
_D = (-121665 * pow(121666, _P - 2, _P)) % _P  # RFC 5.1: the curve constant d
_SQRT_M1 = pow(2, (_P - 1) // 4, _P)  # RFC 5.1.3: a square root of -1
_IDENTITY = (0, 1, 1, 0)  # extended coordinates (X, Y, Z, T), RFC 5.1.4


def _point_add(a, b):
    """Point addition in extended coordinates, RFC 5.1.4. The formula also doubles (a == b)."""
    x1, y1, z1, t1 = a
    x2, y2, z2, t2 = b
    p_a = (y1 - x1) * (y2 - x2) % _P
    p_b = (y1 + x1) * (y2 + x2) % _P
    p_c = 2 * t1 * t2 * _D % _P
    p_d = 2 * z1 * z2 % _P
    e, f, g, h = p_b - p_a, p_d - p_c, p_d + p_c, p_b + p_a
    return (e * f % _P, g * h % _P, f * g % _P, e * h % _P)


def _scalar_mult(k, point):
    """[k]point by double and add."""
    result = _IDENTITY
    while k:
        if k & 1:
            result = _point_add(result, point)
        point = _point_add(point, point)
        k >>= 1
    return result


def _recover_x(y, sign):
    """RFC 5.1.3 steps 2 to 4: the x for y with the given low bit, or None when there is none."""
    u = (y * y - 1) % _P
    v = (_D * y * y + 1) % _P
    x = u * pow(v, 3, _P) * pow(u * pow(v, 7, _P), (_P - 5) // 8, _P) % _P
    vx2 = v * x * x % _P
    if vx2 == u:
        pass
    elif vx2 == (-u) % _P:
        x = x * _SQRT_M1 % _P
    else:
        return None  # x^2 has no square root: not a point
    if x == 0 and sign == 1:
        return None
    if x & 1 != sign:
        x = _P - x
    return x


def _decode_point(encoded):
    """RFC 5.1.3: 32 bytes to a point, or None when the bytes are not a valid encoding."""
    if len(encoded) != 32:
        return None
    y = int.from_bytes(encoded, "little")
    sign = y >> 255
    y &= (1 << 255) - 1
    if y >= _P:
        return None  # RFC 5.1.3 step 1: a non-canonical y is refused
    x = _recover_x(y, sign)
    if x is None:
        return None
    return (x, y, 1, x * y % _P)


def _base_point():
    y = 4 * pow(5, _P - 2, _P) % _P  # RFC 5.1: B has y = 4/5 and a positive (even) x
    x = _recover_x(y, 0)
    return (x, y, 1, x * y % _P)


_BASE_DOUBLINGS = ()  # [2^i]B for i = 0..252, published whole on first use


def _base_mult(k):
    """[k]B for 0 <= k < 2^253, from a table of doublings of B."""
    global _BASE_DOUBLINGS
    table = _BASE_DOUBLINGS
    if not table:
        # Built in a local list and published as a complete tuple in one assignment,
        # so a concurrent first call never sees a partial table.
        doublings = []
        point = _base_point()
        for _ in range(253):
            doublings.append(point)
            point = _point_add(point, point)
        table = tuple(doublings)
        _BASE_DOUBLINGS = table
    result = _IDENTITY
    i = 0
    while k:
        if k & 1:
            result = _point_add(result, table[i])
        k >>= 1
        i += 1
    return result


def _encode_point(point):
    """RFC 5.1.2: y in little-endian with the low bit of x in the top bit. Always the canonical encoding."""
    x, y, z, _ = point
    z_inv = pow(z, _P - 2, _P)
    x, y = x * z_inv % _P, y * z_inv % _P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


def ed25519_verify(public, message, signature):
    """Ed25519 verification by the rule of E5 `signature`, steps 1 to 5. Returns True or False; never raises.

    Decode A (a y not below p or a y with no point is refused), refuse S not below L,
    k = SHA-512(R || A || M) mod L, R' = [S]B - [k]A, and accept only when the encoding of R' equals the R bytes.
    R is never decoded. Small order is not judged here; U3 adds that rule in is_small_order below.
    """
    if not all(isinstance(v, (bytes, bytearray)) for v in (public, message, signature)):
        return False
    public, message, signature = bytes(public), bytes(message), bytes(signature)
    if len(public) != 32 or len(signature) != 64:
        return False
    point_a = _decode_point(public)
    if point_a is None:
        return False
    r_bytes = signature[:32]
    s = int.from_bytes(signature[32:], "little")
    if s >= _L:
        return False
    k = int.from_bytes(hashlib.sha512(r_bytes + public + message).digest(), "little") % _L
    x, y, z, t = point_a
    minus_a = ((-x) % _P, y, z, (-t) % _P)  # -A: negate x (RFC 5.1.4 extended coordinates)
    r_prime = _point_add(_base_mult(s), _scalar_mult(k, minus_a))
    return _encode_point(r_prime) == r_bytes


def is_small_order(public):
    """U3: a key A is of small order when [8]A is the neutral element (x = 0, y = 1).

    A key that does not decode is not called small order here; it fails verification anyway. The comparison is made
    in extended coordinates, where the neutral element is X = 0 and Y = Z (not the tuple (0, 1, 1, 0) literally).
    """
    point = _decode_point(public)
    if point is None:
        return False
    x, y, z, _ = _scalar_mult(8, point)
    return x % _P == 0 and (y - z) % _P == 0


# =====================================================================================================================
# Strict JSON, P2 and E4 (the value rules U4 refers to)
# =====================================================================================================================

MAX_DEPTH = 64  # E4: the outermost object or array is level 1; each object or array inside it adds one
_INT_TEXT = re.compile(r"-?(?:0|[1-9][0-9]*)")


def is_integer(value):
    """P2, E4: an integer within +-(2^53 - 1). A boolean is not an integer."""
    return type(value) is int and -MAX_INT <= value <= MAX_INT


def _key_ok(key):
    """P2, E4: object keys are non-empty printable ASCII, 0x20 to 0x7E."""
    return isinstance(key, str) and key != "" and all(0x20 <= ord(c) <= 0x7E for c in key)


def _text_ok(text):
    """P2, E4: text is valid Unicode; a lone surrogate has no UTF-8 form."""
    try:
        text.encode("utf-8")
        return True
    except UnicodeEncodeError:
        return False


def check_value(value):
    """Raise ValueError unless every value, at every depth, keeps the value rules of P2 and E4. Iterative."""
    stack = [(value, 1)]
    while stack:
        item, level = stack.pop()
        if item is None or isinstance(item, bool):
            continue
        if type(item) is int:
            if not is_integer(item):
                raise ValueError("integer outside +-(2^53 - 1)")
        elif isinstance(item, str):
            if not _text_ok(item):
                raise ValueError("text that is not valid Unicode")
        elif isinstance(item, (dict, list)):
            if level > MAX_DEPTH:
                raise ValueError("nested deeper than %d levels" % MAX_DEPTH)
            if isinstance(item, dict) and not all(_key_ok(key) for key in item):
                raise ValueError("object key that is not non-empty printable ASCII")
            children = item.values() if isinstance(item, dict) else item
            stack.extend((child, level + 1) for child in children)
        elif isinstance(item, float):
            raise ValueError("floating-point number")
        else:
            raise ValueError("value of a type JSON does not have")


def canonical_json(value):
    """P2: keys sorted by code point, no whitespace, UTF-8 text not escaped to ASCII; raises ValueError otherwise."""
    check_value(value)
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False, allow_nan=False)


def _no_duplicate_keys(pairs):
    """E4: no object has the same key twice, compared after escapes are decoded (the parser has decoded them)."""
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("an object has the same key twice")
        result[key] = value
    return result


def _refuse_float(_text):
    raise ValueError("floating-point number")  # E4: 1.5, 1.0 and 1e3 are refused, not rounded


def _refuse_constant(_text):
    raise ValueError("NaN or Infinity is not JSON")


def _parse_int(text):
    """E4: an optional '-' and digits, within +-(2^53 - 1), and not -0. Judged on the text before conversion."""
    if text == "-0":
        raise ValueError("integer -0 is refused")
    if not _INT_TEXT.fullmatch(text) or len(text.lstrip("-")) > 16:
        raise ValueError("integer outside +-(2^53 - 1)")
    value = int(text)
    if not is_integer(value):
        raise ValueError("integer outside +-(2^53 - 1)")
    return value


def _check_depth(text):
    """E4: refuse nesting deeper than MAX_DEPTH, counted on the text before parsing; brackets in strings do not
    count."""
    depth, in_string, escaped = 0, False, False
    for char in text:
        if in_string:
            if escaped:
                escaped = False
            elif char == "\\":
                escaped = True
            elif char == '"':
                in_string = False
        elif char == '"':
            in_string = True
        elif char in "[{":
            depth += 1
            if depth > MAX_DEPTH:
                raise ValueError("nested deeper than %d levels" % MAX_DEPTH)
        elif char in "]}":
            depth -= 1


def read_json_value(raw):
    """U4 rules of form, first and second bullets: the bytes to one JSON object, or ValueError.

    At most 2048 bytes, valid UTF-8, no byte order mark, exactly one JSON value (RFC 8259) with nothing but JSON
    whitespace (space, tab, LF, CR) around it, an object, and every value keeping the rules of E4.
    """
    if len(raw) > MAX_ENVELOPE_BYTES:
        raise ValueError("longer than %d bytes" % MAX_ENVELOPE_BYTES)
    if raw.startswith(BOM):
        raise ValueError("starts with a byte order mark")
    try:
        text = raw.decode("utf-8")  # strict: invalid UTF-8 and encoded surrogates are refused
    except UnicodeDecodeError:
        raise ValueError("not valid UTF-8") from None
    _check_depth(text)
    try:
        # json.loads skips exactly the JSON whitespace of RFC 8259 before and after the value and refuses anything
        # else around it ("Extra data"); with strict=True it refuses raw control characters inside strings.
        value = json.loads(
            text,
            object_pairs_hook=_no_duplicate_keys,
            parse_float=_refuse_float,
            parse_int=_parse_int,
            parse_constant=_refuse_constant,
        )
    except (ValueError, RecursionError):
        raise ValueError("not JSON under the rules of E4") from None
    if not isinstance(value, dict):
        raise ValueError("not a JSON object")
    check_value(value)
    return value


# =====================================================================================================================
# Field forms, U2 and U3
# =====================================================================================================================

_KEY_ID = r"[a-z0-9][a-z0-9-]{2,62}"  # U3, P3
_SIGNATURE = re.compile(r"ed25519:(" + _KEY_ID + r"):([A-Za-z0-9_-]{86})")  # U3
_PUBLIC_KEY = re.compile(r"ed25519:([A-Za-z0-9_-]{43})")  # P3
_MODEL = re.compile(r"[a-z0-9][a-z0-9-]{1,31}")  # U2
_VERSION = re.compile(r"[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}")  # U2
_SHA256 = re.compile(r"[0-9a-f]{64}")  # U2
_PUBLISHED_AT = re.compile(r"([0-9]{4})-([0-9]{2})-([0-9]{2})T([0-9]{2}):([0-9]{2}):([0-9]{2})\.[0-9]{3}Z")  # U2

ENVELOPE_FIELDS = {"manifest", "signature"}  # U3
MANIFEST_FIELDS = {
    "family", "model", "version", "counter", "minSourceCounter", "securityFix", "chipSecurityVersion", "artifact",
    "publishedAt",
}  # U2
ARTIFACT_FIELDS = {"sha256", "size", "format"}  # U2
FAMILIES = ("gosterge", "hub")  # U2
FORMATS = ("esp-app", "rauc-bundle")  # U2


def _decode_base64url(text, length):
    """Base64url without padding to exactly `length` bytes, in its one canonical spelling (E4), or None."""
    try:
        raw = base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))
    except (ValueError, TypeError):
        return None
    if len(raw) != length or base64.urlsafe_b64encode(raw).decode("ascii").rstrip("=") != text:
        return None
    return raw


def _is_leap(year):
    return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)  # proleptic Gregorian


def published_at_ok(text):
    """U2: YYYY-MM-DDTHH:MM:SS.fffZ, a day that exists in the proleptic Gregorian calendar, 00-23, 00-59, 00-59.
    The form is checked, not the plausibility of the time (U2: never compared with a clock)."""
    match = _PUBLISHED_AT.fullmatch(text) if isinstance(text, str) else None
    if not match:
        return False
    year, month, day, hour, minute, second = (int(g) for g in match.groups())
    days = [31, 29 if _is_leap(year) else 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]
    return 1 <= month <= 12 and 1 <= day <= days[month - 1] and hour <= 23 and minute <= 59 and second <= 59


def _int_in(value, low, high):
    return type(value) is int and low <= value <= high


def _str_matches(pattern, value):
    return isinstance(value, str) and pattern.fullmatch(value) is not None


def manifest_form_ok(manifest):
    """U2 and the third and fourth bullets of the U4 rules of form, for the manifest."""
    if not isinstance(manifest, dict) or set(manifest) != MANIFEST_FIELDS:
        return False
    artifact = manifest["artifact"]
    if not isinstance(artifact, dict) or set(artifact) != ARTIFACT_FIELDS:
        return False
    if manifest["family"] not in FAMILIES or not isinstance(manifest["family"], str):
        return False
    if not _str_matches(_MODEL, manifest["model"]) or not _str_matches(_VERSION, manifest["version"]):
        return False
    counter = manifest["counter"]
    if not _int_in(counter, 1, MAX_INT):
        return False
    if not _int_in(manifest["minSourceCounter"], 0, counter - 1):
        return False
    if type(manifest["securityFix"]) is not bool:
        return False
    if not _str_matches(_SHA256, artifact["sha256"]):
        return False
    if not _int_in(artifact["size"], 1, MAX_ARTIFACT_SIZE):
        return False
    if not isinstance(artifact["format"], str) or artifact["format"] not in FORMATS:
        return False
    chip = manifest["chipSecurityVersion"]
    if manifest["family"] == "gosterge" and artifact["format"] == "esp-app":
        if not _int_in(chip, 0, MAX_CHIP_SECURITY_VERSION):
            return False
    elif chip is not None:
        return False
    return published_at_ok(manifest["publishedAt"])


def parse_signature(text):
    """U3 and the last bullet of the U4 rules of form: (key id, 64 signature bytes), or None."""
    match = _SIGNATURE.fullmatch(text) if isinstance(text, str) else None
    if not match:
        return None
    signature = _decode_base64url(match.group(2), 64)
    if signature is None:
        return None
    return match.group(1), signature


def parse_public_key(text):
    """P3: `ed25519:` and 32 bytes in canonical base64url, or None. An embedded key that does not read this way
    cannot verify anything, so it is judged with the signature (U4 step 4)."""
    match = _PUBLIC_KEY.fullmatch(text) if isinstance(text, str) else None
    if not match:
        return None
    return _decode_base64url(match.group(1), 32)


def release_message(manifest):
    """U3: "spacegoat-release/v1\\n" + canonicalJson(manifest), in UTF-8."""
    return RELEASE_DOMAIN + canonical_json(manifest).encode("utf-8")


# =====================================================================================================================
# The two checks of U4
# =====================================================================================================================


def check_envelope(envelope_text, device, keys):
    """U4: judge an envelope for a device; returns one of the codes of U4 (never bad_artifact).

    `envelope_text` is the envelope as the device receives it. It may be given as bytes (the exact bytes received,
    which is how an envelope that is not valid UTF-8 reaches the checker) or as a str, which is taken as its UTF-8
    encoding; a str that has no UTF-8 encoding is not valid UTF-8 and so is `malformed`.
    `device` holds `family`, `model`, `format` (the artifact.format its model installs, U10), `confirmed`, `trying` and
    `lastFailed` (None when empty), as in U5.
    `keys` maps each key id the device embeds to its public key text, `ed25519:<base64url>`.
    The first rule that applies gives the result, and nothing after it is evaluated (U4).
    """
    # Step 1: rules of form.
    if isinstance(envelope_text, str):
        try:
            raw = envelope_text.encode("utf-8")
        except UnicodeEncodeError:
            return "malformed"
    elif isinstance(envelope_text, (bytes, bytearray)):
        raw = bytes(envelope_text)
    else:
        raise TypeError("envelope_text must be str or bytes")
    try:
        envelope = read_json_value(raw)
    except ValueError:
        return "malformed"
    if set(envelope) != ENVELOPE_FIELDS:
        return "malformed"
    manifest = envelope["manifest"]
    if not manifest_form_ok(manifest):
        return "malformed"
    parsed = parse_signature(envelope["signature"])
    if parsed is None:
        return "malformed"
    key_id, signature = parsed

    # Step 2: a release on trial.
    if device.get("trying") is not None:
        return "busy"

    # Step 3: the key id, in full, is one of the embedded release keys.
    if key_id not in keys:
        return "unknown_key"

    # Step 4: the signature verifies under that key (E5 steps 1 to 5), that key is not of small order, and R is not
    # the encoding of a point of small order (U3). An R that does not decode is not called small order; it fails at
    # the equation instead.
    public = parse_public_key(keys[key_id])
    if public is None or is_small_order(public) or is_small_order(signature[:32]):
        return "bad_signature"
    if not ed25519_verify(public, release_message(manifest), signature):
        return "bad_signature"

    # Steps 5 to 9.
    if manifest["family"] != device["family"]:
        return "wrong_family"
    if manifest["model"] != device["model"] or manifest["artifact"]["format"] != device["format"]:
        return "wrong_model"
    confirmed = device["confirmed"]
    if manifest["counter"] <= confirmed:
        return "not_newer"
    last_failed = device.get("lastFailed")
    if last_failed is not None and manifest["counter"] <= last_failed:
        return "failed_before"
    if confirmed < manifest["minSourceCounter"]:
        return "needs_intermediate"
    return "ok"


def check_artifact(manifest, data):
    """U4 "The file": the bytes received, against the manifest a device accepted. Returns "ok" or "bad_artifact".

    1. The number of bytes received is artifact.size (a file one byte longer is already wrong).
    2. The SHA-256 of the bytes received is artifact.sha256.
    """
    artifact = manifest["artifact"]
    data = bytes(data)
    if len(data) != artifact["size"]:
        return "bad_artifact"
    if hashlib.sha256(data).hexdigest() != artifact["sha256"]:
        return "bad_artifact"
    return "ok"
