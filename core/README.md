# core

The portable core of a SpaceGoat display device, in plain C99.
The contract it implements is [`spec/device.md`](../spec/device.md).

It has no platform headers, no dynamic memory and no I/O.
The network, the clock, randomness, storage and the screen belong to a board; the core decides what to do with what they report.
That is what lets all of it run on a host, against the vectors published in [`spec/vectors/`](../spec/vectors/).

| Part | What it does |
|---|---|
| `sg_sha256`, `sg_hex`, `sg_b64url`, `sg_wipe` | Hashing and encoding |
| `sg_identity_from_seed`, `sg_sign_request` | The device key and the request signature |
| `sg_pairing_code`, `sg_fingerprint` | The code a device shows and the fingerprint of its key |
| `sg_enroll_*` | Asking to be paired: when to ask, what each answer means, what the screen should say |
| `sg_flow_settings`, `sg_flow_sound` | The settings of [`spec/device.md`](../spec/device.md) 7.8, read with the status and gone with it; every sound of the flow passes one gate, and a sound held back is never made later |
| `sg_dark_due`, `sg_dark_*` | When a calm screen goes dark (section 8.5): one rule for every board that can turn its screen's light off; `screenOff` 0 is never |
| `sg_release_check`, `sg_release_artifact_ok`, `sg_release_key_set` | The release check of [`spec/update.md`](../spec/update.md): a release envelope judged as its section 4 says, the downloaded file after `ok`, and an embedded key built from its text (a text that does not decode keeps its id and is `bad_signature`) |

Everything is declared in [`include/sg/core.h`](include/sg/core.h), the release check in [`include/sg/release.h`](include/sg/release.h).

## Build and test

```sh
make test       # the tests
make test-san   # the same under the address and undefined-behaviour sanitizers
```

A C99 compiler, `make` and `python3` are enough.
`tests/gen_vectors.py` turns `spec/vectors/device-signing.json` and the other vector files the tests use (`update.json` among them) into headers, so the tests need no JSON library.

## What a board must provide

- **Random bytes** from a hardware generator whose entropy source is running, for the key seed and the pairing code. The core notices a generator that is stuck on values it discards, not one stuck on a value it accepts: check the generator's health on the board.
- **Storage** for the 32-byte seed, the device id and the code. The seed is the device's identity: store it encrypted where the hardware allows it, and never log it.
- **Two clocks:** a monotonic one for scheduling (`now_s`) and the wall clock for the request timestamp. When the core asks for the clock to be set, the board paces its own retries of the time service.
- **Wiping the key:** `sg_identity_wipe` when the identity is no longer needed, and on reset.
- **An HTTPS client** that verifies the server certificate and follows no redirect.

## Third-party code

`third_party/monocypher/` is Monocypher 4.0.3, unmodified, under its own licence (`LICENCE.md` there).
`SHA256SUMS` lists the digests of the files as released; CI also fetches the release archive, checks its pinned digest and compares the files with it byte for byte.
Monocypher has no SHA-256, so `src/sg_sha256.c` is this project's own, checked against the examples of FIPS 180-4.
Monocypher's signature check is cofactored, and the release contract asks for the cofactorless one (R compared byte for byte with the encoding of [S]B - [k]A), so `src/sg_release.c` verifies release signatures with group arithmetic of its own, taking only SHA-512 and the reduction mod L from Monocypher.
