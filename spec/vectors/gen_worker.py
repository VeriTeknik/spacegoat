#!/usr/bin/env python3
"""Build spec/vectors/worker-signing.json, the vectors of spec/worker.md.

    python3 spec/vectors/gen_worker.py > spec/vectors/worker-signing.json

The output is deterministic: Ed25519 signatures are deterministic, every
value is fixed, and nothing reads the clock. Running it twice gives the
same bytes.

It signs with vector-key-1, the first PUBLISHED TEST KEY of
spec/README.md. Never register it anywhere real. Its private bytes are
derived here, never written into the JSON.

This script uses the `cryptography` package. It is a tool for building
the vectors; no worker, relay or checker depends on it.
"""

import base64
import hashlib
import json
import sys

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

# Must equal the public key of vector-key-1 in signing.json and device-signing.json.
VECTOR_KEY_1_PUBLIC = "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"

KEY = Ed25519PrivateKey.from_private_bytes(bytes(range(32)))

TIMESTAMP = "1792749600"
WORKER_ID = "00000000-0000-4000-8000-000000000002"
RELAY = "relay.example"
# 32 fixed bytes, 0x60 to 0x7f, as the relay's nonce.
NONCE = base64.urlsafe_b64encode(bytes(range(0x60, 0x80))).rstrip(b"=").decode("ascii")
CHALLENGE_PREFIX = "spacegoat-worker-challenge/v1"
MODEL_LIST_PREFIX = b"spacegoat-model-list/v1\n"


def b64u(data):
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def public_text(private):
    raw = private.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    return "ed25519:" + b64u(raw)


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=False)


def request(principal, method, path, body):
    """protocol.md section 5."""
    message = (
        "vt-machine/v1\n" + principal + "\n" + method + " " + path + "\n" + TIMESTAMP + "\n"
        + hashlib.sha256(body).hexdigest()
    ).encode("utf-8")
    return {
        "principal": principal,
        "method": method,
        "path": path,
        "timestamp": TIMESTAMP,
        "bodyHex": body.hex(),
        "messageHex": message.hex(),
        "signature": b64u(KEY.sign(message)),
    }


PUBLIC = public_text(KEY)
assert PUBLIC == VECTOR_KEY_1_PUBLIC, PUBLIC

# The same code as device.md's example: the alphabet is the same.
enroll_body = canonical({"code": "ACDEFGHJ", "publicKey": PUBLIC}).encode("utf-8")
worker_enroll = request("worker-enroll", "POST", "/api/ops/workers/enroll", enroll_body)
worker_connect = request("worker:" + WORKER_ID, "GET", "/v1/worker/connect", b"")

challenge_message = (CHALLENGE_PREFIX + "\n" + RELAY + "\n" + WORKER_ID + "\n" + NONCE).encode("utf-8")
challenge_sig = b64u(KEY.sign(challenge_message))
challenge = {
    "relay": RELAY,
    "workerId": WORKER_ID,
    "nonce": NONCE,
    "challengeFrame": canonical({"t": "challenge", "nonce": NONCE, "relay": RELAY}),
    "messageHex": challenge_message.hex(),
    "signature": challenge_sig,
    "helloFrame": canonical({"t": "hello", "sig": challenge_sig}),
}

# Fixed example values; the model, its digest and its sizes describe no real file.
model_list = {
    "v": 1,
    "seq": 3,
    "expires": "2027-01-06T00:00:00.000Z",
    "models": [
        {
            "name": "example-model-8b-q4",
            "sha256": hashlib.sha256(b"spacegoat worker vector model").hexdigest(),
            "bytes": 4920733696,
            "license": "apache-2.0",
            "minMemoryBytes": 8589934592,
            "nCtx": 16384,
        },
        {
            "name": "example-model-3b-q8",
            "sha256": hashlib.sha256(b"spacegoat worker vector model 2").hexdigest(),
            "bytes": 3421225472,
            "license": "mit",
            "minMemoryBytes": 6442450944,
            "nCtx": 8192,
        },
    ],
}
list_message = MODEL_LIST_PREFIX + canonical(model_list).encode("utf-8")
list_sig = b64u(KEY.sign(list_message))
model_list_entry = {
    "list": model_list,
    "messageHex": list_message.hex(),
    "signature": list_sig,
    "envelopeText": canonical({"list": model_list, "sig": list_sig}),
}

# Self-checks with the library's own verification.
public_key = KEY.public_key()
for message_hex, sig in ((worker_enroll["messageHex"], worker_enroll["signature"]),
                         (worker_connect["messageHex"], worker_connect["signature"]),
                         (challenge["messageHex"], challenge_sig),
                         (model_list_entry["messageHex"], list_sig)):
    public_key.verify(base64.urlsafe_b64decode(sig + "=="), bytes.fromhex(message_hex))

out = {
    "_comment": (
        "Signature vectors for the SpaceGoat worker (spec/worker.md). Made with vector-key-1, the PUBLISHED TEST "
        "KEY of signing.json (private bytes 0, 1, 2, ... 31); never register it anywhere real. workerEnroll and "
        "workerConnect are request signatures (protocol.md section 5); challenge is the answer to the relay's "
        "challenge (worker.md section 4); modelList is a signed model list (worker.md section 7), signed here with "
        "the same test key in place of a release key. Built by gen_worker.py."
    ),
    "publicKey": PUBLIC,
    "keyId": "worker-key-1",
    "workerEnroll": worker_enroll,
    "workerConnect": worker_connect,
    "challenge": challenge,
    "modelList": model_list_entry,
}

# Bytes, not text: text-mode stdout would turn "\n" into "\r\n" on Windows.
sys.stdout.buffer.write((json.dumps(out, indent=2, ensure_ascii=True) + "\n").encode("utf-8"))
sys.stdout.buffer.flush()
