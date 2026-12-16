# SpaceGoat software update

Version 1. Licence: Apache-2.0 (see [`LICENSE`](LICENSE)).

This document says how a SpaceGoat device learns that new software exists, how it decides whether to install it, and what it tells the hub service afterwards.
It covers display devices ([`device.md`](device.md)) and hubs ([`protocol.md`](protocol.md)) alike.
It is written so that a device, the hub service and an independent checker can each be built from it and agree byte for byte, checked against the vectors in [`vectors/update.json`](vectors/update.json).

Nothing here is secret.
A device installs only software whose release is signed by a key built into the device; knowing the format gives no way to make a device install anything.

## 1. Roles

- The **signer** holds the release private keys, on hardware of its own, away from the hub service. It signs one manifest per release (section 2).
- The **hub service** stores signed releases and their files, decides which release each device is offered, and serves them. It holds no release private key.
- A **device** (a display device or a hub) verifies every release itself (section 4), keeps three counters (section 5), installs only what passes, and reports what it did (section 9).

A device only ever makes outbound requests to its hub service, as in the rest of the protocol.
The hub service can choose among signed releases; it cannot make one (section 12).

Sections 7 to 9 are written for a display device, whose principal is `device:<id>` ([`device.md`](device.md) section 7.1).
A hub makes the same three requests with its own principal and key, `source:<source UUID>` ([`protocol.md`](protocol.md) section 5), and the hub service answers them for that source exactly as it does for a device.

## 2. Manifest

Every release has one manifest.
A manifest is per release, not per device: the same manifest goes to every device of its family and model, and it does not expire.
Freshness comes from the counters (section 5), not from the manifest.

A manifest is a JSON object with exactly these nine fields, all required, and no other:

| Field | Value |
|---|---|
| `family` | `gosterge` (a display device) or `hub` |
| `model` | `^[a-z0-9][a-z0-9-]{1,31}$`: the hardware and image recipe the release is built for (section 10) |
| `version` | `^[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}$`. For display only; it is never compared |
| `counter` | An integer from 1 to 2^53 - 1. Counters belong to a family and model: every release of a family and model has a greater counter than every release of that family and model before it. Releases of different models may carry the same counter, as the vectors do |
| `minSourceCounter` | An integer from 0 to `counter` - 1: the lowest confirmed counter a device may install this release from |
| `securityFix` | `true` or `false` |
| `chipSecurityVersion` | An integer from 0 to 15 when `family` is `gosterge` and `artifact.format` is `esp-app`; `null` otherwise |
| `artifact` | An object with exactly three fields, all required: `sha256`, `size`, `format` |
| `artifact.sha256` | 64 lowercase hex digits: the SHA-256 of the whole file the device downloads |
| `artifact.size` | An integer from 1 to 4294967295: the length of that file in bytes |
| `artifact.format` | `esp-app` or `rauc-bundle` |
| `publishedAt` | Exactly `YYYY-MM-DDTHH:MM:SS.fffZ` (UTC, milliseconds, a literal `Z`), a day that exists in the proleptic Gregorian calendar, hours 00 to 23, minutes and seconds 00 to 59 |

- `artifact.sha256` and `artifact.size` describe the file as the device receives it. For `rauc-bundle` that is the whole bundle; for `esp-app` it is the application image with its boot signature already appended. The file is signed for booting first, and the manifest then carries the digest of the signed file.
- `securityFix` is inside the signature: the hub service cannot call a release a security fix on its own.
- A greater counter includes every security fix of every smaller counter of the same family and model. A fix released from an older branch that lacks some of them cannot take a greater counter.
- `chipSecurityVersion` is the anti-rollback number the image itself carries for the chip of an `esp-app` board. It is in the manifest so that it is signed and visible; it rises only for a fix that must forbid older images on the chip for good, and the chip allows it to rise at most 16 times in a device's life. A device makes no decision by it in this version beyond the form check of section 4.
- `publishedAt` is checked only as the table says. A device never compares it with its clock.

An example, as canonical JSON (section 3):

```json
{"artifact":{"format":"esp-app","sha256":"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08","size":1835008},"chipSecurityVersion":0,"counter":12,"family":"gosterge","minSourceCounter":0,"model":"cores3","publishedAt":"2026-12-01T09:00:00.000Z","securityFix":false,"version":"1.4.0"}
```

## 3. Signature and envelope

The signed message is the ASCII text `spacegoat-release/v1` and one line feed, followed by the canonical JSON of the manifest ([`protocol.md`](protocol.md) section 2) in UTF-8:

```
"spacegoat-release/v1\n" + canonicalJson(manifest)
```

The signature is Ed25519 (RFC 8032) over those bytes.
Every value a manifest may hold is ASCII, so the signed message is ASCII.

A release travels as an **envelope**, a JSON object with exactly two fields:

```json
{"manifest":{...},"signature":"ed25519:<keyId>:<signature>"}
```

| Field | Value |
|---|---|
| `manifest` | The manifest of section 2 |
| `signature` | `ed25519:`, the key id, `:`, and the 64 signature bytes in base64url without padding, in their canonical spelling ([`export.md`](export.md) section 4): exactly 86 characters |

The key id follows the grammar of [`protocol.md`](protocol.md) section 3, `^[a-z0-9][a-z0-9-]{2,62}$`.
The key ids a release may name are those of section 11: `release-primary` and `release-backup` in a production build, `test-release-primary` and `test-release-backup` in a test build.

The envelope need not be written in canonical form: a device rebuilds the canonical form of the manifest itself and verifies the signature over that.
The hub service sends it compact, with keys sorted, as the vectors do.

**How a signature is verified.** Over the message above and the public key the device embeds under the named key id, exactly as the `signature` check of [`export.md`](export.md) section 5, steps 1 to 5: a public key whose `y` is not below p or has no point fails; an `S` not below the group order L fails; `R` is never decoded and must equal the encoding of [S]B - [k]A byte for byte (the cofactorless equation).
Two rules are added here.
A public key of **small order** fails.
A key `A` is of small order when [8]A is the neutral element (the point with x = 0 and y = 1).
A device never embeds such a key, and a build that would embed one is refused; the check stays in the verification so that the rule does not rest on the build alone.
An `R` that is, byte for byte, the encoding (RFC 8032 section 5.1.2) of a point of small order fails as well.
The equation already refuses every spelling that is not an encoding. Under a key of prime order the only point of small order [S]B - [k]A can be is the neutral element, reached with S = k·a; some Ed25519 libraries refuse its encoding as `R` (`01` followed by 31 zero bytes) and others take it, so the rule decides it.
An embedded key whose text is not `ed25519:` followed by 32 bytes in canonical base64url without padding cannot verify anything and fails in the same way: the result is `bad_signature` (section 4, step 4).

## 4. Verification

A device judges an envelope in the order below.
The first rule that applies gives the result, and nothing after it is evaluated.
Every result is one of the eleven codes of this section.

| Step | The device finds | Result |
|---|---|---|
| 1 | The envelope breaks a rule of form (below) | `malformed` |
| 2 | It has a release on trial: its `trying` counter is set (section 5) | `busy` |
| 3 | The key id in `signature` is not, in full, the id of one of the two release keys the device embeds | `unknown_key` |
| 4 | The signature does not verify under that key (section 3), that key is of small order, or `R` is the encoding of a point of small order | `bad_signature` |
| 5 | `manifest.family` is not the device's family | `wrong_family` |
| 6 | `manifest.model` is not the device's model, or `artifact.format` is not the format its model installs (section 10) | `wrong_model` |
| 7 | `manifest.counter` is less than or equal to the device's `confirmed` | `not_newer` |
| 8 | `lastFailed` is set and `manifest.counter` is less than or equal to it | `failed_before` |
| 9 | The device's `confirmed` is less than `manifest.minSourceCounter` | `needs_intermediate` |
| 10 | None of the above | `ok` |

**Rules of form (step 1).** The envelope is `malformed` when any of these holds:

- it is longer than 2048 bytes, is not valid UTF-8, starts with a byte order mark, or is not exactly one JSON value (RFC 8259) with nothing but JSON whitespace around it;
- that value is not an object, or breaks a value rule of [`export.md`](export.md) section 4: a floating-point number (`1.0`, `1e3`), `-0`, an integer beyond ±(2^53 - 1), a key that is empty or not printable ASCII, a lone surrogate, the same key twice in one object (compared after escapes are decoded), nesting deeper than 64 levels;
- the envelope does not have exactly the two fields of section 3, the manifest not exactly the nine fields of section 2, or `artifact` not exactly its three;
- a field is of the wrong type or outside its bounds in section 2, `minSourceCounter` is not below `counter`, or `chipSecurityVersion` disagrees with `family` and `artifact.format` (an integer where it must be `null`, or `null` where it must be an integer);
- `signature` is not `ed25519:`, a key id of the grammar of section 3, `:` and 86 characters of base64url that decode to 64 bytes in their canonical spelling.

A field's name and a string value are compared after their escapes are decoded: `"gosterge"` is `gosterge`.
A signature that is well formed but whose `S` is not below L is not `malformed`; it is `bad_signature` (step 4).

**The release on trial (step 2).** A device with a release on trial installs nothing else until that trial ends (section 5).
`busy` comes after `malformed` and before every check of the signature, so a device on trial need not verify anything.

**The file.** After `ok` the device downloads the file (section 8) and checks it, in this order:

1. The number of bytes received is `artifact.size`. A device stops reading when it has received `artifact.size` + 1 bytes: a file one byte longer is already wrong.
2. The SHA-256 of the bytes received is `artifact.sha256`.

If either fails, the result is `bad_artifact`.
A file that is complete, as its endpoint says (section 8), but shorter than `artifact.size` fails the first check.
Only a transfer that is interrupted (a lost connection, no answer) is not a result: the device continues it (section 8).

**What may be written.** Nothing is written to the boot target, and nothing is handed to an installer, unless the result of the table is `ok` and the file passed both checks.
The whole file is checked before any part of it is handed on: a `rauc-bundle` is not streamed into the installer.
Bytes that were downloaded but did not pass may remain in the slot that is not running; they are never run, and they never become the boot target.

A device reports every result of this section (section 9).

## 5. Counters on the device

A device keeps three values in storage that survives a restart:

| Value | Content |
|---|---|
| `confirmed` | The counter of the highest release that was confirmed on this device |
| `trying` | The counter of the release installed and not yet confirmed; empty when there is none |
| `lastFailed` | The counter of the last release that was tried and rolled back; empty when there is none |

Each image knows its own counter: the counter of the release it was built as, or 0 for a build that is not a release.
The signer signs only a manifest whose `counter` equals the counter embedded in the image the manifest describes; recognising a rollback depends on it.

**First start.** A device that has no stored values stores `confirmed` as the counter of the image it runs, with `trying` and `lastFailed` empty. A device whose stored values are gone while a `switchedTo` marker, a `confirming` mark or a `rolled-back` record is there (or one of them cannot be read) is not at its first start: its values were lost, and it decides nothing until they are back.

**An image put on by hand.** At every start with `trying` empty, a device whose running image's counter is greater than `confirmed`, and greater than `lastFailed` when that is set, stores `confirmed` as that counter (the device was flashed by hand) and empties `lastFailed`. An image whose counter is at or below `lastFailed` is never confirmed, by this rule or any other.
When the running image's counter is lower, `confirmed` stays: a lower image reaches a device only by hand, and this rule never lowers `confirmed`.

**Installing.** After `ok` and a file that passed (section 4), the device:

1. writes the file to the slot that is not running;
2. removes any existing `switchedTo` marker and any `confirming` mark (confirming, below), then stores `trying` as the manifest's counter;
3. sets the new slot as the boot target for one trial start; when the platform call that changes the boot target fails, the device empties `trying`, leaves `lastFailed` as it is, removes nothing else, and reports `lastResult` `none`, and the attempt ends (section 6);
   when the call gets no answer at all (a lost reply, a timeout), the platform may still have made the change: the device asks the platform which slot the next start goes to. If it names the new slot, the switch happened and the device goes on with step 4. If it does not, the device keeps `trying`, writes no marker, and starts again (step 5): the next start then finds the new image (and confirms it as usual) or the old one with no marker (`trying` emptied, `lastResult` `none`), as the rules below decide;
4. right after the platform call that changes the boot target returns success, writes the marker `switchedTo: <slot> <counter>`, with the slot and the counter of `trying`, in a write that is whole or absent after a power cut: for `esp-app`, an NVS value, written after `esp_ota_set_boot_partition` returns `ESP_OK` (NVS replaces a value whole or not at all); for `rauc-bundle`, a file on the data partition (a temporary file, fsync, rename, then an fsync of the directory that holds the marker, so that the rename itself survives a power cut);
5. starts again.

`trying` is stored before the boot target changes, so a power cut between the two leaves a stored `trying` whose image was never made the boot target.
The next start finds this from the evidence of the table below and does not count it as a failed trial.
A power cut never leaves a device between two images: the boot target changes in one write, and the device starts either the old image or the new one.

**On trial.** While `trying` is set, the device accepts no other update: every envelope is `busy` (section 4, step 2).
A release on trial does not move `confirmed`, so a failed trial never locks a device onto that release.

**Confirming.** A device that started the image whose counter equals `trying` confirms it when it has read a status answer from its hub service to a signed request (for a display device, a `200` to its own status request, signed as [`device.md`](device.md) section 7.1 describes, whose body is a valid version 1 status of section 7.3 there; a body of a newer version, a `401` or any other answer of section 7.2 there does not confirm; for a hub, a `200` of [`protocol.md`](protocol.md) section 10 that confirms events or answers a heartbeat).
It then, in this order:

0. writes the mark `confirming <counter>`, with the counter of `trying`, in a write that is whole or absent after a power cut, as the marker of installing step 4;
1. marks the running image good with its platform, so that the platform no longer returns to the previous image, and, once the platform call returns success, rewrites the mark as `marked-good <counter>` in the same way; only a call that returned success lets the device go on to step 2;
2. stores `confirmed` as `trying`, and empties `trying`;
3. empties `lastFailed` when it is set and less than the new `confirmed`;
4. removes the `switchedTo` marker and the `confirming` mark.

A power cut after step 1 and before step 2 leaves an image marked good with `trying` still set; the next start finds the image's counter equal to `trying` and confirms again, which is harmless.
It need not read another status answer for that. A device that finds `marked-good <counter>` with the counter of `trying` goes on from step 2. One that finds `confirming <counter>` with that counter, within the trial time, makes the call of step 1 again (a status answer was read before the mark was written), and goes on only when the call returns success. When the platform answers that it did not mark the image, the device removes the mark, and makes the call again only after another status answer; when no answer comes at all, it makes the call again within the trial time.
The platform reading the running image as good is never enough: some boot paths read a slot that is new on trial as good, so only a call that returned success, in this run or recorded as `marked-good`, confirms.

**Rolling back.** A release that does not confirm within the board's trial time is left: its own watchdog starts the device again, and the platform starts the previous image, as it does when the new image cannot start at all.
A device whose platform would start the same image again (it names the running slot as the next start, for example after a mark-good call that took effect while its answer was lost), or cannot say which slot it would start, rolls back itself at the end of the trial time. It first records the rollback, `rolled-back <counter>`, in a write that is whole or absent after a power cut and that replaces the `confirming` mark: from then on nothing confirms that trial, and a device that cannot make this write does nothing more until it can. It then asks its platform to make the previous slot the good one and the boot target and the running slot bad, and goes on only when every one of those calls returned success and the platform, when it can say, names a slot other than the running one as the next start. Then it stores `lastFailed` as `trying`, empties `trying`, removes the `switchedTo` marker, and starts again. The next start reports `lastResult` `rolled_back` from the record, which is also evidence of the switch for the rule below. The record stays while the device runs the image it names: a device that finds itself running that image again rolls back again. It never starts again before the rollback went through, and it never confirms the trial: a rollback that does not go through is asked for again, and a device whose platform cannot be reached at all stays on the image until the board's own watchdog ends the trial. That watchdog leaves a slot the platform holds as good (it must never restart a confirmed one), so a mark-good that took effect while its answer was lost, followed by a platform that cannot be reached for the rollback, leaves the device on that unconfirmed image until the platform answers again; the image is still never confirmed, and nothing is installed meanwhile (`trying` stays set).
A power cut during the trial, after the boot target was switched, is a failed trial too, and this is accepted: a new release must reach the hub service and mark itself good, and a start that does not is a failure.

A device that starts with `trying` set and runs an image whose counter is not `trying` decides whether the boot target was switched, as follows:

| `artifact.format` | The boot target was switched when |
|---|---|
| `esp-app`, `rauc-bundle` | A `rolled-back` record (rolling back, above) names a counter equal to `trying`; or a `switchedTo` marker (installing, step 4) names a slot other than the running one and a counter equal to `trying`. Neither means the switch did not happen |

The ESP-IDF OTA data is not evidence of a switch: ESP-IDF numbers a new OTA data entry from the active entry only, so an entry left by an aborted earlier trial can carry the same sequence number the new switch writes, and a trial that rolled back can leave an entry identical to that stale one.
The state of a partition is not evidence either. Only the marker, written after the switch and removed before the next `trying` is stored, and the rollback record, written by the device itself for one trial, belong to one attempt.

- When the boot target was switched, the trial failed and the device has rolled back. It stores `lastFailed` as `trying`, empties `trying`, removes the `switchedTo` marker, and reports `lastResult` `rolled_back`.
- Otherwise (a power cut before the boot target changed), it empties `trying`, leaves `lastFailed` as it is, and reports `lastResult` `none`.

A device decides from the evidence of the table above; it never infers a rollback from `trying` alone.
For both formats, a power cut after the switch returns and before the marker is written leaves that failed trial unrecorded, and the release may be tried again. Each such cut costs one more trial; only a cut that lands in that window on every attempt keeps a broken release in trial, and a person with that control of the device's power can reflash it anyway. The rule errs toward retrying, never toward recording a failure that did not happen.
`confirmed` does not change in either case.
The previous image is the one already in the device; it is not downloaded again, and a rollback is not an exception to step 7 of section 4.

**The failed counter.** A release whose counter is less than or equal to `lastFailed` is never tried (`failed_before`), so offers that alternate between releases cannot retry a broken one.
A release with a greater counter is judged as any other, and when it is confirmed it clears `lastFailed` (step 3 of confirming).
A broken release is withdrawn by releasing a fix with a greater counter, never by releasing an older one again, so nothing at or below a failed counter needs installing, and an intermediate release a device needs is always published with a counter above any failed one.

The trial time and the watchdog are the board's.
The values are written so that the software running on the device cannot be made to roll them back by the hub service; how strongly the storage resists a person with administrative access to the device is the board's, and is not promised here.

## 6. Status hint

The hub service tells a device that a release is waiting through one field of the status answer, version 1 ([`device.md`](device.md) section 7.3):

```json
"update":{"counter":13}
```

- It is present only when the hub service assigns this device a release (section 7) whose `counter` is greater than the `confirmed` the device last reported (section 9), and it carries that release's counter. A device that has never reported is taken to have reported `confirmed` 0.
- It is absent otherwise.
- It is an object with exactly one field, `counter`, an integer from 1 to 2^53 - 1 written in digits only.
- The manifest is never in the status answer: the status body is limited to 2048 bytes. The hint counts in those bytes, and the hub service keeps it when it shortens a body.

A device that does not take updates skips the field, as it skips any field it does not know (device.md section 7.3).
A device that takes updates and finds the field malformed skips it in the same way; a malformed hint never makes the body not a status.

A device that sees a hint asks the release endpoint (section 7) at its next free turn ([`device.md`](device.md) section 8.3), when all of these hold:

- `trying` is empty;
- the hint's counter is greater than its `confirmed`;
- `lastFailed` is empty or less than the hint's counter.

It never installs on the hint alone: what it installs is decided by section 4 on the envelope the release endpoint returns.
A device runs one update attempt at a time: an attempt begins with the request to the release endpoint and ends when the device starts the installed image (section 5, installing, step 5) or when it ends in any other way without starting a new image (a `204`, `401` or `404` of section 7, a result of section 4 other than `ok`, a file that failed, an abandoned download, a write, an installer or a boot-target call that failed). A hint seen while an attempt runs starts nothing; when the attempt ends, the device judges the latest hint it has seen by the rules above.
A "not now" answer of section 7 (`429`, `503`, anything else, no answer) does not end the attempt: the attempt stays open and asks the release endpoint again after the waits of section 7, and only those waits apply to it.
After an attempt for a hint that ended without an installation, the device does not ask again for the same counter for 60 minutes; a hint with a different counter is asked about as soon as no attempt is running.
A device keeps these 60-minute waits for at most four counters at once, so that hints alternating among many counters cannot make it ask the release endpoint more than four times an hour: a hint with a fifth different counter, seen while the waits of four other counters are all still running, may be asked about once the oldest of those waits ends, at most 60 minutes later, at the device's next turn from then on.

A hub has no status request: the hub service puts the same field, under the same rules, in the `200` body of its answer to an ingest request ([`protocol.md`](protocol.md) section 10), beside `accepted`, `duplicates` and `lastSeq`.
A hub takes "the next free turn" to mean after the ingest request in progress has been answered.

## 7. Release endpoint

```
GET /api/ops/devices/release
```

No query string and no body (no `Content-Length` other than `0`, no `Transfer-Encoding`).
The request is signed exactly as the status request of [`device.md`](device.md) section 7.1: the four headers of [`protocol.md`](protocol.md) section 5, the principal `device:<id>`, and a signed message whose last line is the SHA-256 of the empty body, `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`.
TLS only, with the server certificate verified; the device follows no redirect.

| Answer | Meaning | The device |
|---|---|---|
| `200`, `Content-Type: application/json`, the envelope of section 3 | The release assigned to this device | Judges it by section 4 |
| `204`, no body | No release is assigned | Nothing to do |
| `401` | As for the status request ([`device.md`](device.md) section 7.2): refused, the service does not say why | Nothing to install; it is not counted towards the two 401s of the status |
| `404` | The service does not offer updates | Nothing to install |
| `429`, `503`, anything else, no answer | Not now | Asks again later: 60 seconds, doubling to 10 minutes, each wait lengthened by up to a quarter at random |

- The body is at most 2048 bytes. A longer body is `malformed` (section 4); a device reads no more than 2049 bytes of it.
- The hub service answers with the one release it assigns this device, and the assignment is its own (section 12). It assigns only a release of the device's family and model, with a counter greater than the device's last reported `confirmed`, a `minSourceCounter` not greater than that `confirmed`, and a counter greater than the device's last reported `lastFailed` when it reported one; among those it may withhold any.
- When the newest release asks for a `minSourceCounter` above the device's `confirmed`, the device is not offered the newest: it is offered the intermediate release that brings it to that counter, a whole image like any other. A device that reports `needs_intermediate` is offered the intermediate release next.

## 8. Artifact endpoint

```
GET /api/ops/devices/artifact/<sha256>
```

`<sha256>` is the manifest's `artifact.sha256`: 64 lowercase hex digits.
The request is signed as in section 7, with this path in the signed message; no query string, no body.
The one header that may be added is `Range`, in exactly the form `bytes=<start>-`, where `<start>` is a decimal integer written in digits only without a leading zero (`0` itself is allowed).
`Range` is not signed: it changes which bytes are sent, and section 4 checks every byte.

The hub service answers only for the `artifact.sha256` of the release currently assigned to the requesting device (section 7).

| Answer | When |
|---|---|
| `200`, the whole file, `Content-Length` equal to its size | No `Range` header, or a `Range` header not of the form above (it is ignored) |
| `206`, the bytes from `<start>` to the end, `Content-Range: bytes <start>-<size - 1>/<size>` | A `Range` of the form above, with `<start>` below the size |
| `416`, `Content-Range: bytes */<size>` | A `Range` of the form above, with `<start>` at or beyond the size |
| `404` | Any other path: a `<sha256>` that is not 64 lowercase hex digits, the file of a release assigned to another device, a file that does not exist. These are not told apart. Also when the service does not offer updates |
| `401` | As in section 7 |
| `429`, `503` | Not now |

- TLS only, with the server certificate verified; no redirect is followed, and a `3xx` answer is a failure.
- When the bytes the device holds already number `artifact.size`, it checks the file (size and SHA-256, section 4) before sending any further request.
- A device continues a broken download, when the file it holds is shorter than `artifact.size`, with `Range` from the first byte it does not have.
- A `206` is checked in this order: a missing or unreadable `Content-Range` is `bad_artifact`; then a total that is not `artifact.size` is `bad_artifact`; then a start other than the one asked for makes the device discard what it has and start again from 0, and a second such answer in a row is `bad_artifact`.
- A `200` answered to a `Range` request makes the device discard what it had and take the `200` as the whole file.
- A `200` without a `Content-Length` equal to `artifact.size`, a `206` whose `Content-Range` is missing, unreadable or names a total other than `artifact.size`, a `416`, and a `200` or `206` that sends more bytes than the size all make the result `bad_artifact` (section 4): the file the hub service holds is not the one the manifest describes.
- After a `401` or a `404` the device abandons the download. That is not a result of section 4; the device asks the release endpoint again at the next hint (section 6).
- A device asks for no other path than the one its accepted manifest names.
- On `429`, `503`, a lost connection or no answer it waits as in section 7 and continues.

## 9. Report endpoint

```
POST /api/ops/devices/software
Content-Type: application/json
```

Signed as in section 7, with this path and the SHA-256 of the exact body bytes in the signed message; no query string.
The body is a JSON object of at most 512 bytes with exactly these seven fields:

| Field | Value |
|---|---|
| `family` | The device's family, as in section 2 |
| `model` | The device's model, as in section 2 |
| `version` | The `version` of the image the device is running, of the form of section 2. A build that is not a release reports `0.0.0` |
| `confirmed` | An integer from 0 to 2^53 - 1 |
| `trying` | An integer from 1 to 2^53 - 1, or `null` when empty |
| `lastFailed` | An integer from 1 to 2^53 - 1, or `null` when empty |
| `lastResult` | One of the codes of section 4, or `installed`, `rolled_back` or `none` |

```json
{"confirmed":12,"family":"gosterge","lastFailed":null,"lastResult":"installed","model":"cores3","trying":null,"version":"1.4.0"}
```

`lastResult` is the latest outcome the device knows since it last started:

| `lastResult` | When |
|---|---|
| a code of section 4 | The device judged an envelope, or a file (`bad_artifact`), and that was the latest outcome |
| `installed` | The device confirmed a release (section 5) |
| `rolled_back` | The device found at start that it had rolled back (section 5) |
| `none` | None of these has happened since the device started |

A device sends a report after the first status answer it reads after starting, and again whenever one of the seven values changes.
For a hub, the first status answer is the first `200` of [`protocol.md`](protocol.md) section 10 that confirms events or answers a heartbeat.
A device has at most one report out at a time, and a report always carries the seven values as they are when it is sent: a report that did not get `204` is not sent again as it was, but built afresh from the current values at a later free turn, waiting as in section 7.

| Answer | Meaning |
|---|---|
| `204`, no body | Recorded |
| `400` | The body breaks this section; the device does not send the same body again |
| `401` | As in section 7 |
| `404` | The service does not offer updates |
| `429`, `503`, anything else | Not now |

The hub service records the report and shows it.
Reports can arrive out of order (a report that timed out may still land after the one built afresh), so the hub service never lowers a device's stored `confirmed` or `lastFailed`: for each it keeps the greater of the stored and the reported value (an empty `lastFailed` is less than any counter), and it takes the other fields from the report it received last.
No legitimate report lowers `confirmed`: it only rises (a hand flash only raises it, section 5). A device does empty `lastFailed`, but only when `confirmed` rises past it; the hub service keeps the stored maximum and reads a stored `lastFailed` at or below the stored `confirmed` as empty, which is the same state.
It is the device's own claim, and the hub service trusts it for nothing but display, the statistics of a staged rollout, and the choice of which of the device's own signed releases to offer and hint (sections 6 and 7).
A device that reports falsely there can only withhold updates from itself: whatever it is offered, it still judges by section 4.

## 10. Models and families

- A **family** is the kind of device: `gosterge`, a display device ([`device.md`](device.md)), or `hub`, a hub ([`protocol.md`](protocol.md)).
- A **model** is a recipe of hardware and image, for example `cores3` (an ESP32-S3 display board, `esp-app`), `rpi-display` (a Raspberry Pi 4 or 5 display, `rauc-bundle`) or `rpi-hub` (a Raspberry Pi hub, `rauc-bundle`). One model may cover several hardware revisions; when their images differ, they are different models. A new model is a new recipe, not a new contract.
- Every model installs exactly one `artifact.format`, for example `esp-app` for `cores3` and `rauc-bundle` for `rpi-display` and `rpi-hub`. A release for a model names that format; one that names the other is `wrong_model` (section 4, step 6), so a file is never handed to an installer of the other format.
- A device knows its family, its model and its model's format from its own image, never from the hub service.
- For a `rauc-bundle`, the bundle's RAUC `compatible` equals the manifest's `model`, and the installer refuses a bundle whose `compatible` is not the device's model. This is a second check under the bundle's own signature, after section 4.
- A device never installs a release of another family (`wrong_family`) or another model (`wrong_model`).

## 11. Keys and rotation

- A device embeds two Ed25519 release public keys: the current one and a backup, held apart from each other by the signer.
- In a production build their key ids are `release-primary` and `release-backup`. In a test build they are `test-release-primary` and `test-release-backup`. The two sets are disjoint: a production build never embeds a test id or a test key, and a test build never embeds a production one, so a release signed with a test key is `unknown_key` on a production device.
- A release signed with either embedded key is accepted the same way; neither key is preferred.
- **Changing a key.** A key change is shipped as an ordinary release, signed with the key that stays, whose image embeds the new pair. The device starts using the new pair only when that release is confirmed (section 5), since the pair is part of the image.
- A release that needs the new pair sets `minSourceCounter` to the counter of the key release, so a device on the old pair installs the key release first (step 9 of section 4) and cannot skip it. The hub service keeps offering the key release while devices on the old pair remain.
- Every release whose counter is above a key release's counter sets `minSourceCounter` at or above that key release's counter, whether or not it needs the new pair: otherwise a release that keeps the old pair could carry a device past the key release without installing it, and a later release signed only with the new pair would then be `unknown_key` there. The one exception is a replacement key release signed with a key the devices still hold (below). A device put on another image by hand (section 5) is an accepted exception too: whatever image it holds embeds its own keys.
- **A key release that failed.** A device that rolls the key release back records its counter as `lastFailed` (section 5) and never tries it again, and every release that needs the new pair asks for a `minSourceCounter` it does not reach. The owner then publishes another key release: a greater counter, signed with a key those devices still hold, and a `minSourceCounter` at or below their `confirmed`, so that they can install it. Ordinary releases keep their minimum, now the counter of this new key release.
- **A lost or stolen key.** The other embedded key signs a key release that leaves the lost key out of the new pair. A device that already installed software signed with the stolen key cannot be helped by a release; it is reinstalled by hand. If both keys are lost, the devices that embed them can no longer be updated.
- Someone who builds the software from source embeds keys of their own. Official releases are not installed on such a device, and the device installs no release signed by anyone but whoever holds the keys it embeds.

## 12. What the hub service may and may not do

The hub service decides which signed release a device is offered and when.
It holds no release key.
If it is taken over, its powers are these.

It **may**:

- withhold every release from a device, so that the device stays on its software;
- withhold the report of a device that stays on old software, since the report reaches only the hub service;
- choose, among the releases the signer has signed for a device's family and model, any one with a counter greater than the device's `confirmed`;
- refuse or delay a download.

It **may not**:

- make a device install software whose manifest no embedded key signed: the device refuses it (section 4, steps 3 and 4);
- make a device install a file other than the one the signed manifest describes: the device refuses it (`bad_artifact`);
- make a device go back to an older release, or to one it has already confirmed: the counters forbid it (section 4, step 7);
- make a device try again a release that it rolled back (section 4, step 8);
- call a release a security fix, or change any field of a manifest, without breaking its signature;
- make a device of one family or model install a release of another.

A device learns that a release exists only from its hub service, so this contract has no defence against being kept on old software.
That limit is accepted.
To keep it visible from outside, a device shows the version it runs (on its screen, or in a hub's status command), and every release is published in the open repository with its manifest, signature and file digest: comparing the two shows the gap.
