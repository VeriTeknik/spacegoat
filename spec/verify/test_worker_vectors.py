# SPDX-License-Identifier: Apache-2.0
"""Tests for spec/vectors/worker-signing.json, the vectors of spec/worker.md.

Run from the repository root:  python3 -m unittest spec/verify/test_worker_vectors.py
(or python3 -I spec/verify/test_worker_vectors.py)

Every signed message is rebuilt here from its fields, as worker.md states it, and compared with `messageHex` byte for
byte; every signature is then verified with the Ed25519 routine of spacegoat_verify.py. Nothing here signs anything:
there is no private key in this file. The generator (spec/vectors/gen_worker.py) is only run, never read, by the
regeneration test at the end.
"""

import base64
import hashlib
import importlib.util
import json
import os
import re
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import spacegoat_verify as sv  # noqa: E402

VECTORS = os.path.join(HERE, "..", "vectors")
WORKER_JSON = os.path.join(VECTORS, "worker-signing.json")
GENERATOR = os.path.join(VECTORS, "gen_worker.py")

# The public key of vector-key-1 (spec/README.md), as signing.json and device-signing.json give it.
VECTOR_KEY_1_PUBLIC = "ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"

UUID_RE = re.compile(r"^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$")
HOST_RE = re.compile(r"^[a-z0-9]([a-z0-9-]*[a-z0-9])?(\.[a-z0-9]([a-z0-9-]*[a-z0-9])?)*$")
NONCE_RE = re.compile(r"^[A-Za-z0-9_-]{43}$")
TIME_RE = re.compile(r"^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}\.\d{3}Z$")
HEX64_RE = re.compile(r"^[0-9a-f]{64}$")


def b64url(text):
    return base64.urlsafe_b64decode(text + "=" * (-len(text) % 4))


def canonical_b64url(raw):
    return base64.urlsafe_b64encode(raw).rstrip(b"=").decode("ascii")


def load():
    with open(WORKER_JSON, encoding="utf-8") as f:
        return json.load(f)


def request_message(entry):
    """protocol.md section 5."""
    body = bytes.fromhex(entry["bodyHex"])
    return (
        "vt-machine/v1\n" + entry["principal"] + "\n" + entry["method"] + " " + entry["path"] + "\n"
        + entry["timestamp"] + "\n" + hashlib.sha256(body).hexdigest()
    ).encode("utf-8")


def challenge_message(relay, worker_id, nonce):
    """worker.md section 4.2: the nonce as the text received, no line feed at the end."""
    return ("spacegoat-worker-challenge/v1\n" + relay + "\n" + worker_id + "\n" + nonce).encode("utf-8")


MODEL_LIST_PREFIX = b"spacegoat-model-list/v1\n"


def model_list_message(lst):
    """worker.md section 7: the prefix, then the canonical list in UTF-8."""
    return MODEL_LIST_PREFIX + sv.canonical_json(lst).encode("utf-8")


def flip(data, bit):
    out = bytearray(data)
    out[bit // 8] ^= 1 << (bit % 8)
    return bytes(out)


class WorkerVectors(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.vec = load()
        cls.public = b64url(cls.vec["publicKey"][len("ed25519:"):])

    def assert_signed(self, message, signature_text):
        signature = b64url(signature_text)
        self.assertEqual(len(signature), 64)
        self.assertEqual(canonical_b64url(signature), signature_text, "signature not in canonical base64url")
        self.assertTrue(sv.ed25519_verify(self.public, message, signature))
        for bit in (0, 255, 256, 511):
            self.assertFalse(sv.ed25519_verify(self.public, message, flip(signature, bit)), "sig bit %d" % bit)

    def test_shape(self):
        """An empty or renamed file must not pass by having nothing to test."""
        self.assertEqual(self.vec["publicKey"], VECTOR_KEY_1_PUBLIC)
        self.assertEqual(len(self.public), 32)
        self.assertEqual(self.vec["keyId"], "worker-key-1")
        for name in ("workerEnroll", "workerConnect", "challenge", "modelList"):
            self.assertIn(name, self.vec)

    def test_worker_enroll(self):
        entry = self.vec["workerEnroll"]
        self.assertEqual(entry["principal"], "worker-enroll")
        self.assertEqual((entry["method"], entry["path"]), ("POST", "/api/ops/workers/enroll"))
        body = json.loads(bytes.fromhex(entry["bodyHex"]).decode("utf-8"))
        self.assertEqual(sorted(body), ["code", "publicKey"])
        self.assertEqual(body["publicKey"], self.vec["publicKey"])
        self.assertRegex(body["code"], r"^[ACDEFGHJKLMNPQRTUVWXY34679]{8}$")
        message = request_message(entry)
        self.assertEqual(message.hex(), entry["messageHex"])
        self.assert_signed(message, entry["signature"])

    def test_worker_connect(self):
        entry = self.vec["workerConnect"]
        self.assertEqual((entry["method"], entry["path"], entry["bodyHex"]), ("GET", "/v1/worker/connect", ""))
        self.assertTrue(entry["principal"].startswith("worker:"))
        self.assertRegex(entry["principal"][len("worker:"):], UUID_RE)
        self.assertRegex(entry["timestamp"], r"^\d{10}$")
        message = request_message(entry)
        self.assertEqual(message.hex(), entry["messageHex"])
        self.assert_signed(message, entry["signature"])

    def test_challenge(self):
        entry = self.vec["challenge"]
        self.assertRegex(entry["relay"], HOST_RE)
        self.assertRegex(entry["workerId"], UUID_RE)
        self.assertEqual("worker:" + entry["workerId"], self.vec["workerConnect"]["principal"])
        self.assertRegex(entry["nonce"], NONCE_RE)
        self.assertEqual(canonical_b64url(b64url(entry["nonce"])), entry["nonce"])
        self.assertEqual(len(b64url(entry["nonce"])), 32)
        # The two frames as they travel: the challenge carries the fields, the hello carries the signature.
        self.assertEqual(json.loads(entry["challengeFrame"]),
                         {"t": "challenge", "nonce": entry["nonce"], "relay": entry["relay"]})
        self.assertEqual(json.loads(entry["helloFrame"]), {"t": "hello", "sig": entry["signature"]})
        message = challenge_message(entry["relay"], entry["workerId"], entry["nonce"])
        self.assertEqual(message.hex(), entry["messageHex"])
        self.assert_signed(message, entry["signature"])

    def test_challenge_with_another_field_fails(self):
        """A nonce, relay name or worker id other than the one signed does not verify (worker.md section 4.3)."""
        entry = self.vec["challenge"]
        signature = b64url(entry["signature"])
        nonce = entry["nonce"]
        other_nonce = ("B" if nonce[0] != "B" else "C") + nonce[1:]
        tampered = {
            "nonce": challenge_message(entry["relay"], entry["workerId"], other_nonce),
            "relay": challenge_message("other-" + entry["relay"], entry["workerId"], nonce),
            "workerId": challenge_message(entry["relay"], "00000000-0000-4000-8000-000000000003", nonce),
            "trailing line feed": challenge_message(entry["relay"], entry["workerId"], nonce) + b"\n",
        }
        for what, message in tampered.items():
            with self.subTest(what):
                self.assertFalse(sv.ed25519_verify(self.public, message, signature))

    def test_model_list(self):
        entry = self.vec["modelList"]
        lst = entry["list"]
        self.assertEqual(sorted(lst), ["expires", "models", "seq", "v"])
        self.assertEqual(lst["v"], 1)
        self.assertRegex(lst["expires"], TIME_RE)
        self.assertGreater(len(lst["models"]), 0)
        for model in lst["models"]:
            self.assertEqual(sorted(model), ["bytes", "license", "minMemoryBytes", "nCtx", "name", "sha256"])
            self.assertRegex(model["sha256"], HEX64_RE)
        message = model_list_message(lst)
        self.assertEqual(message.hex(), entry["messageHex"])
        self.assert_signed(message, entry["signature"])
        envelope = json.loads(entry["envelopeText"])
        self.assertEqual(envelope, {"list": lst, "sig": entry["signature"]})
        # The signature is over the canonical list, whatever the spacing of the envelope it came in.
        self.assertEqual(model_list_message(envelope["list"]), message)

    def test_model_list_changed_does_not_verify(self):
        entry = self.vec["modelList"]
        signature = b64url(entry["signature"])
        lst = json.loads(json.dumps(entry["list"]))
        lst["seq"] += 1
        self.assertFalse(sv.ed25519_verify(self.public, model_list_message(lst), signature))

    def test_model_list_without_prefix_does_not_verify(self):
        """The signature covers the prefix: the bare canonical list does not verify (domain separation)."""
        entry = self.vec["modelList"]
        bare = sv.canonical_json(entry["list"]).encode("utf-8")
        self.assertFalse(sv.ed25519_verify(self.public, bare, b64url(entry["signature"])))


class Regeneration(unittest.TestCase):
    def test_vectors_regenerate_identically(self):
        """gen_worker.py rebuilds worker-signing.json byte for byte. Run, not read."""
        if importlib.util.find_spec("cryptography") is None:
            reason = "the cryptography package is missing; gen_worker.py needs it to rebuild worker-signing.json"
            if os.environ.get("SPACEGOAT_REQUIRE_REGEN") == "1":
                self.fail(reason + " (SPACEGOAT_REQUIRE_REGEN=1 forbids skipping)")
            print("skipped test_vectors_regenerate_identically: " + reason, file=sys.stderr)
            self.skipTest(reason)
        result = subprocess.run([sys.executable, GENERATOR], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                cwd=VECTORS, timeout=300)
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        with open(WORKER_JSON, "rb") as f:
            self.assertEqual(result.stdout, f.read(), "gen_worker.py output differs from worker-signing.json")


if __name__ == "__main__":
    unittest.main()
