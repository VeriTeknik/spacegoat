# Reference verifier

`spacegoat_verify.py` checks a SpaceGoat evidence export ([`../export.md`](../export.md)) without any SpaceGoat software.
It is one file of plain Python 3.9 or later, standard library only, so an auditor can read all of it before running it.
Licence: Apache-2.0, like the rest of `spec/`.

It is a second, independent implementation.
It was written from [`../protocol.md`](../protocol.md), [`../export.md`](../export.md), the vectors in [`../vectors/`](../vectors/) and RFC 8032 alone.
It shares no code with the hub agent in `hub/`, and its author did not read that code.
Ed25519 verification is implemented inside the file from RFC 8032 section 5.1; there is no signing code and no private key anywhere in this directory.

## Running it

```sh
python3 spacegoat_verify.py EXPORT.jsonl           # human-readable report
python3 spacegoat_verify.py EXPORT.jsonl --json    # one JSON object with the same facts
python3 spacegoat_verify.py --self-test ../vectors/export
python3 -m unittest spec/verify/test_verify.py     # from the repository root
```

The verifier only reads its input.
It writes no file, opens no network connection and never executes anything it reads.

## Exit status

| Status | Meaning |
|---|---|
| `0` | Every check passed (`form`, `key`, `signature`, `sequence`, `commitment`). |
| `1` | At least one check failed. |
| `2` | The header is unreadable (export.md section 2), the file cannot be read, or the command line is wrong. |

With `--self-test`, `0` means every file named in `expected.json` gave the expected exit status, check states, `redacted` count and `firstFailedSeq`, compared in type as well as value (`false` is not `0`).
`1` means at least one disagreed, `expected.json` names no file, a file it names is missing, or the directory holds a `.jsonl` it does not name.
`2` means the directory or `expected.json` could not be read.

The exit status is always `0`, `1` or `2`.
If the report cannot be written (standard output closed, a broken pipe such as `| head -1`, any write error), the verifier never exits `0`: it exits `1` when a check failed and `2` otherwise, and says so on standard error when it can.

## What the report states

- the source id, the range `fromSeq..toSeq`, and, when `fromSeq` is above 1, that the file starts at that number and not at 1;
- the number of event lines read, the number of them that are well-formed events, and the number of redacted events;
- the state of each of the five checks and the first failed sequence number;
- the SHA-256 fingerprint of every public key in the header, with the reminder that it must be compared with the registration record;
- the last sequence number, with the reminder that events after it cannot be known from the file;
- each failure with its line, sequence number, check and reason;
- a result line that states its own limit: `PASSED` means every event is consistent with the keys named in the file, and those keys are not verified by it.

`--json` prints one object with the same facts, including `startsAtOne`, `eventLinesRead` and `eventsWellFormed`.

Neither text from the file nor the file's name is printed raw.
From the file, only the source id, key ids and numbers are printed, which the rules restrict to a safe alphabet.
The file name is printed as an escaped ASCII literal, so control characters, a line break or bytes that are not UTF-8 in a name can neither forge a line of the report nor make printing fail.

## What it proves

When every check passes:

- every line is well formed and keeps the value rules (no floating-point numbers, no duplicate keys, valid Unicode);
- every event is signed by one of the keys listed in the header, over exactly the fields in the file;
- the sequence numbers run from `fromSeq` to `toSeq` without a hole, except where the hub itself declared a gap or a reset in a signed event;
- every personal-data object still present matches the commitment the hub signed.

## What it does not prove

This list is export.md section 7.

- **Events after `toSeq`.**
  An export says nothing about events after its last one.
  Events removed from the end of a file, together with a lowered `toSeq`, cannot be seen.
  The verifier states the last sequence number so that a reader can compare it with what the service reports for the source.
- **Events before `fromSeq`.**
  An export says nothing about events before its first one.
  Events removed from the start of a file, together with a raised `fromSeq`, cannot be seen: such a file passes every check.
  When `fromSeq` is above 1, the verifier says plainly that the file starts at that number and not at 1.
- **That the keys are the registered keys.**
  The header names keys; whoever wrote the file chose them.
  That a key is the one a person registered for the hub must be checked against the registration record.
  The verifier prints each key's SHA-256 fingerprint for that comparison.
- **The clock.**
  `observedAt` is the hub's clock, signed.
  A signature proves that the hub said the time, not that the time was right.
- **The observation.**
  A signature proves that the hub with that key reported an event, not that what it reported was true of the network.
- **Key revocation.**
  Version 1 has no record of when a key stopped being valid.
  An event signed by a listed key is accepted whatever its time.

## Rules where two verifiers could easily differ

export.md states each of these; they are listed here because a verifier built in a hurry would get them wrong.

- The signature check is the cofactorless rule of export.md section 5: the encoding of R' = [S]B - [k]A must equal the R bytes, `S` must be below L, and a public key that does not decode is refused.
  A public key of small order is not refused, and anyone can make signatures that pass under it: compare the fingerprints.
- Base64url keys and signatures are accepted only in their canonical spelling (no padding, unused low bits zero).
- A line starts with `{` and ends with `}`: a CR before the LF, or any whitespace around the object, fails `form`.
- Nothing may be nested deeper than 64 levels; the verifier counts the depth itself before parsing, so the result does not depend on the Python version.
- A broken line takes the next expected number, passes `sequence` unless that number is above `toSeq`, and is evaluated by no other check; an empty line after the last LF is such a line.
- An attribute of a sequence kind that is missing or not an integer fails `sequence`, not `form`; a declared gap starts at 1 or later.
- An explicit `"piiCommitment": null` fails `form`: an event without personal data omits the field.
- Key ids are matched in full, and the year `0000` is accepted in `observedAt`: the form is checked, not the plausibility of the time.
- `-0` fails `form`, and object keys are compared after their escapes are decoded, so `"a"` and `"a"` in one object are a duplicate.
- "The first event" is the first line after the header even when that line is broken.

## The release checker

`spacegoat_update.py` checks a release envelope and its file by [`../update.md`](../update.md) section 4.
It is a second implementation of that section, beside the device's own, in the same terms as the export verifier: one file of plain Python 3.9 or later, standard library only.
It was written from `update.md`, protocol.md section 2, export.md sections 4 and 5 and RFC 8032 alone.
Its first version was written without reading the vector generator (`../vectors/gen_update.py`) or any device code, and passed every vector on its first run. Later rule changes (the artifact format check) edited the contract, the generator and the checker in one change; each such change adds a vector that failed against the old checker first.
It imports nothing from `spacegoat_verify.py`: the Ed25519 verification routine is a copy, so that each file can be read alone.

It has two functions and no command line:

- `check_envelope(envelope, device, keys)` returns one of the codes of update.md section 4 (`malformed`, `busy`, `unknown_key`, `bad_signature`, `wrong_family`, `wrong_model`, `not_newer`, `failed_before`, `needs_intermediate`, `ok`). The envelope is the bytes the device received; a `str` is taken as its UTF-8 encoding. `device` holds `family`, `model`, `format` (the `artifact.format` its model installs), `confirmed`, `trying` and `lastFailed` (`None` when empty). `keys` maps each embedded key id to its public key text.
- `check_artifact(manifest, data)` returns `ok` or `bad_artifact`: the length first, then the SHA-256.

```sh
python3 -m unittest spec/verify/test_update.py     # from the repository root
```

The tests run every `cases` and `artifacts` entry of [`../vectors/update.json`](../vectors/update.json), and rebuild that file with the generator and compare it byte for byte.
The rebuild needs the `cryptography` package; without it that one test is skipped and says so, unless `SPACEGOAT_REQUIRE_REGEN=1` is set, in which case it fails (CI sets it and installs a pinned `cryptography`).

Where it differs from the export verifier:

- A public key of **small order** is refused (`bad_signature`), as update.md section 3 adds; the export verifier does not refuse one.
- JSON whitespace around the envelope is allowed (update.md section 4), where an export line must start with `{` and end with `}`.
- An envelope longer than 2048 bytes is `malformed`.

## Memory

The verifier reads the whole file into memory before checking it.
A 200 000-line file took about 67 MB.

## Speed

Measured on an Apple M4 Max with Python 3.15 and Python 3.9: about 2 ms per event, that is **about 20 seconds per 10 000 events**.
Almost all of it is the two scalar multiplications of each Ed25519 verification in plain Python.
The whole `valid.jsonl` vector (7 events) runs in about 0.05 seconds, interpreter start included.
