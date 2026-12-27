# Display device

What a SpaceGoat display device (a desk display that shows a company's status) says to the hub service to be paired, and how it behaves while it has no network.
The request signature and the key format are those of [`protocol.md`](protocol.md), sections 3 and 5; this document adds what is particular to a display device.

A display device is not an evidence source.
It reads; it reports nothing about the network it sits on.

Section 7 is what a paired device reads and how it shows it.
Section 10 is how the status, the views of the hub service and the cards become views, and how the views take turns on the screen.

## 1. Identity

- The device makes its own Ed25519 key on first start, from 32 bytes of its hardware random generator, and never shows, sends or logs the private part.
- Public key text: `ed25519:` and the 32 public key bytes in base64url without padding (51 characters).
- Key id: `device-key-1`. It is a label. The service stores it and decides nothing by it: the public key identifies the device.
- **Fingerprint:** the first 16 hexadecimal digits (64 bits) of SHA-256 over the 32 public key bytes, upper case, in groups of four: `5647 5AA7 5463 474C`.
  It is never shortened on any screen.
  It is how the person pairing the device knows the key the service holds is the key of the device in front of them.

A device may only be paired with a key that is not of small order; the service refuses the others.
A key made from random bytes by a correct Ed25519 implementation is never one of them.

## 2. Pairing code

- 8 characters from `ACDEFGHJKLMNPQRTUVWXY34679` (26 characters; no I/1, O/0, S/5, B/8, Z/2).
- The device makes it from its random generator without bias: bytes 234 to 255 are discarded, the rest select `byte mod 26`.
- The device shows the code and the fingerprint together. A person types the code into the service's panel, compares the fingerprint the panel then shows with the one on the device, and confirms.
- The device keeps its code until it is paired. It makes a new one only when the service answers `new_code_required`, or when the device is reset.

The code alone grants nothing.
Anyone who sees the screen can read it, which is why the confirmation is bound to the fingerprint.

## 3. Enrollment request

```
POST /api/ops/devices/enroll
Content-Type: application/json
X-VT-Principal: device-enroll
X-VT-Key-Id:    device-key-1
X-VT-Timestamp: <unix seconds, ten digits>
X-VT-Signature: <protocol.md section 5, signed with the device key>

{"code":"ACDEFGHJ","publicKey":"ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"}
```

- The body is at most 1024 bytes and has exactly these two fields. No query string.
- The signature is checked with the key in the body: it proves only that the sender holds that key.
- The timestamp must be within 300 seconds of the service's clock. A device does not send a request before its clock is set.
- The device repeats the request while it waits, every 10 seconds: the same code and the same body, but each time with the current timestamp and a new signature. A pending request lives for 15 minutes, longer than one timestamp is believed, so a request sent again byte for byte would soon be refused.
- A device talks to one origin, over TLS with the server certificate verified, and never follows a redirect.

| Answer | Meaning | What the device does |
|---|---|---|
| `202 {"status":"pending","expiresAt":"<UTC time>"}` | The request is held until that time | Shows the code and the fingerprint; asks again in 10 seconds with the same code |
| `200 {"status":"enrolled","deviceId":"<uuid>"}` | The key is paired | Stores the id, forgets the code |
| `409 {"error":"new_code_required"}` | Another request holds this code | Makes a new code. The first is tried at once; further ones wait as for 503 |
| `401`, whatever its body | Not accepted. The service does not say why | Sets its clock again and tries once; after a second 401 in a row it says it is refused and asks again every 5 minutes. The body is not read, so its length does not matter (as for the status and views answers, 7.2 and 7.7) |
| `403 {"error":"not_admitted"}` | No member of a company has registered this key's fingerprint in the panel yet. The request opens nothing and holds no code; it is not a refusal of the key, which is taken once the fingerprint is registered | Keeps showing the code and the fingerprint (the member reads the fingerprint from the screen to register it) and asks again, as for 503 |
| `404` | The service does not offer pairing | Waits and asks again, as for 503 |
| `429`, `503` | Busy | Waits and asks again: 10 seconds, doubling to 5 minutes, with a random addition of at most a quarter |
| anything else, or a body over 512 bytes with any other status | Unexpected | As for 503 |

A pending request expires after 15 minutes.
The device does not change its code then: its next request starts the request again under the same code.

A 401 is the same for a wrong clock, a malformed request, a key the service will not pair again (one reported lost or stolen, as a display device or as a worker) and a key that is active as a worker ([`worker.md`](worker.md), section 2).
A device cannot tell these apart and must not guess on its screen.

Vectors: [`vectors/device-signing.json`](vectors/device-signing.json) holds the signed message and the signature of this request (`machineDeviceEnroll`), of the status request of a paired device (`machineDeviceStatus`), of its views request in Turkish (`machineDeviceViews`, section 7.7) and of a request with a query string that only exercises the principal grammar (`machineDevice`; the status endpoint refuses a query string), made with the published test key of `signing.json`.
Its fingerprint is `5647 5AA7 5463 474C`.

## 4. The clock

The device sets its clock by SNTP before its first request.
The server is a build setting; the time service is the only address a device contacts besides its hub service.
A device whose time service does not answer waits longer between tries, as it does for a busy hub service.

## 5. Setup network

A display device has no keyboard.
To receive the name and password of the network it should join, it opens a network of its own.
This is the one case in which a SpaceGoat device accepts a connection, and it is bounded as follows:

- It opens only when the device has no saved network, cannot find a saved network when it starts, or a person holds the screen for 5 seconds. It cannot be opened remotely.
- WPA2-PSK. The password is made by the device's random generator, anew each time the network opens, kept nowhere, and shown only on its screen, as text and as a QR code.
- While it is open the device is joined to no other network: it sends nothing to the hub service and shows no status.
- It serves one page with one form to fill in (network name, password, language; the button of the search below sends a token and nothing else), only on the setup network's own address.
- The form carries a token made for that session; a submission without it is refused. The body is at most 1024 bytes.
- The network password is written to no log.
- A board may look for the networks nearby again while its setup network is open, when a person presses "Refresh networks" on the form. The press carries the form's token as a submission does, the setup network stays up, the device joins nothing for it, and once a network was submitted no search is made. The ESP32 boards do this; the Linux board lists what it saw before it opened.
- It closes after 15 minutes, or when the submitted network has been joined. If the network cannot be joined, nothing is saved and the setup network opens again.
- Names resolve to the device's own address inside the setup network only, so that a phone opens the form by itself.

On a board whose language is set elsewhere the form has no language field.

A device may keep more than one network, so that it can be carried: joining a new one does not remove the others, and it joins whichever it finds, the last used first (on the ESP32 boards, a network found by looking counts as used after it has held for 60 seconds).
The number is bounded; the ESP32 boards keep five, and the one used longest ago makes room.
The setup network does not open while the device looks for them, except as above.

**On a device that also has a cable.** A Linux display device may be plugged into a wired network. The rules are the same, read for that case:

- It opens by itself only when the device is on no network at all: no cable, and either no saved wireless network or a saved one that did not come up within five minutes of starting. With a cable it opens only when a person at the device asks.
- While it is open the device sends nothing to the hub service and shows no status, although the cable could carry it.
- What joins the setup network reaches the form, name resolution and address assignment on the device, and nothing else: not the wired network behind the device, not the internet, not any other port of the device.
- The program that decides when the network opens and serves the form is not the one that holds the device key, and is not root. The access point itself may be opened by a small root unit that this program starts and stops, takes the network's name and password from it and nothing else, and ends when it does. It opens the network only while the program that draws the screen is connected to it and has asked for it: a setup network whose password no screen shows is not open.
- A program on the device itself is not served the form: it is for what joined the setup network.
- The network that was joined is named on the screen, and it becomes the saved network only after it was joined; a network that could not be joined takes nothing with it.
- If the rules that fence the setup network cannot be put in place, it is not opened.

## 6. Reset

A person at the device can erase its key, its code and every saved network; it then starts as a new device with a new key.
A device that was revoked or changes hands is cleared this way.

## 7. Status

A paired device reads its company's status headline and shows it; it may also read views of the company's services (7.7).
It reads only: no request has a body and nothing in one names a company.
The company is the one the device was paired with.

### 7.1 Request

`GET /api/ops/devices/status`, with no query string and no body (no `Content-Length` other than `0`, no `Transfer-Encoding`).
The four signature headers of section 3, with the principal `device:<id>`, where `<id>` is the `deviceId` of the `enrolled` answer.
The signed message ends in the SHA-256 of the empty body: `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`.
The device does not follow a redirect and does not relax certificate verification.

### 7.2 Answers

| Answer | Meaning | The device |
|---|---|---|
| `200` and a version 1 body (7.3) | The status | Shows it; asks again after `nextPollSeconds`, kept between 5 and 30 seconds (half of the 60 seconds a status is shown for, 7.5) |
| `200` and a well-formed body whose `v` it does not know (nested no deeper than a version 1 body may be) | A newer contract | Shows no status and says that its software needs an update; asks again every 5 minutes |
| `200` and anything else | Not a status | As for 503; nothing of the body is used |
| `401 {"error":"unauthorized"}` | Refused; the service does not say why | Sets its clock again and asks once more. A second 401 with no answer read in between (a 503 or a lost connection in between does not count as one): it erases what it knew of the company, shows "refused" and asks again every 5 minutes |
| `429` | Too many requests | Waits for `Retry-After` when it is a number of seconds above 0, however long (at least 5, at most 300), otherwise as for 503 |
| `503`, `404`, anything else | Not now | Backs off: 10 seconds, doubling to 5 minutes |
| no answer, or a certificate that does not verify | | Backs off the same way and says which of the two it was |

Every back-off and every fixed wait above (5 minutes, `Retry-After`) is lengthened by up to a quarter, at random; the pace of a status that was read is not.
An answer that was read (a `200` with a body of a known shape or a known-to-be-newer version) forgives the back-off and the 401 count.
These are answers to the status request only: an answer to the views request (7.7) changes neither, nor the pace of the status.
A refused device, and one that met a newer version, keeps its screen and its 5-minute pace through answers that say nothing new (a 503, a 429, a lost connection); only an answer that is read changes it.
A 401 is the same for a revoked device, a wrong clock and a malformed request; the device does not guess.
Pairing again never starts by itself: on the "refused" screen a person asks for it, the device keeps its key, forgets its device id and asks to be paired under a new code (section 3).

### 7.3 Body, version 1

At most 2048 bytes, UTF-8, sent without white space:

```json
{"v":1,"company":{"name":"Example Ltd"},"headline":{"level":"critical","label":"unreachable","count":1,"revision":"3f9a0c51d2e47b86","items":[{"kind":"vps","name":"web-1","since":"2026-12-01T09:12:00.000Z"}]},"monitored":{"total":7,"reachable":6,"notLive":0},"fresh":true,"showNames":true,"generatedAt":"2026-12-01T09:15:30.123Z","nextPollSeconds":15}
```

| Field | Value |
|---|---|
| `v` | `1` |
| `company.name` | 1 to 64 code points, one line |
| `headline.level` and `headline.label` | One of the pairs below |
| `headline.count` | A non-negative integer; its meaning follows the label |
| `headline.revision` | 16 lower-case hex digits: equal revisions are equal screens. Compared for equality only |
| `headline.items` | At most 5, filled only when the level is `critical`: `kind`, `name` (1 to 48 code points, or `null`), `since` |
| `monitored` | `total`, `reachable`, `notLive`: non-negative integers |
| `fresh` | Whether the monitoring data is current. Never `false` with the level `calm` |
| `showNames` | The device's "show service names" setting; `false` means every item name is `null`, and a device keeps no name then even if one is sent |
| `generatedAt`, `items[].since` | Exactly `YYYY-MM-DDTHH:MM:SS.fffZ` |
| `nextPollSeconds` | A non-negative integer |

| `level` | `label` | `count` |
|---|---|---|
| `calm` | `all_calm` | Services that are reachable |
| `decision_pending` | `decisions_pending` | Decisions waiting for a person |
| `critical` | `unreachable` | Services with an open outage; may be more than the items listed |
| `unknown` | `no_monitoring` | 0 |
| `unknown` | `monitoring_paused` | Services whose monitoring is not live |
| `unknown` | `monitoring_stale` | 0 |

How a device reads it:

- Every field above must be present once and of its type; a level, a label or a pair outside the table, or a calm headline over data that is not fresh, makes the body not a status.
- A field it does not know is skipped, whatever it holds, as long as it is well-formed JSON. Seven levels of nesting are always accepted and nine are always refused, wherever the field sits; the rules for names and numbers below are for the fields of this table. The required fields, levels and labels of a version change only with a new `v`; an optional field may be added within it, and a device that does not know it skips it (the update hint of [`update.md`](update.md) section 6, the settings of 7.8).
- An item `kind` it does not know is drawn as a service: that list may grow within a version. The kinds of this version are `vps`, `server`, `domain` and `contract_item`.
- A critical headline has a `count` of at least 1 and at least the number of items listed.
- A critical headline with no items, and names that are all `null` although `showNames` is `true`, are valid: the service shortens a body that would not fit.
- In names only the escapes `\"` and `\\` occur. Any other escape in a name, a byte below 0x20 anywhere in a string, or a body that is not UTF-8 makes the body not a status. Other characters that draw nothing or move the line (DEL, U+0085, U+2028, direction marks) are the service's to strip; a device has no glyph for them and shows `?`.
- Numbers are plain decimal integers that fit in 32 bits.

### 7.4 Confirming the company

The enrollment answer names no company, so the first status answer is where a device learns which company it was paired with.
Until a person has confirmed that name on the device, the device shows the name, its fingerprint and two choices, and nothing else of any answer: no level, no count, no item, no colour, no sound.
It keeps asking at the service's pace meanwhile, and shows the name of the latest answer.

- "Correct": the device stores the confirmation together with the device id it was given for, and asks for the status again before it shows anything.
- "Not my company": the device goes to its reset (section 6).

A new pairing is a new device id, and is asked about again.
A service cannot enforce this step; it is a duty of the device software, and the reason a device that skips it must not be handed to anyone.

### 7.5 What is shown, and for how long

- What a device shows is the last status it read, for at most 60 seconds after reading it. After that it shows "the hub cannot be read" and why, never the old status and never something that looks like calm. The 60 seconds are counted on a clock that only runs forward.
- The status is kept in memory only. After a restart the device shows nothing of the company until it has read a status again.
- A refused device (two 401s) and a device that met a newer version keep nothing of the company in memory: no status, and no hub views (7.7).
- When the level is critical the items are shown in turn, each with its kind, its name if it has one, and for how long (from `since` to the device's clock). When `count` is larger than the items listed, the device says how many more there are.
- A name is shown as sent. A character the device has no glyph for is shown as `?`; the name is not dropped. On the confirmation screen the company's name is whole, or visibly marked as cut when it is too long even for the small letters; on the status screen a name too long for its line is cut and ends in `...`.
- A device whose loop can be held up by a slow request still takes the status off its screen when the 60 seconds are over.

### 7.6 Sounds

- One sound when the level becomes critical, and again when `count` grows while it is critical.
- One sound when a critical level gives way to `calm` or `decision_pending`. A change to `unknown` is not a recovery and makes no sound.
- While the level stays critical, a short reminder every 10 minutes; after a time the hub could not be read, the 10 minutes start over. A touch on the screen silences the reminders until the level stops being critical. Nothing is sent to the service.
- No sound for a pending decision, for unknown, for a hub that cannot be read, for a refusal, or before the company is confirmed.
- No sound at all while the settings of 7.8 say so (`sound` `off`, or `quiet`).

### 7.7 Views from the hub service

A device that shows a confirmed company's status may also read views from the hub service: at most three views of the company's services, made by the service and shown among the device's other views (section 10).
They are called hub views.
A device need not read them: one that does not is a conforming device and shows the status as before.
The small body (section 10.4) does not read them in this version.

**Request.** `GET /api/ops/devices/views/<lang>`, where `<lang>` is the device's language, `tr` or `en`.
It is signed exactly like the status request (7.1): the same four headers, the same principal, the same five-line message, whose third line names this path with the language in it, and whose last line is the SHA-256 of the empty body.
No query string and no body (no `Content-Length` other than `0`, no `Transfer-Encoding`).
The device does not follow a redirect and does not relax certificate verification.

**Body, version 1.** At most 4096 bytes, UTF-8, sent without white space.
This is what a device whose "show service names" setting is on may receive:

```json
{"v":1,"generatedAt":"2026-12-01T09:15:30.123Z","revision":"3f9a0c51d2e47b86","nextPollSeconds":60,"views":[{"id":"hub-servers","eyebrow":"Servers","line":"*6 of 7* servers reachable","more":"web-1 has not answered since 09:12.","figures":[{"value":"6","label":"reachable"},{"value":"7","label":"watched"}],"shape":{"kind":"ring","fill":86},"tone":"attention"}]}
```

| Field | Value |
|---|---|
| `v` | `1` |
| `generatedAt` | Exactly `YYYY-MM-DDTHH:MM:SS.fffZ`. Its form is checked; the device makes no other use of it |
| `revision` | 16 lower-case hex digits: equal revisions are equal views. Compared for equality only: a device that already holds the views of this revision may keep them as they are |
| `nextPollSeconds` | A non-negative integer. The device keeps it between 30 and 300 |
| `views` | An array of 0 to 3 views, in the order they are to be shown |

A view carries the parts of section 10.1:

| Field | Value |
|---|---|
| `id` | `hub-` and then 1 to 20 characters of `a-z`, `0-9` and `-` (the id grammar of 10.1, at most 24 characters in all). That prefix is the hub service's: no card and no rotation line can use it (9.1, 10.5) |
| `eyebrow` | 1 to 32 code points |
| `line` | 1 to 48 code points, the emphasis marks not counted, with the emphasis rules of 10.1 |
| `more` | 0 to 96 code points; may be left out |
| `figures` | An array of 0 to 3 objects, each with `value` (1 to 8 code points) and `label` (1 to 12 code points); may be left out |
| `shape` | An object of 10.2, of any kind but `sphere`. A `constellation` node carries a `tone` |
| `tone` | `calm`, `attention` or `critical` |

A hub view's source is `service`; the body does not say so, and nothing in it changes that.

**Names.** The views body carries no `showNames`.
When the device's "show service names" setting is off, the hub service leaves service names out of the views it sends, in every text and every shape.
The device shows a view as it is sent: it judges no name in a view.
It knows one thing about names: whether a status allowed them while the views it holds were taken or since.
Views held while a status said `showNames` is `true` (when they were taken or at any read after) are dropped at once when a status answer says it is `false`, so that turning names off does not wait for the next views answer or the hold time.
Views taken while it said `false`, with no status since saying `true`, stay.
This drop does not end the conditions for reading views: no wait changes, and the next request is made at the pace or back-off then running.
A setting turned on and off again between two status reads is not seen: views taken in that time go with the next views answer or their hold time.

**How a device reads it.** What a device finds decides whether it takes the whole body, a view, or neither:

| What is found | Where | What the device does |
|---|---|---|
| More than 4096 bytes; not UTF-8; not well-formed JSON; a byte below 0x20 inside a string; nesting deeper than the rule below allows; not an object | The body | Refuses the body whole |
| `v` missing or present twice | The top level | Refuses the body whole |
| `v` whose value is anything other than the number 1 written as an integer (`2`, `"2"`, `1.0`) | The top level | Reads a newer contract, as long as the body is otherwise well-formed and nested no deeper than a version 1 body may be |
| `generatedAt`, `revision`, `nextPollSeconds` or `views` missing, present twice, or not of the form of the first table; more than three elements in `views`; two elements of `views` that are objects whose `id` values are the same text once decoded | The top level of a version 1 body | Refuses the body whole |
| An element that is not an object; a part of the second table missing, present twice or out of its bounds; a `shape` not of 10.2, or a `sphere`; an `id` without the prefix, or with nothing after it; a `constellation` node without a `tone` or with one outside the three; a text with an escape other than `\"` and `\\`; a number not of the rule below | An element of `views` | Leaves that view out and keeps the others, in their order |
| A field the device does not know, whatever it holds | Anywhere: the top level, a view, its `shape`, a node, a body, a step, a figure | Skips the field |

- The checks on the top level, the count of views and the duplicate ids are made on the elements as sent, before any view is left out.
- `more` and `figures` cannot be `null`; left out and empty are the same.
- Unlike a card's, the fields of a hub view are not exact (9.1, 10.2): a field the device does not know is skipped, and a view carries no `source` that the device reads (a `source` field is one it does not know). The fields of a version change only with a new `v`.
- Seven levels of nesting are always accepted and nine are always refused, wherever the field sits, as for the status body (7.3). A version 1 body is six deep at a `constellation` node.
- A field's name is read as written; a name written with an escape is not one the device knows.
- Numbers of the fields of the two tables and of 10.2, `v` apart, follow the status body's rule (7.3): plain decimal integers that fit in 32 bits, written in digits only, with no sign, no fraction and no exponent (`60.0` and `6e1` are not 60). A number written otherwise at the top level refuses the body whole; in a view it leaves the view out.
- The rules for texts and numbers are for the fields of the two tables and of 10.2. A field the device does not know may hold any well-formed JSON (a fraction, any escape); only the rules of the first row (UTF-8, no byte below 0x20 in a string, the nesting) reach it.

**Answers.**

| Answer | Meaning | The device |
|---|---|---|
| `200` and a version 1 body | The views | Replaces all hub views it holds with these, leaving out those the table above leaves out; asks again after `nextPollSeconds` |
| `200` and a body refused whole | Not views | As "not now" below: takes nothing of the body |
| `200` and a newer contract | A `v` it does not know | Drops the hub views it holds and keeps showing the status. It does not show "update needed": that screen belongs to the status answer (7.2) only. Asks again after 5 minutes |
| `401` | Refused; the service does not say why | Drops the hub views it holds, and asks again as after "not now". It is not counted towards the two 401s that make a device refused: only the status answer (7.2) judges that |
| `404`, `429`, `503`, anything else (a redirect included), no answer within 5 seconds, a lost connection, a certificate that does not verify | Not now | Keeps the views it holds (their hold time below still runs). Backs off: 60 seconds, doubling to 10 minutes. `Retry-After` is not read |

- An answer that was read (a `200` with a version 1 body that is not refused whole, or a newer contract) forgives the back-off of the views.
- Every back-off and the 5 minutes are lengthened by up to a quarter, at random; the pace that `nextPollSeconds` gives is not.
- Held hub views are dropped when twice the pace the device keeps (`nextPollSeconds` after clamping) plus 30 seconds have passed since the last version 1 answer that was taken, whether or not a request has been made or has failed since: 150 seconds at a pace of 60, 630 at the largest pace of 300. A slower pace therefore never blanks the views between two good answers.
- Dropping them this way does not end the conditions for reading views: an answer that arrives after it is taken as any other.
- The back-off of the views is their own. No answer to the views request changes the pace of the status, its back-off or its 401 count, and no answer to the status forgives the back-off of the views.

**When views are read.** Views are read only while the device shows the status screen (8.2), with the status or a view on it: not on any other screen, the setup network, the reset question and "stopped" included.
The status it shows must be of a confirmed company (7.4) and still fresh (7.5); its level does not matter.
These are the conditions for reading views.

**One thing at a time.** The views request is one of the things the worker of 8.3 does one at a time, and the last in line:

- It is started only when the next status read is at least 6 seconds away and nothing else is waiting: no other request and no stored write of that worker is due. A status read always goes first; a views request that is due waits for the first moment both are true. A device whose status pace leaves no such moment reads no views.
- Once started it is not cut short for a status read: a status read that falls due meanwhile waits for it.
- Its limit of 5 seconds is for the whole exchange: connecting, the secure channel and the answer together. A status read is therefore held up by at most 5 seconds, and the 6 seconds make even that rare.

**When the conditions end.** The hub views are dropped at once when the status is no longer fresh (its 60 seconds, 7.5), when the device is refused (7.2), when it meets a newer status version, when the company's confirmation is erased (a reset, "pair again", a new device id), and when the device's language changes.
They are kept in memory only: nothing of them is kept across a restart.

- A views request that is out when one of these happens, or when the conditions for reading views end in any other way, is discarded whole, whatever its answer, and whether or not the device held any views: nothing is taken from it, it is not an answer that was read, it forgives nothing and adds no step to the back-off.
- While the status screen is covered by something else on the device (its setup network, a menu, the reset question), no request is made and an answer to one already out is discarded whole, as above, but the hub views already held are kept, and their hold time keeps running.
- Dropping the views does not forgive the back-off, and no wait is shortened by the conditions ending: the pace after a taken answer, a back-off and the 5 minutes after a newer contract keep running while the conditions are gone and after they return. When the conditions hold again, the first request is made at once if none of these is running, and otherwise when it ends.
- A change of the device's language is the one exception, and only for the pace: that pace was for the answer in the old language, so the first request in the new one is made at once unless a back-off or the 5 minutes are running.

**How they are shown.** A hub view is a live view of section 10 while the device holds it; where it stands among the views is section 10.5.
It is drawn in the colour of its tone (10.3).
Its tone is the view's own: it makes no sound and no flash, and does not change the company's level, the dot of 10.3 or the face of 10.4.

Vectors: [`vectors/hub-views.json`](vectors/hub-views.json) holds bodies that are taken, with the pace and the hub views a device then holds, bodies that are refused whole, and single views that are left out.

### 7.8 Settings from the hub service

A person may set three things for one device in the hub service: how loud it is, a daily quiet time, and how long a calm screen stays lit.
They reach the device in one field of the status answer, version 1 (7.3):

```json
"settings":{"sound":"low","quiet":true,"screenOff":600}
```

| Field | Value |
|---|---|
| `sound` | `off`, `low`, `normal` or `high`. `normal` is the board's sound without the field; each board maps the others to its own speaker |
| `quiet` | `true` or `false`. `true` while the device's quiet time is on: the hub service converts the moment it makes the answer, and the moment 60 seconds later, each to the device's local time, and gives `true` when either falls in the daily range, its start included and its end not (a range whose start is after its end crosses midnight). It therefore turns `true` up to a minute before the quiet time begins. A time zone the hub service cannot read gives `false`, and the answer is still made. The device knows no time zone and no range |
| `screenOff` | Seconds a calm screen stays lit outside the quiet time: `300`, `600`, `1800`, or `0` for never (8.5). An integer by the rule of 7.3 |

**The field.**

- It is present only when at least one value differs from its default, and then it holds all three. The defaults are `normal`, `false` and `0`: an answer without the field means exactly these.
- A calm screen therefore does not darken by itself: only the quiet time, or a period a person chose, darkens it (8.5).
- It is an object holding each of these three fields once, with these values. A `settings` that is well-formed JSON within the rules of 7.3 but not of this shape (a field missing, repeated or extra, a value of another type or outside the table, `settings` itself repeated) is skipped whole and the defaults hold; the body is still a status. A body that breaks a rule of 7.3 is not a status, wherever it breaks it.
- It counts in the 2048 bytes and the hub service keeps it when it shortens a body.
- It is not part of `headline.revision`: equal revisions with different settings are the same screen.
- It is an optional field of version 1 (7.3). A device that does not know it skips it and behaves as before.

**When it holds.**

- Only a version 1 status that is read (7.3) carries settings; nothing is taken from a body that is not a status or is of another version.
- The settings of an answer apply before anything else that answer leads to: the sounds of 7.6 and the screen of 8.5 for that answer are decided under them. Sound is on exactly when `quiet` is `false` and `sound` is not `off`. An answer that turns critical while sound is off makes no sound; one that turns critical and turns sound on makes the sound of 7.6.
- They are kept in memory only, with the status (7.5), and go when it goes: when the status is older than its 60 seconds, after a restart, a refusal, a newer version, "pair again" or a reset. Without them the defaults hold.
- Before the company is confirmed, the device ignores `settings` and follows 7.4.

**What the values do.**

- While `quiet` is `true`, or `sound` is `off`, the device makes no sound at all: none of 7.6 and none of 8.4. A sound held back is not made later. Only the sound is held back: the critical frame, its flash (8.4), what is drawn and what an input means on a lit screen are the same as without the field.
- `low` and `high` change the loudness of every sound the device makes.
- The 10 minutes of the critical reminder keep running while no sound is made. When sound comes back on while the level is still critical, the reminders are not silenced by a touch (7.6) and the hub was read throughout, the first sound is the next reminder, at most 10 minutes later. A `count` that grows while sound is on sounds at once, as in 7.6, even before that reminder.
- `quiet` and `screenOff` darken the screen only on a board that can turn its screen's light off (8.5). A board that cannot ignores them for the screen; `sound` and the sound meaning of `quiet` still hold on it.

## 8. Screen flow

Which screen stands for which state, and what an input means on it, is the same on every board.
The core decides it (`sg_flow`); a board draws the screen it is given and does the one job it is handed.

### 8.1 Inputs

A board has at most four inputs, however it reads them (a touch panel, a keyboard, a single button):

| Input | Meaning |
|---|---|
| primary | The safe choice of the screen, and where the focus starts. It never erases anything |
| secondary | The other choice, when the screen has one |
| tap | A touch or press on no button |
| hold | Five seconds, on any screen but "stopped". On a board without a setup network it asks "reset this device?"; a board with one opens the setup screen instead (section 5), or a menu of its own in which the setup network and the reset question are items |

There is no fifth input for views.
While views turn, and under a critical level when there are views (section 10.5), primary on the status screen is "next view" and secondary is "previous view"; on a touch board a horizontal swipe is delivered as one of these two (right to left as primary, left to right as secondary).
A swipe goes at least 60 pixels across, and more across than up or down.
On the DFR1221 a flick is a swipe too: lifted within 250 ms, at least 15 pixels across (8 when lifted in less than 100 ms) and at least twice as far across as up or down (its touch is read about every 22 ms, so only a part of a fast finger's way is seen; plain taps on it were measured to drift at most 3 within 150 ms).
A board with no input does not change views by hand.
None of this sends anything to the hub service.

An input belongs to the screen the board last drew.
If the state changed before the input arrived (the name on the screen changed, a refusal came in), the input does nothing.
An input on a screen of the board's own (a setup screen, its note, a menu) that leaves the glass in the turn the input is taken, by its time running out or its session ending, does nothing on the screen that comes back: that screen was not on the glass.

A button that commits something takes no press that began within 700 ms (`SG_FLOW_COMMIT_GUARD_MS`) of its screen being new on the glass.
A screen is new when another screen was up before, when the name on the company question changed, when the items of a menu page changed (what an item does, or what it does it to: the network's state, a sender), and when it comes back after something of the board's own stood in front of it (a setup screen, a menu) or after the glass was dark, the machine's suspend included.
On the glass means presented: the 700 ms count from the moment the new frame reached the display, not from the turn that drew it, and from the moment a screen is new until then a committing button takes no press at all, the step the board makes before it draws included (`sg_flow_presented`).
Each board says when that moment is: Linux when the frame on the glass is the first frame drawn for the new screen or a later one (`sg_backend_drm_presented`; SDL and the headless runner after `lv_refr_now`), the DFR1221 after the panel has taken every buffer of the frame (`sg_panel_wait_sent`), the CoreS3 after its drawing calls return, which write to the panel directly.
On Linux every finished frame has a serial, and the frame on the glass is known by its serial: the frame a page flip was asked for, once the kernel says that flip came, whichever wait sees it (a flip later than the 100 ms wait is seen on the next turn: until the screen is presented, every turn reads a flip that is out, also once frames are copied); a frame copied onto, or drawn on, the buffer on the glass, only when no flip is out that could still put the other buffer there after it.
A flip of an older frame that comes late does not present a newer screen; a frame that comes after a blank presents nothing.
A frame not known to have reached the display is not presented: its committing buttons stay refused, and the board waits (Linux: a flip out that shows it) or draws again (Linux: nothing out shows it; the DFR1221: the panel did not take every buffer in 100 ms) on a later turn, and counts from the turn that sees it presented.
On Linux a flip out for a second whose event the kernel has still not sent is given up on: the frame it was to show is not presented, frames are copied from then on, and the next copy presents the screen. Until that flip's event is read, a frame drawn on the buffer on the glass is copied whole onto the other buffer as well before it counts, so that it is on the glass whichever buffer the late flip leaves there. The kernel's events are read, and a flip out for a second is given up on and its frame drawn again, on every turn, also while no screen waits to be presented: should that flip come after all, even on a screen that stands still, the screen is new again (its committing buttons are refused and its guard starts again from the frame drawn next, as after a blank) and is drawn again.
What counts is when the press began (a key went down, a finger came down), not when it was lifted.
A moved focus is presented like a new screen (Linux): until the frame that shows it is on the glass, Enter (or the one button's long press) chooses nothing, and neither does one that began before that frame was on the glass (a key held, or queued, from when the glass showed the focus elsewhere; the times are whole milliseconds, so one that began in the millisecond the frame was presented counts as before it), so it never chooses a button the glass showed unfocused; pressed again once it is shown, it is taken. A touch on a button is not held back by it.
A press that began before the screen it ends on was new on the glass began on another screen: it answers nothing on this one, not even a tap that commits nothing (the flow, from the same beginning).
On the status screen a critical alert that is new, or has a larger `count`, is a new screen from the moment it is read: no press answers it until its frame is on the glass. A reset question that stays open is not a new screen, so its "cancel" is taken as ever, and while an "erase" waits, "cancel" is always taken.
A board that cannot tell takes the moment the input reached it, which is never earlier: the SDL window and the headless runner always, the CoreS3 for a press whose beginning it missed while a request held its loop.
A press whose beginning cannot be placed on the board's clock is not taken: on Linux a press begun before a suspend (the input's clock stands still while the machine sleeps, the loop's does not).
Linux sees a suspend only when it is longer than 20 ms (`SG_PRESS_SLEEP_SLACK_MS`): a shorter one is not seen, and may move the beginning of a press by up to that much.
A press the touch controller did not answer for, even once, does nothing (the DFR1221).
A reading that fails while a finger is down ends that press with no input of any kind: no tap, no swipe, no hold, nothing that commits and nothing that silences an alert's reminders, since the finger may still be on the glass and the screen may have changed under it.
Until a reading finds the glass free, a finger read again is taken as that same finger and does nothing either, its hold included; a reading that finds no finger always ends this, and the controller, kept awake while the screen is lit (8.5), reports one at its next answer after the lift.
No time decides any of it: one unanswered reading is enough, and a fault of any length is treated alike.
A finger already on the glass when the controller is opened (at start, or when a start that failed is tried again) was never seen to come down: it is taken the same way, and nothing is taken until a reading finds the glass free.
The flow still has one rule for a touch that is `input_unconfirmed` (it may answer a button that commits nothing, never one that commits); the DFR1221 no longer gives one.
A second tap meant for the screen that went, at the same spot, so commits nothing; a press after a look works as always.
A button that commits nothing is not held back, on every board: the CoreS3 matches the press to its button first and holds back only a button that commits (`boards/m5stack-cores3/main/touch_pick.h`).

| Button | Commits | Held back |
|---|---|---|
| "Yes, erase" (reset question, secondary) | Erases the device | Yes |
| "Correct" (company question, secondary) | Stores the confirmation | Yes |
| "Pair again" (refused, primary) | Erases the pairing | Yes |
| A board's own menu item that changes something (Linux: the card network on or off, a new sender, removing a sender) | Changes the board's setup | Yes |
| "Cancel" (reset question, primary), "Not my company?" (company question, primary: asks the reset question) | Nothing | No |
| A tap on the status view (silences reminders), a hold | Nothing that stays | No |
| A setup screen's "Reset" (asks the reset question), "Cancel", "Close"; a menu's way back and close, and the items that open a page, the setup network or the reset question | Nothing | No |

### 8.2 Screens

| Screen | When | Primary | Secondary | Tap |
|---|---|---|---|---|
| No network | Not paired, and no network | | | |
| Pairing | Not paired: code, fingerprint, time left | | | |
| Reading | Paired, no answer read yet | | | |
| Company question | A name was read in the last 60 seconds and is not confirmed yet. The name and the device's fingerprint are shown, nothing else of the answer (7.4) | "Not my company": asks to reset | "Correct" | |
| Status | Confirmed, and an answer was read in the last 60 seconds. Shows the status view, or a hub view or a local view in its turn (section 10) | Next view, while views turn | Previous view, while views turn | On the status view, silences reminders (7.6); on any other view, nothing |
| Cannot be read | Paired, and nothing that was read may be shown: the last request failed and nothing is held, or what is held is older than 60 seconds; says why | | | |
| Refused | Two 401s in a row to the status request (7.2) | Pair again | | |
| Update needed | The service answered the status request in a newer version (7.2); a views answer never leads here (7.7) | | | |
| Reset question | "Not my company", or a hold. It stands in front of every screen but "stopped" | Cancel | Erase everything, the key included, and start over | |
| Stopped | Storage or the random generator failed. Nothing leaves this screen | | | |

- Every way into the reset question is the primary input or a hold, and its "cancel" is the primary input: repeating the input that led there erases nothing.
- The status keeps being read behind the reset question; "cancel" returns to whatever is true then.
- A setup screen or a board's own menu that comes in front of the reset question ends that question, and an "erase" chosen on it that waits behind a request is not done: on the DFR1221 the setup screen, on Linux the menu (and the setup network opened from it), on the CoreS3 the setup screen its hold opens. Leaving it returns to the device's own screen, never to "erase"; only the person asks the question again (the setup screen's or the menu's "Reset", or "Not my company?").
- The same holds for any screen it comes in front of: a "Correct" or a "Pair again" pressed on the covered screen that still waits behind a request is not done after it, and only a new press on the screen back on the glass does it. A storage job already begun is finished.
- A critical alert closes the reset question on a confirmed device. The question closes when a status read while it is open has the level `critical` and the status shown when the question was opened was not critical (another level, "cannot be read" or nothing yet), or was critical with a smaller `count`. This holds whether or not the device makes a sound for it (7.6, 7.8). Closing it shows the status screen with that alert, as "cancel" would. It closes nothing else: a board menu or setup screen never stands over an open question, because coming in front of it ends the question (above), and an alert does not close a menu or setup screen. A question opened while the alert it would show was already on the screen stays open. An erase already being carried out is finished and the device starts over (section 6), so it shows no alert; an "erase" still waiting for a request is dropped like that of any cancelled question (8.3). An input that began on the question does nothing once it has closed (8.1). On a device whose company is not confirmed yet no level is shown (7.4), so nothing closes the question there.

### 8.3 What is stored, and in which order

- A value is stored before it counts. The pairing code is stored before it is shown or sent, the device id before the device asks for a status with it, the confirmation before the status is shown. When storing fails the device stops and says so; the one exception is erasing a pairing code that is already spent once the device is paired ("pair again" below stops on it like on any other value).
- A confirmation belongs to the device id it was given for. A new pairing is asked about again: before a new device id is stored, any stored confirmation is erased, and the id is not stored if that fails. A confirmation left behind by a power cut can therefore never meet the id it names again.
- "Pair again" erases the stored pairing code first, then the confirmation, then the device id, so that a power cut in between leaves a pairing that is asked about again, and the next pairing starts under a new code even when the spent code could not be erased before.
- "Erase everything" erases the key first, and stops with nothing touched if that fails. A device that starts without a key erases every pairing value before it makes a new one, so a reset cut short by a power cut or a failed erase never leaves the old key, and never leaves an old pairing beside the new key. A device that keeps a network of its own (the ESP32 boards) erases that network first of all, before it is used: the next owner never finds the device on the last owner's network, however the reset was cut short. The language can survive such a reset. A development image that keeps its storage (`SG_DEV_KEEP_NVS`) refuses the reset and keeps its network.
- The reset question names what goes: the key and the pairing, and the saved network on a device that keeps one.
- The device asks for one thing at a time. What a person asked for while a request was out waits for it, and is dropped if its screen changed in the meantime: an "erase" whose question was cancelled is not carried out later. It is dropped as well when the board says the screen is new to the person again (8.1: after the glass was dark, or after a page flip that came late): it must be chosen again.
- The views request is one of these things, and the last in line: when it may start, and its limit of 5 seconds, are in section 7.7.

### 8.4 Sounds, timing and a waiting board

- Besides the sounds of section 7.6: one when a pairing code is ready, one when the device is paired (after its id is stored), one when the device stops.
- The frame of a new critical alert flashes for 10 seconds, on and off every 400 ms, and goes when the level stops being critical. Items turn every 4 seconds.
- While the board's clock cannot be set, it is tried again after 15 seconds, doubling up to 5 minutes, counted from the end of each attempt.
- A board that waits inside a request (it cannot draw meanwhile) still takes a name or a status off its screen when its 60 seconds are over.

### 8.5 The screen going dark

A dark screen is a screen whose light is off: the picture is taken off it and its backlight, or the light of the panel, goes out.
Drawing black is not a dark screen, and dimming is not one either.
A board that cannot turn the light off never darkens, and ignores `quiet` and `screenOff` for the screen (7.8).

**Calm.** The screen is calm when the status screen is shown (8.2) with a status read in the last 60 seconds whose level is `calm`, and nothing stands in front of it: no company question, no reset question, no menu, no setup network and no other screen a board opens from its menu; and no card port of 9.5 is open, since a dark screen could not announce it.
Every other screen of 8.2 is not calm, and neither is a status of any other level: `decision_pending`, `critical`, `unknown`, "cannot be read", refused, update needed, pairing, reading, no network, stopped.
A status that ages past its 60 seconds is therefore not calm, and a device that loses the hub at night lights its screen.

**The rule.** An input is any touch, key or button press the board reads, a key with no meaning of 8.1 included; its time is when it began. The input that lights a dark screen counts as an input too.
The screen is dark exactly when it is calm and one of these holds:

- `quiet` is `true`, and the last input was more than 30 seconds ago (or there was none since the device started);
- `quiet` is `false`, `screenOff` is not 0, and more than `screenOff` seconds have passed since the later of the last input and the moment the screen became calm.

The device judges this again whenever the screen, the settings or the time change it, on a clock that only runs forward; in every other case the screen is lit.
Views taking turns (10.5) and a new calm answer do not start any count again, and neither does a change of settings.
A device that has read no settings uses the defaults (7.8): not quiet, 0 (never).
The core holds this rule once for every board (`sg_dark_due`, `core/include/sg/core.h`): a board gives it whether the screen is calm and when the last input began.

**Lighting again.**

- When the screen stops being calm, it lights in the same turn that learns it and is drawn anew whole. Nothing delays this: not the quiet time and not any setting.
- A board that takes an old status off its screen while its loop waits (7.5, 8.4) also lights the screen then: what takes the status off is what lights it, at the 60 seconds, not the next turn of the loop.
- An input on a dark screen lights it as soon as it begins: at the touch, not when the finger lifts or after a hold. That input does nothing else, from its beginning until it ends: no choice, no next view, no swipe, no hold, no silencing of reminders, even when the screen also lit for another reason meanwhile. A new input on the lit screen is needed. This is the rule a Linux board already keeps after it blanks a screen whose loop stood still (`sg_input_blanked`, [`boards/linux/README.md`](../boards/linux/README.md)).
  A board whose touch controller sleeps by itself when nothing touches it, and then answers no reading, keeps it awake while the screen is lit, so that a lift is always a reading that finds no finger and a silence is a fault on its bus (the DFR1221: the CST816's auto-sleep, register 0xFE, is off while lit and on while dark, where a touch still wakes it and its reading lights the screen; each write is read back, and one that fails is logged and tried again; it is written again on every wake and checked again every 10 seconds while lit, since the controller may reset and lose it; any unanswered reading while lit forgets what was read back, so the next reading that works writes the setting again and reads it back). An unanswered reading under the input that lit the screen ends that input, but not as a lift that was seen: a press the controller did not answer for, even once, does nothing (8.1), so until a reading finds the glass free a finger read is taken as that same finger, and a finger that stayed down through such a fault answers nothing, also on a question or an alert that came up meanwhile: no tap, no swipe, no hold; the next reading that works finds the glass free once it is (`boards/dfrobot-dfr1221/main/sleep_rule.h`).
- The lit screen shows what it has to say when its light comes on: the frame drawn for it is sent to the panel first, never the one that stood when it went dark. A screen is dark until its light is actually on: when the panel has not taken that frame in time (the DFR1221 waits 100 ms) the light stays off and the next turn tries again, and until then an input is still one on a dark screen (it lights it and does nothing else) and no new screen counts as presented; the light coming on is the moment it is presented. A finger that comes down while the light is coming on (the DFR1221 polls its touch controller, so it may first read that finger with the light already on) is the waking touch too: the first reading after the light came on that finds a finger down takes it as one.

**While it is dark.** Dark is how the status screen is shown, not another screen: the device keeps reading the status and the views at their pace (7.2, 7.7), and the views it holds age and go as they do on a lit screen.
Nothing is drawn while it is dark.
When a calm screen lights again, the turning of 10.5 starts anew from the status view.

What each board can do today:

| Board | Turning the screen's light off | Does |
|---|---|---|
| M5Stack CoreS3 | Yes: the backlight is set through M5Unified (`M5.Display.setBrightness`, `boards/m5stack-cores3/main/ui.cpp`) | Darkens by this section, under the settings (7.8): never by default (`main/screen_light.h` over the core's `sg_dark`) |
| Linux, HDMI screen | No: the DRM backend can only draw black (`sg_backend_drm_blank`), the signal and the screen's light stay on | Ignores `quiet` and `screenOff` for the screen |
| Linux, SPI screen | No backend for an SPI screen exists | |
| DFRobot DFR1221 | Yes: the backlight is switched off (`boards/dfrobot-dfr1221/main/app_main.c`, the step in `main/sleep_rule.c`) | Darkens once its software implements this section; until then it darkens after a fixed 10 minutes of calm without a touch (`SLEEP_AFTER_MS`), whatever the settings say |

## 9. Cards

A display device may also show a few small things that belong to its owner and have nothing to do with the hub service: how much of a quota is left, whether a build passed.
They are called cards. Cards never reach the hub service, and nothing of the hub service reaches whoever sends a card.

### 9.1 A card

A card has an id and a body.
The body is in one of two formats: the first, below, and the second, which carries the parts of a view (section 10.6).

| Field | Rule |
|---|---|
| id | 1 to 24 characters of `a-z`, `0-9` and `-`, but not `status`, which is the status view's (section 10.5), and not one starting with `hub-`, which is the hub service's (section 7.7): a card with either is refused. A card sent under an id that is in use takes the place of the one before |
| `title` | 1 to 32 code points |
| `value` | 1 to 24 code points |
| `note` | 0 to 48 code points; may be left out |
| `bar` | a whole number from 0 to 100, or `null`, or left out |
| `ttl_s` | a whole number from 60 to 86400: the card is forgotten that many seconds after it was received |

- The format is told by the fields: a body with any of `title`, `value`, `note` and `bar` is in the first format; one with any of `eyebrow`, `line`, `more`, `figures` and `shape` is in the second. A body with fields of both formats is refused, and so is a body with fields of neither (`ttl_s` alone, for instance): this rule refuses it before any field is looked at. This is the one place these two refusals are stated.
- A card carries no `tone` and no `source`, in either format and at any depth (a `constellation` node included): a body with either is refused. This is the one place this refusal is stated. Every card is a local view (section 10.1).
- A whole number is written in digits only: no sign, no fraction, no exponent, no leading zero. `note` left out and `note` empty are the same, and so are `bar` left out and `bar` `null`; `note` cannot be `null`. A field's name is written plainly, without escapes.
- The body is a JSON object of the fields of its format and no others, at most 1024 bytes, valid UTF-8, with no character below U+0020 inside a text; in a text only `\"` and `\\` are escapes. A body with a field it should not have, a field twice, or a value out of its range is refused whole. These rules hold for both formats.
- How a card of the first format is drawn as a view is in section 10.6.
- A device holds at most 8 cards that are alive. A ninth is refused; a card that is already held can still be replaced.
- A card's time runs from when it was received, by whoever received it first; a card sent again under its id is a new card with a new time. When a card is handed on later (to a display that connects late, or again), it is handed on with the time it has left, not with its whole time anew.
- Cards are kept in memory only. A device that starts again has none.

### 9.2 When a card is on the screen

A card is shown as a local view (section 10).

- A local view is drawn only in place of the status view, and only while that status is of a confirmed company, was read within its 60 seconds, and its level is `calm` or `decision_pending`, or is `critical` and a person turned to the view (section 10.5). This is asked again for every frame: the moment one of the three is no longer true, the local view is gone and the status view is shown. A device that is not paired, or whose company is not confirmed, shows no card.
- When views take turns, for how long each stands, in which order, and what an input does meanwhile, is section 10.5.
- A local view is drawn so that it is not taken for the status: in a frame of its own, under a fixed label that says it is a local card, in the colours of section 10.3 and never in those of a level, never with the status's face, and without sound. This lowers the chance of a mix-up and does not remove it: the text of a card is its sender's, and whoever may send cards to a device is trusted by its owner.

### 9.3 Where cards come from

The program that holds the device key does not listen for cards.
A second program, under a different user and with no access to the key or to anything of the company, takes cards from senders, checks them, and hands them to the display over a connection the display itself opens; the display checks each card again.
Nothing about the device, its company or its status goes the other way.
When that connection is lost, the display forgets every card.

### 9.4 Between programs on one machine

How a sender hands a card to the program that takes cards, and how that program hands it to the display, on local stream sockets.
Each message is one line that ends in a line feed; a line longer than a card can be is refused.

| Who | Says | Meaning |
|---|---|---|
| a sender | `set <id> <json>` | show this card; `<json>` is the body of 9.1 on one line |
| a sender | `clear <id>` | take that card off; clearing a card that is not there is not an error |
| to a sender | `ok`, `refused` or `full` | one answer per line sent. `refused`: not a card, or not a line of this table. `full`: eight cards are held |
| to the display | `set <id> <seconds> <json>` | the card, and how many seconds of its time are left (at least 1, at most its `ttl_s`) |
| to the display | `clear <id>` | the card was cleared or has had its time |

- The sockets are stream sockets with a path in the file system; who may send is decided by the permission of the sender's socket file. A connection may carry any number of lines. A line is at most 1063 bytes before its line feed. A sender that completes no line for five seconds, or sends a line that is too long, is dropped; at most eight senders are served at a time, and one more is turned away without an answer.
- What is handed to the display with a number of seconds that is not from 1 to the card's `ttl_s` is not taken.
- The answers depend only on what the card program holds; they say nothing about the display, the device or its status.
- The display checks every card again as if nothing had been checked, reads only so much in one turn of its loop, and sends nothing that is read.

### 9.5 Cards over a network

A device may also take cards from other machines of the network it sits on.
This is a door into the device, and it is treated as one:

- It is closed until a person opens it at the device, and only a person at the device can open or close it, add a sender or remove one. Nothing that arrives over a network, and nothing the hub service says, does any of these.
- While it is open, every screen says so. The port is open only while the program that draws the screen is connected to the one that listens: a door no screen can announce is not open, whatever was chosen before.
- A screen says the door is open only while its port is listening. A door whose port cannot be opened (something else holds it) is closed, and stays closed until a person opens it again: it never opens later by itself.
- The program that listens is the one that takes cards (9.3), never the one that holds the device key.
- It takes cards and gives nothing back: no answer has a body, and no request reads anything. The one thing an answer tells a holder of a secret, beyond "taken", is that eight cards are already held (409).

**The request.** TCP port 8765, HTTP/1.1 without TLS, one request per connection:

| | |
|---|---|
| `PUT /cards/<id>` | show this card; the body is the JSON of 9.1 |
| `DELETE /cards/<id>` | take that card off; no body |

with three headers:

| Header | Value |
|---|---|
| `X-SG-Sender` | the sender's name: 8 characters of `a-z` and `0-9`, made by the device |
| `X-SG-Timestamp` | Unix time in milliseconds: 1 to 13 digits, no leading zero |
| `X-SG-Signature` | 64 lower-case hex digits: `HMAC-SHA256(secret, "sg-card/v1\n" METHOD " " path "\n" timestamp "\n" sha256hex(body))` |

The secret is 16 random bytes made by the device and shown once on its screen, as 32 hex digits.
`Content-Length` is required for a `PUT` (1 to 1024); a `DELETE` has none, or 0. There is no query, no other verb, no `Transfer-Encoding`; lines end in CR LF, and the head is at most 2048 bytes.
Header names are read in any case, spaces around a value are not part of it, and each of the three headers is there once. Other headers are allowed and not read.
Not a byte follows the request: a connection whose request arrives with more after it is answered 401.
The request is read and answered as soon as it is whole; what the client sends after that is not read, and the connection is closed with the answer.
Vectors: [`vectors/card-signing.json`](vectors/card-signing.json).

**When a request is believed.** Its signature is right for its exact verb, path, time and body, compared in constant time; its time is within 300 seconds of the device's clock; and its time is later than that of the last request taken from the same sender.
A request that is believed counts as the sender's last even when its answer is 400 or 409.
What the device remembers of that last request does not outlive the program: when it starts it takes nothing older than the moment it first knows the time, and while the device's clock is not synchronised it takes nothing at all.

**The answers.** A status line and no body:

| Status | Meaning |
|---|---|
| 204 | taken (or cleared) |
| 400 | signed rightly, but the body is not a card |
| 409 | signed rightly, but eight cards are held |
| 401 | anything else: not a request of this section (another verb, a query, a body longer than 1024), an unknown sender, a wrong signature, a time that is not believed. Always the same answer; which of these it was is not said |
| 429 | more than 30 connections from this address this minute; said before anything of the request is looked at. The count is kept for the last 32 addresses that connected: when more than 32 addresses connect within one minute, an address that dropped out of it starts its count again |

A request that is not whole within about 2 seconds is dropped without an answer.
At most 4 connections are held at a time, one for an address: an address's new connection takes the place of its old one, and when all four are taken the one that has waited longest gives way to the newcomer. A connection that says nothing therefore cannot keep others out; a sender whose request arrives in one piece is read the moment it is accepted.
Only addresses of a local network are answered (private and link-local ranges, and the device itself); a connection from anywhere else is closed without a word.

**What a sender should know.**

- Its clock has to agree with the device's to within 300 seconds, and its times only go up: two requests in the same millisecond, or a second machine with the same secret and a slower clock, get 401. One secret for one machine.
- A sender whose clock ran ahead and was then corrected is refused until the device's clock passes the last time it sent.
- 401 says nothing about why. The usual reasons, in order: the door is open but this sender was removed; the secret was typed wrongly; the clocks differ; the device's own clock is not synchronised yet (just after it starts).

**What this does not protect.**

- There is no TLS: the text of a card can be read by anyone on the same network, and it is on a screen in a room anyway. The secret itself never travels.
- Whoever holds a sender's secret can put any text on the screen as a card. They cannot read anything from the device, and they cannot reach the program that holds the device key.
- Anyone on the same network, with no secret, can make cards from the network slow or keep them from arriving, by opening connections faster than senders do; the count per address does not stop someone who has many addresses. They cannot do that to the status, to cards sent on the device itself, or to the screen: those do not pass through the door.
- A request that was seen on the network can be sent again in one case: its time was ahead of the device's clock (by up to 300 seconds) and the card service started again before that time came. It shows the same card again; it cannot be changed.
- The device believes its clock when the system says it is synchronised. Someone who can answer the device's time requests falsely when it starts can make old requests believable again, in the order they were made.
- The line on the screen that says the door is open is drawn from what the card service reports. A card service that was itself taken over can report a closed door; it still cannot read the device key or the status.
- The card service may open connections of its own to addresses of the local network (the rule that lets cards in lets those out); it has no reason to and no code that does.


## 10. Views

What a display device shows while it shows a status is a view: the status view, made by the device from the status it read (section 7), hub views, which the hub service sends in a body of their own (section 7.7), and local views, one for each card it holds (section 9).
A view is laid out the same way whichever it is; this section is that layout, and the rules by which views take turns.
The status body stays version 1 (section 7.3), and nothing of a view is sent to the hub service.

### 10.1 The parts of a view

| Part | Rule | What it is |
|---|---|---|
| id | 1 to 24 characters of `a-z`, `0-9` and `-` | The view's name, by which a rotation names it (a hub view it cannot name, 10.5). The status view's id is `status`; a hub view's starts with `hub-` (7.7); a local view's is its card's id |
| source | `service` or `local` | Where its data comes from. It decides the colours (10.3) and the face (10.4). The status view and every hub view are `service`; every local view is `local`, and nothing a card says changes that |
| `eyebrow` | 1 to 32 code points | The view's short name |
| `line` | 1 to 48 code points, the emphasis marks not counted | The sentence. At most one part of it may be emphasised (below) |
| `more` | 0 to 96 code points | One or two sentences of explanation. Not shown on the small body |
| `figures` | 0 to 3 pairs, each a `value` of 1 to 8 code points and a `label` of 1 to 12 code points | A few numbers with their names. Not shown on the small body |
| `shape` | one of the shapes of 10.2, with its numbers | What the drawing takes the form of |
| tone | `calm`, `attention` or `critical` | The view's own level. Only a `service` view has one; a `local` view has none |

- A device draws a view whole or not at all: a view with a part out of its range, a shape not in 10.2, or a part missing does not take its turn. For a card this means the card is refused (section 9.1); a hub view is left out of the views the device holds (section 7.7).
- The numbers above are upper bounds and are not all reached together: the body a view comes in has a byte limit of its own (1024 bytes for a card, 4096 for the hub service's body of up to three views), which comes first. A letter outside ASCII takes two or more bytes, and a view that fills every bound with such letters does not fit.

**Emphasis.** In `line`, the part between two asterisks (`*`) is emphasised: `*62%* of the week used`.

- A `line` has no asterisk, or exactly two. The pair may sit anywhere in the line, its ends included (`*Done*` emphasises the whole line). What is between the two must hold at least one code point that is not a space (U+0020). A `line` with one asterisk, three, or more than two is refused, and so is a pair with nothing or only spaces between (`**`, `* *`).
- The asterisks are marks, not text: they are not drawn, and they are not counted in the 48 code points. They are counted in the bytes of the body.
- A `line` cannot show an asterisk as a character. The one exception is the first card format, whose `value` has no marks (10.6).
- How an emphasised part is drawn (weight, colour within the view's colours) is the board's; it is never drawn in a colour that 10.3 forbids for the view.

### 10.2 Shapes

The shapes are a closed list; a new shape comes with a new version of the device software, and a shape a device does not know is refused.
A shape takes only numbers and short names: no coordinates and no drawing commands.

`shape` is a JSON object.
Its `kind` names the shape, and it carries exactly the fields its kind lists below, each once, and no others; in a hub view, a field the device does not know is skipped instead (7.7).

| `kind` | Fields | What it tells |
|---|---|---|
| `sphere` | none | One whole: the status. Calm when the level is, restless when it is not. Only the status view takes it; a card with it is refused, and a hub view with it is left out (7.7) |
| `bodies` | `bodies`: an array of 1 to 6 objects, each with exactly `name` (1 to 16 code points), `fill` (whole number, 0 to 100) and `size` (whole number, 1 to 3) | A few things of one kind and how full each is: disks, servers |
| `stream` | `fill` (whole number, 0 to 100), `peak` (whole number, 0 to 100) | A flow, and its share of a limit now (`fill`) and at its highest (`peak`): traffic |
| `ring` | `fill` (whole number, 0 to 100) | One amount that runs out or fills up: a quota, a disk, a time |
| `constellation` | `nodes`: an array of 2 to 7 objects, each with exactly `name` (1 to 12 code points) and `count` (whole number, 0 to 999), and in a `service` view also `tone` (`calm`, `attention` or `critical`) | A centre and the families joined to it |
| `horizon` | none | The shape steps back and the words come forward: an agenda, an announcement |
| `row` | `steps`: an array of 1 to 9 objects, each with exactly `ok` (`true` or `false`) | Steps in order: a build, a chain of backups |

- The `tone` of a `constellation` node, and the colouring of a `fill` (10.3), belong to `service` views, and reach hub views: every node of a hub view carries a `tone`, and no node of a card carries one (9.1).
- `fill` is always the used part, from 0 to 100: the disk that is full, the quota that is spent. A sender whose number is what is left turns it round before sending.
- `size` is a relative size, 1 the smallest; what it means in pixels is the board's.
- Arrays are written in the order they are to be drawn. An array with fewer or more objects than its kind allows is refused.
- A board draws every shape of the list. How (particles, lines, the movement) is the board's, as long as the numbers are read as this table says.

### 10.3 Colour

- Green means well, amber attention, red a problem. Blue means the data comes from the device's owner, not from the hub service.
- A `service` view is drawn in the colour of its tone, and each `constellation` node of a hub view in the colour of its own `tone`. In a hub view whose tone is not `calm`, a `fill` of 75 or more draws the filled part of its shape in the attention colour, and 90 or more in the problem colour; the thresholds are the device's and are the same for every shape. In a `calm` hub view the filled part keeps the calm colour, however full: the hub service sends such a number to be read, not to be acted on (a server's memory use that counts its cache).
- A `local` view is drawn in light and dark blue only. It never uses green, amber or red, and a `fill` does not change its colour, whatever its value: a card cannot take the face or the colours of a level.
- A dot in the top left corner of every view shows the company's level, drawn by the device from the status it read. It is the same on every view, whatever the view's own colour, and no local view can change it.
  On a round screen the dot stands inside the circle, in its upper left quarter.
- Colour alone carries no meaning: a level is also said in words.

### 10.4 The face

A small board draws no shape: the top of its screen is the face, two eyes drawn as dot matrices, and under it the `eyebrow` and the `line`.
The face's expression follows from the source and the tone of the view only; neither the hub service nor a card chooses it.

| Shown | The face |
|---|---|
| A `service` view whose tone is `calm` | Green; upper lids half lowered; blinks now and then; looks slowly left and right |
| A `service` view whose tone is `attention` | Amber; lids slanted inward |
| A `service` view whose tone is `critical` | Red; lids slanted inward; a slight tremble |
| The level is `unknown`, the status is older than its 60 seconds, or the hub cannot be read | Grey; eyes nearly closed |
| A `local` view | Blue; no lids; round. Never the expression or the colours of any row above |

In this version a small board shows only the status view, as the face with its `eyebrow` and `line`.
It takes no cards, reads no hub views, and its views do not turn.

### 10.5 Rotation

Views take turns on the status screen according to the company's level:

| `headline.level` | What is shown |
|---|---|
| `calm` | The views of the turn, one after the other |
| `decision_pending` | The views of the turn, one after the other, with the status view as every second view shown: status, a hub or local view, status, the next one. The status view's own place in the turn is not used then. This is a rule, not a setting |
| `critical` | The status as section 7.5 describes, its items in turn, the flashing frame of a new alert (8.4) and the reminders of 7.6. Nothing turns by itself; an input shows another view for a while (**Inputs**, below). A board may draw the status with its status screen rather than as a view |
| `unknown` | The status view only |

A status older than its 60 seconds, or a hub that cannot be read, is the "cannot be read" screen of section 8.2, with no views.
A device that is not paired, or whose company is not confirmed, shows no views.

**The turn.** The views take their turns in this order: the status view, then the hub views the device holds, in the order the hub service sent them (section 7.7), then the local views, in the order the rotation below gives them (a rotation may also move the status view, and the hub views go with it).
Hub views are live views: they are shown whether or not a rotation is set, and no rotation hides them.

**The rotation.** The rotation is a setting of the device, made at the device (on a Linux board, a line of its configuration file); how it is written is the board's.
It holds an ordered list of view ids, at most 12, and one time from 5 to 60 seconds for which each view stands, the same for every view, hub views included; the time is 9 seconds when none is set.
It orders local views (and may place the status view among them); it cannot name a hub view.

- With no rotation set, every live local view takes its turn, in the order of the ids, after the status view and the hub views.
- With a rotation set, its local views take their turns in its order, and a local view it does not name is not shown. An id it names twice counts at its first place.
- The status view cannot be left out: a rotation that does not name `status` has it first. A rotation that names `status` elsewhere puts it there, and the hub views stand right after the status, wherever it is. With the rotation `a status b` and two hub views held, the turn is `a`, the status, the two hub views in the order sent, `b`; under `decision_pending` the views shown are the status, `a`, the status, the first hub view, the status, the second hub view, the status, `b`, and again from the start.
- A rotation that names an id starting with `hub-` is refused, as is any rotation the device cannot read; a device with a refused rotation turns as if none were set.
- A view that is not live (a card that is not held, or whose time is over, a hub view the device no longer holds, or an id nothing has) is passed over without waiting. When the status view is the only live view, nothing turns.
- Turning starts from the status view, whenever it starts: when the level becomes `calm` or `decision_pending`, when a live hub or local view appears while only the status was live, and when a dark screen lights again while it is still calm (8.5).
- When the hub or local view on the screen stops being live (its card is cleared or its time is over, or the device drops its hub views or takes an answer without that view's id), the status view is shown at once and stands for its whole time. When an answer that is taken holds a view with the id of the hub view on the screen, that view stays, drawn with its new parts, and its time goes on.
- Taking a card off and putting it back changes nobody's turn. With no rotation set, a sender that keeps inventing new ids just after the one on the screen can keep the others waiting; whoever may send cards is trusted not to.

**Inputs.** While views turn, primary shows the next view of the turn and secondary the previous one, wrapping at the ends (section 8.1); the view shown stands for its whole time, and the turn goes on from it.
On the status view a tap silences reminders, as section 7.6 says; on a hub view or a local view a tap does nothing.
Under `critical` they step through the same views, in the order of a `calm` turn, starting from the status.
The status comes back 15 seconds after the last such input, and at once when an alert is new or its `count` grows; until then the views do not turn.
A status that comes back by itself is new on the glass (8.1): a press that began on the view before it does nothing.
A connection that is lost changes this only when the status is 60 seconds old, as under every level.
Only the picture is away: the sounds and reminders of 7.6 go on, and the dot of a view keeps the company's level.
An input that began on another screen than the one on the glass (8.1) turns nothing.
When there is nothing to turn to, primary and secondary do nothing on the status screen.
No input is an answer to a view: no view carries a button, and a touch on a view confirms nothing.

**Sound.** Views turn without sound. Sounds and reminders are those of section 7.6, whatever view is on the screen.

### 10.6 Cards as views

A card of the second format carries the parts of a view:

| Field | Rule |
|---|---|
| `eyebrow` | 1 to 32 code points |
| `line` | 1 to 48 code points, the emphasis marks not counted (10.1) |
| `more` | 0 to 96 code points; may be left out |
| `figures` | an array of 0 to 3 objects, each with exactly `value` (1 to 8 code points) and `label` (1 to 12 code points); may be left out |
| `shape` | an object of 10.2 |
| `ttl_s` | a whole number from 60 to 86400, as in section 9.1 |

```json
{"eyebrow":"Quota","line":"*62%* of the week used","more":"Resets on Monday.","figures":[{"value":"62%","label":"used"}],"shape":{"kind":"ring","fill":62},"ttl_s":3600}
```

- `eyebrow`, `line`, `shape` and `ttl_s` are required. `more` left out and `more` empty are the same, and so are `figures` left out and `figures` empty; neither can be `null`.
- Every rule of section 9.1 for a card body holds; the refusals stated there are not repeated here.
- A body that does not fit in 1024 bytes is refused whole; the device shortens nothing. Making it fit is the sender's work.
- The card's id is the view's id, and its source is `local`.

A card of the first format is drawn as a view too:

| First format | View |
|---|---|
| `title` | `eyebrow` |
| `value` | `line`, shown as written: an asterisk in it is a character and marks nothing |
| `note` | `more` (empty when left out) |
| `bar` a whole number | `shape` `ring` with that `fill` |
| `bar` left out or `null` | `shape` `horizon` |
| | `figures` empty |
| `ttl_s` | `ttl_s` |

Vectors: [`vectors/card-views.json`](vectors/card-views.json) holds card bodies that are accepted, with the view each becomes, and bodies that are refused.

### 10.7 The status view

The device makes the status view from the status it read; its texts are the device's, in the device's language.

- id `status`, source `service`, shape `sphere`.
- Its tone follows the level: `calm` is `calm`, `decision_pending` is `attention`, `critical` is `critical`. The level `unknown` has no tone and is drawn grey.
- `eyebrow` is the device's name for the status. `line` is a sentence the device makes from `headline.label` and `headline.count`; `figures` are made from `monitored` (the services watched and those reachable). The device adds nothing that a version 1 body does not carry.
- When the level is `critical`, the status view also shows the items in turn, as section 7.5 says.
