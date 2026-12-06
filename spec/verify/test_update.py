# SPDX-License-Identifier: Apache-2.0
"""Tests for spacegoat_update.py.

Run from the repository root:  python3 -m unittest spec/verify/test_update.py

Every `cases` entry of spec/vectors/update.json becomes one test of check_envelope, and every `artifacts` entry one
test of check_artifact. The harness only reads the file: it turns an envelope into the bytes a device receives and
hands them over unjudged; whether those bytes are `malformed` is the checker's decision alone.
Nothing here signs anything: there is no private key in this file.
"""

import importlib.util
import json
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import spacegoat_update as su  # noqa: E402

VECTORS = os.path.join(HERE, "..", "vectors")
UPDATE_JSON = os.path.join(VECTORS, "update.json")
GENERATOR = os.path.join(VECTORS, "gen_update.py")


def load_vectors():
    with open(UPDATE_JSON, encoding="utf-8") as f:
        return json.load(f)


VECTORS_DATA = load_vectors()


def envelope_bytes(entry):
    """The bytes a device receives (spec/README.md): UTF-8 of `envelopeText`, or `envelopeHex` decoded.

    A text that cannot be encoded (a lone surrogate written raw into the vector file) is passed on as the str itself,
    so the checker decides; the harness never judges an envelope.
    """
    has_text, has_hex = "envelopeText" in entry, "envelopeHex" in entry
    if has_text == has_hex:
        raise AssertionError("envelope %r must have exactly one of envelopeText and envelopeHex" % entry["name"])
    if has_hex:
        return bytes.fromhex(entry["envelopeHex"])
    try:
        return entry["envelopeText"].encode("utf-8")
    except UnicodeEncodeError:
        return entry["envelopeText"]


ENVELOPES = {entry["name"]: entry for entry in VECTORS_DATA["envelopes"]}


def manifest_of(envelope_name):
    """The manifest an artifact entry refers to, read from the envelope the device accepted."""
    raw = envelope_bytes(ENVELOPES[envelope_name])
    text = raw.decode("utf-8") if isinstance(raw, bytes) else raw
    return json.loads(text)["manifest"]


class VectorFileShape(unittest.TestCase):
    """An empty or renamed file must not pass by having nothing to test."""

    def test_counts_are_not_zero(self):
        self.assertGreater(len(VECTORS_DATA["envelopes"]), 0)
        self.assertGreater(len(VECTORS_DATA["cases"]), 0)
        self.assertGreater(len(VECTORS_DATA["artifacts"]), 0)
        self.assertEqual(len(VECTORS_DATA["keys"]), 2)

    def test_names_are_unique_and_every_reference_exists(self):
        self.assertEqual(len(ENVELOPES), len(VECTORS_DATA["envelopes"]))
        case_names = [case["name"] for case in VECTORS_DATA["cases"]]
        self.assertEqual(len(set(case_names)), len(case_names))
        artifact_names = [entry["name"] for entry in VECTORS_DATA["artifacts"]]
        self.assertEqual(len(set(artifact_names)), len(artifact_names))
        for case in VECTORS_DATA["cases"]:
            self.assertIn(case["envelope"], ENVELOPES, case["name"])
        for entry in VECTORS_DATA["artifacts"]:
            self.assertIn(entry["manifestName"], ENVELOPES, entry["name"])

    def test_every_expected_code_is_a_code_of_section_4(self):
        for case in VECTORS_DATA["cases"]:
            self.assertIn(case["expect"], su.ENVELOPE_CODES, case["name"])
        for entry in VECTORS_DATA["artifacts"]:
            self.assertIn(entry["expect"], ("ok", "bad_artifact"), entry["name"])


class EnvelopeCases(unittest.TestCase):
    """One test per `cases` entry; methods are added below."""


class ArtifactCases(unittest.TestCase):
    """One test per `artifacts` entry; methods are added below."""


def _method_name(prefix, name):
    return "test_%s_%s" % (prefix, "".join(c if c.isalnum() else "_" for c in name))


def _envelope_test(case):
    def test(self):
        keys = case.get("keys", VECTORS_DATA["keys"])
        got = su.check_envelope(envelope_bytes(ENVELOPES[case["envelope"]]), case["device"], keys)
        self.assertEqual(got, case["expect"], "case %r: %s" % (case["name"], case.get("note", "")))

    return test


def _artifact_test(entry):
    def test(self):
        got = su.check_artifact(manifest_of(entry["manifestName"]), bytes.fromhex(entry["bytesHex"]))
        self.assertEqual(got, entry["expect"], "artifact %r" % entry["name"])

    return test


for _case in VECTORS_DATA["cases"]:
    _name = _method_name("case", _case["name"])
    assert not hasattr(EnvelopeCases, _name), _name
    setattr(EnvelopeCases, _name, _envelope_test(_case))

for _entry in VECTORS_DATA["artifacts"]:
    _name = _method_name("artifact", _entry["name"])
    assert not hasattr(ArtifactCases, _name), _name
    setattr(ArtifactCases, _name, _artifact_test(_entry))


class Interface(unittest.TestCase):
    """Things the vectors do not state but update.md does."""

    def test_check_envelope_accepts_text(self):
        case = VECTORS_DATA["cases"][0]
        entry = ENVELOPES[case["envelope"]]
        if "envelopeText" not in entry:
            self.skipTest("first case is a hex envelope")
        keys = case.get("keys", VECTORS_DATA["keys"])
        self.assertEqual(su.check_envelope(entry["envelopeText"], case["device"], keys), case["expect"])

    def test_a_text_with_a_lone_surrogate_is_malformed(self):
        device = {"family": "gosterge", "model": "cores3", "format": "esp-app", "confirmed": 0, "trying": None, "lastFailed": None}
        self.assertEqual(su.check_envelope('{"manifest":"\ud800"}', device, VECTORS_DATA["keys"]), "malformed")

    def test_artifact_one_byte_short_and_one_byte_long(self):
        manifest = {"artifact": {"sha256": "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                                 "size": 1, "format": "esp-app"}}
        self.assertEqual(su.check_artifact(manifest, b""), "bad_artifact")
        self.assertEqual(su.check_artifact(manifest, b"ab"), "bad_artifact")


class Regeneration(unittest.TestCase):
    def test_vectors_regenerate_identically(self):
        """gen_update.py rebuilds update.json byte for byte (spec/README.md). Run, not read."""
        if importlib.util.find_spec("cryptography") is None:
            reason = "the cryptography package is missing; gen_update.py needs it to rebuild update.json"
            if os.environ.get("SPACEGOAT_REQUIRE_REGEN") == "1":
                self.fail(reason + " (SPACEGOAT_REQUIRE_REGEN=1 forbids skipping)")
            print("skipped test_vectors_regenerate_identically: " + reason, file=sys.stderr)
            self.skipTest(reason)
        result = subprocess.run([sys.executable, GENERATOR], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                cwd=VECTORS, timeout=300)
        self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
        with open(UPDATE_JSON, "rb") as f:
            self.assertEqual(result.stdout, f.read(), "gen_update.py output differs from update.json")


if __name__ == "__main__":
    unittest.main()
