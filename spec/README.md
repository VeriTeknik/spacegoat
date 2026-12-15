# Specification

The protocol a SpaceGoat hub speaks, and the vectors an implementation is checked against.
Licence: Apache-2.0 ([`LICENSE`](LICENSE)), so that anyone may build a compatible device or service.

| File | What it is |
|---|---|
| [`protocol.md`](protocol.md) | What a hub sends, how it signs it, what the service answers |
| [`vectors/signing.json`](vectors/signing.json) | Canonical JSON cases, signed events, a signed request and a personal-data commitment |
| [`device.md`](device.md) | What a display device sends to be paired, the pairing code and key fingerprint, and its setup network |
| [`vectors/device-signing.json`](vectors/device-signing.json) | The signed enrollment request and the signed status and views requests of a paired device, with the same test key |
| [`vectors/hub-views.json`](vectors/hub-views.json) | Bodies of the views answer of `device.md` section 7.7: those a device takes, with the views it then holds, those it refuses whole, and single views it leaves out |
| [`worker.md`](worker.md) | What a worker sends to be paired, how it connects to the relay and answers its challenge, the frames the two exchange, and the signed model list |
| [`vectors/worker-signing.json`](vectors/worker-signing.json) | The signed enrollment and connect requests of a worker, the signed answer to a relay's challenge and a signed model list, with the same test key; built by [`vectors/gen_worker.py`](vectors/gen_worker.py) and checked by [`verify/test_worker_vectors.py`](verify/test_worker_vectors.py) |
| [`update.md`](update.md) | How a device learns of a software release, the signed release manifest, the checks and result codes, the device's counters, and its release, artifact and report endpoints |
| [`vectors/update.json`](vectors/update.json) | Signed release envelopes, verification cases with the expected result code, and file checks; built by [`vectors/gen_update.py`](vectors/gen_update.py) |
| [`export.md`](export.md) | The evidence export: a file an auditor can check without SpaceGoat's software, and the checks a verifier runs |
| [`vectors/export/`](vectors/export/) | Ten export files, four valid (one plain, one with redacted personal data, one with a declared gap, one with a reset) and six each broken in one way, and the expected result for each in `expected.json` |
| [`verify/spacegoat_verify.py`](verify/spacegoat_verify.py) | A reference verifier for exports in one file of standard-library Python, written from these documents alone; see [`verify/README.md`](verify/README.md) |
| [`verify/test_verify.py`](verify/test_verify.py) | Its tests: every signing vector, RFC 8032 tests 1 to 3, every export vector and malformed input |

## The vectors

`signing.json` is produced with a **published test key**: its 32 private bytes are 0, 1, 2, ... 31.
Never register that key anywhere real.
The bytes are stated here rather than in the file so that secret scanners do not mistake them for a leaked key.

- `canonical`: a value and the exact text it canonicalises to.
- `events`: the input of an event signature, the bytes that are signed (`messageHex`) and the signature.
- `request`: the parts of a request signature, the bytes that are signed and the signature.
- `pii`: a nonce, a personal-data object and its commitment.

The first four `events` entries are also pinned, with the same signatures, in the test suite of the hub service.
An implementation that reproduces every `messageHex` and every `signature` agrees with the service byte for byte.

The export vectors in `vectors/export/` use the same key, listed in each header as `vector-key-1`.
`unknown-key.jsonl` has one event signed by a **second published test key**, named `vector-key-2`, whose 32 private bytes are 32, 33, 34, ... 63.
That key is deliberately absent from the header; never register it anywhere real either.
The files are built by `hub/tests/export_vectors.rs` from fixed values only (times, nonces, UUIDs), so the suite rebuilds every file and compares it byte for byte with the one here.

The addresses in the vectors are documentation ranges (`192.0.2.0/24`, and hardware addresses `00-00-5E-00-53-xx`, RFC 7042); the names are under `.example`.

The vectors of `update.md` sign release manifests with the two published test keys above: `vector-key-1` stands for the release key `test-release-primary` and `vector-key-2` for `test-release-backup`.
A **third published test key**, whose 32 private bytes are 64, 65, 66, ... 95, signs the manifests a device must refuse because it does not embed the signer's key.
Never register any of the three anywhere real.

`update.json` holds:

- `keys`: the two public keys a test build embeds, by key id.
- `unknownSigner`: the public key of the third test key, which no device embeds.
- `envelopes`: named envelopes, each with exactly one of `envelopeText` and `envelopeHex`. The bytes a device receives are the UTF-8 encoding of `envelopeText`, so the malformed ones (a duplicate key, a float, a byte order mark) carry their defect byte for byte; an envelope whose bytes are not valid UTF-8 is given instead as `envelopeHex`, those exact bytes in lowercase hex.
- `cases`: an envelope by name, a device (`family`, `model`, `format`, the `artifact.format` its model installs, `confirmed`, `trying`, `lastFailed`, `null` when empty) and the result of section 4 of `update.md`. A case may carry its own `keys`, which replace the top-level `keys` as the two keys that device embeds; `small-order-embedded-key` uses it to embed a key of small order.
  Four `forged-r-*` cases sign with S = k * a, so [S]B - [k]A is the neutral point whatever R is: R spelled as its own encoding satisfies the equation and is refused as an R of small order; R the point of order 2, or the neutral point spelled another way, fails the equation, where a cofactored check or one that decodes R would take it. `forged-r-order-2l` is the case no rule on small order reaches: R is B plus the point of order 2, which only the cofactorless equation refuses.
- `artifacts`: the bytes received for a named envelope's file, and whether the file checks of section 4 give `ok` or `bad_artifact`.

`python3 vectors/gen_update.py > vectors/update.json` rebuilds the file byte for byte; it needs the `cryptography` package, which no device and no checker uses.

`worker-signing.json` is signed with `vector-key-1` throughout; its model list is signed with that key in place of a release key.
`python3 vectors/gen_worker.py > vectors/worker-signing.json` rebuilds it byte for byte, with the same `cryptography` package.
