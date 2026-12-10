# Worker

What a SpaceGoat worker (a program on a company's own computer that runs a language model for that company) says to be paired, how it connects to the relay, and the frames the two exchange.
The request signature, the key format and canonical JSON are those of [`protocol.md`](protocol.md), sections 2, 3 and 5; this document adds what is particular to a worker.

A worker is not an evidence source and not a display device.
It takes jobs from the relay, runs them on its own model and sends the answers back.
Unlike a display device, it sees the content of what it is asked: a prompt and its answer pass through it as plain text.

## 1. Roles

- A **worker** runs on a computer of the company that paired it.
  It opens one connection to the relay and keeps it open.
- The **relay** accepts the workers' connections and hands each a job only for the company the worker belongs to.
  It learns a worker's public key and status from the hub service; it keeps no prompt and no answer.
- The **hub service** pairs a worker with a company, answers the relay about a worker's key and status, and serves the signed model list.

A worker only ever makes outbound connections, and to three places only: the hub service (to be paired, and for the model list and a model file's address), the relay (for jobs), and the file host whose address the hub service gives for a model file (section 7).
Neither the relay nor the hub service connects to a worker.

## 2. Identity

- The worker makes its own Ed25519 key on first start, from 32 bytes of the system's random generator, after its owner has agreed to what it shares, and never shows, sends or logs the private part.
- Public key text: `ed25519:` and the 32 public key bytes in base64url without padding (51 characters).
- Key id: `worker-key-1`.
  It is a label: the service stores it and decides nothing by it, since the public key identifies the worker; the relay checks only that it has the key id form of protocol.md section 3.
- The fingerprint and the pairing code are made exactly as for a display device ([`device.md`](device.md), sections 1 and 2), and the person pairing it compares them the same way.

A key is one credential across products.
A key that was revoked as lost or stolen, whether as a display device or as a worker, cannot be paired as either.
A key that is active as a display device is refused as a worker with the same `401` as any other refusal (section 3), and a key active as a worker is refused as a display device the same way.

Two principals are used in signed requests:

| Principal | Who | Used for |
|---|---|---|
| `worker-enroll` | A worker that has no id yet | The enrollment request (section 3) |
| `worker:<id>` | A paired worker; `<id>` is the `workerId` of the `enrolled` answer, a lowercase UUID | Every other request (sections 4 and 7) |

## 3. Enrollment request

```
POST /api/ops/workers/enroll
Content-Type: application/json
X-VT-Principal: worker-enroll
X-VT-Key-Id:    worker-key-1
X-VT-Timestamp: <unix seconds, ten digits>
X-VT-Signature: <protocol.md section 5, signed with the worker key>

{"code":"ACDEFGHJ","publicKey":"ed25519:A6EHv_POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg"}
```

It is sent to the hub service, not to the relay.
Its rules, its answers and what the worker does with each are those of the display device's enrollment request ([`device.md`](device.md), section 3), read with these changes:

- the path is `/api/ops/workers/enroll` and the principal is `worker-enroll`;
- the `enrolled` answer is `200 {"status":"enrolled","workerId":"<uuid>"}`; the worker stores the id before it uses it;
- `403 {"error":"not_admitted"}` means that no member of a company has registered this key's fingerprint in the panel yet: the request opens nothing and holds no code.
  Registering the fingerprint comes first, typing the pairing code second.
  The worker says this once, keeps its code, and asks again every 10 seconds, as while `pending`, without a growing wait (a display device waits as for `503` here; device.md section 3);
- a worker never sets the clock of the computer it runs on: on a `401` it tries once more, and after a second `401` in a row it says it is refused and asks again every 5 minutes; a wrong clock is for its owner to set.

A `401` is the same for a wrong clock, a malformed request, a key reported lost or stolen in either product and a key that is active as a display device (section 2); the worker cannot tell them apart.

The principal `device-enroll` is refused on this path, and `worker-enroll` on the display device's.
A worker's pending requests and its key registrations are kept apart from those of display devices: the one cannot use up the other's limits.

## 4. Connecting to the relay

### 4.1 Request

```
GET /v1/worker/connect
X-VT-Principal: worker:<id>
X-VT-Key-Id:    worker-key-1
X-VT-Timestamp: <unix seconds, ten digits>
X-VT-Signature: <protocol.md section 5>
```

The request is a WebSocket upgrade, over TLS on port 443 (`wss://<relay>/v1/worker/connect`), with the server certificate verified.
The relay is configured as a host name only: a relay address that names another port is refused by the worker.
An IP address (IPv4 or IPv6) as the relay address is not supported in this version, and the worker refuses one: it compares the `relay` of the challenge with the host as it was typed (sections 4.2 and 4.4).
The one exception, used only by tests, is plain `ws` to the worker's own machine (`127.0.0.1` or `[::1]`); the worker binary never allows it.
No query string and no body: the signed message ends in the SHA-256 of the empty body, `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`.
The timestamp must be within 300 seconds of the relay's clock.
A worker talks to the one relay it is configured with and never follows a redirect.

The relay reads the worker's key and status from the hub service, checks the signature against that key, and takes the connection only when the hub service answers that the worker is active.
A request that fails any check, a worker the hub service does not know and a worker it lists as revoked are refused with `401` before the upgrade, and the relay does not say why.
A relay that cannot read the worker's status (no answer, an answer it does not understand, or the hub service refusing or limiting the relay) takes no new connection: it answers `503` before the upgrade.
A worker that gets `401` here tries again every 5 minutes and says it is refused; it cannot tell a revoked worker from a wrong clock, and does not guess.
Any other answer than `101` and `401` (a `503` included) is a lost connection: the worker connects again as section 6 says.

Before the upgrade the relay answers, in this order:

| Request | Answer |
|---|---|
| Another path | `404` |
| The path with a query string | `400` |
| Another method | `405`, with `Allow: GET` |
| More connect requests than the relay takes from one client (30 a minute by default, counted per IPv4 address or IPv6 /64) | `429`, with `Retry-After` |
| Not a WebSocket upgrade | `426`, with `Upgrade: websocket` |
| A `Sec-WebSocket-Version` other than 13 | `426`, with `Upgrade: websocket` and `Sec-WebSocket-Version: 13` |
| A `Sec-WebSocket-Key` that is not 16 bytes in base64 | `400` |
| Signed headers out of their form, or a body | `401` |
| The relay's budget for reading workers at connect time is spent | `503` |
| A worker the hub service does not know or lists as revoked, or a signature that does not verify | `401` |
| The relay cannot read the worker from the hub service | `503` |
| Otherwise | `101` |

A request head over 16 KiB gets `431` without a body.
A new connection beyond the relay's budget of connections that have not finished their handshake (64 by default) is closed without an answer.

### 4.2 Challenge

The signature of section 4.1 names neither the relay nor a moment the relay chose, so a recorded request could be played again within its 300 seconds.
The relay therefore sends a challenge as its first frame, and the worker answers it before anything else:

```
relay  -> worker   {"t":"challenge","nonce":"<nonce>","relay":"<relay>"}
worker -> relay    {"t":"hello","sig":"<signature>"}
```

The signature is Ed25519 with the worker key over the UTF-8 bytes of:

```
"spacegoat-worker-challenge/v1\n" + relay + "\n" + workerId + "\n" + nonce
```

- `nonce` is 32 bytes from the relay's random generator, fresh for each connection, in base64url without padding: exactly 43 characters of `A-Z`, `a-z`, `0-9`, `-` and `_`, in canonical spelling (the unused low bits are zero).
  It is signed as the text received, not as the 32 bytes it decodes to.
- `relay` is the relay's host name alone: lowercase, no port, no trailing dot.
- `workerId` is the worker's id as in its principal: a lowercase UUID, without `worker:`.
- The three lines are joined by single line feeds, and nothing follows the nonce: no line feed at the end.
- `sig` is the 64 signature bytes in base64url without padding.

### 4.3 What the relay checks

- The first frame from the worker is `hello`, within 10 seconds of the challenge; anything else, or nothing, closes the connection.
- The signature verifies with the same key as the request of section 4.1, over the message built from the nonce the relay sent on this connection, its own name and the id of the principal.
  A signature over any other nonce, relay name or id fails.
- Until the `hello` is verified the worker is not ready, and no frame of it but `hello` is read.
- A worker id that already has a verified connection gets `error` `duplicate` on the new connection, which is then closed; the connection that was there first stays.
  The worker treats `duplicate` like a lost connection and backs off as section 6 says, so an old connection that is half open (gone on the worker's side, not yet on the relay's) can hold it off for up to about 50 seconds: the next `ping` within 20 seconds, then its 30 seconds without a `pong`.
- A verified worker that would take the relay over its cap of connected workers (256 by default) gets `error` `shutdown` and close code 1013 (try again later), and connects again as after a lost connection.

### 4.4 What the worker checks

The worker waits at most 10 seconds after the upgrade for the challenge; without one, it closes the connection and connects again as after a lost connection (section 6).
The worker signs a challenge only when:

- `relay` is exactly the host name it connected to, in the form of section 4.2;
- `nonce` has the form of section 4.2.

Otherwise it closes the connection without answering.
The first check keeps one relay from passing on another's challenge; the form checks keep a line feed or any other character from adding a line to the signed message.

## 5. Frames

### 5.1 Form and limits

- Every frame is one WebSocket text message holding one JSON object with a field `t` that names the frame.
  The order of the fields does not matter; frames are not signed and need not be canonical.
- The relay reads at most 1 MiB in one message from a worker.
- The worker reads at most 4 MiB in one message from the relay.
- Each of these two limits is set in the WebSocket layer, so that a longer message is refused before it is read; the message is not read into memory first.
  A message over the limit closes the connection.
- Only `job_open` may be longer than 1 MiB.
  The WebSocket layer cannot see `t`, so the worker checks this after parsing: a message from the relay longer than 1 MiB whose `t` is not `job_open` is `bad_frame`.
- A frame that is not JSON, has no `t`, or has a `t` its receiver does not know, makes the receiver send `error` `bad_frame` and close the connection.
- So does a frame that is not valid from its sender at that point (a worker sending `job_open` or `cancel`, a second `hello`, a `ready` before `hello`), and a frame with a field missing or out of its form (`slots` of 9, a `job_close` without `usage`).
- A `cancel` that names a job the worker does not hold open (one that was cancelled or closed meanwhile) is ignored.
  The relay remembers the last 1,024 job ids closed on each connection: a late `chunk` or `job_close` for one of them is ignored; one for an older closed job, or for a job never opened on that connection, is `bad_frame`.
- A job id is a lowercase UUID that the relay makes at random for each job and never uses again, on that connection or any other (section 5.4).
  A `job_open` or `cancel` whose `job` is not a lowercase UUID is `bad_frame`.
  A worker can check reuse only on its own connection: a `job_open` whose `job` was already used on the connection is `bad_frame`, and the worker remembers at least the last 1024 ids of a connection to check it.

### 5.2 The frames

| `t` | From | Fields | Meaning |
|---|---|---|---|
| `challenge` | relay | `nonce`, `relay` | Section 4.2 |
| `hello` | worker | `sig` | Section 4.2 |
| `ready` | worker | `model`, `slots`, `ctx` | What the worker can take now |
| `job_open` | relay | `job`, `lease`, `req` | A job to run |
| `chunk` | worker | `job`, `sse` | One piece of the answer |
| `job_close` | worker | `job`, `status`, `usage` | The job has ended |
| `cancel` | relay | `job` | Stop that job |
| `drain` | worker | none | Send no new job |
| `ping` | relay | none | Section 6 |
| `pong` | worker | none | Section 6 |
| `error` | either | `code` | The sender closes the connection after it |

### 5.3 `ready`

```json
{"t":"ready","model":"<sha256>","slots":1,"ctx":16384}
```

- `model` is the SHA-256 of the model file loaded, 64 lowercase hex digits; it is the `sha256` of an entry of the model list (section 7).
- `slots` is how many jobs the worker takes at once, from 0 to 8.
- `ctx` is the context size of each slot in tokens, a positive integer.

A worker sends `ready` after `hello`, once its model is loaded, and again whenever one of the three changes.
The relay hands a worker no job before its first `ready`, and never more open jobs than its `slots`.
While a connected worker has sent no `ready`, the relay reports nothing about it to the hub service, which shows it as not connected.
The relay reports a changed `ready` (or a `drain`) to the hub service at most once every 5 seconds per worker; changes meanwhile replace one another and the latest is reported.
A worker's first `ready` after a quick reconnect can therefore wait up to 5 seconds before the hub service shows it.

`slots` 0 means the worker stays connected and takes no job.
A worker sends it when it must stop taking work but can stay connected: its owner paused it, its model list expired or no longer selects the model, its model is not loaded or not ready, or its model process is over its memory budget.
It then repeats the `model` and `ctx` of its last `ready` on the connection.
A worker that is paused when it connects, or connects again while paused, sends `ready` with `slots` 0 and the `model` and `ctx` of the model it has loaded and ready, so that it shows as paused rather than as not connected; with no model loaded and ready it sends no `ready`.
In every other case `ready` with `slots` 0 is sent only after a `ready` on the connection.
When it can work again it sends `ready` with its real `slots`, naming the model loaded then.
`slots` 0 is not `drain`: a worker that drains is leaving and will close the connection.

### 5.4 `job_open`

```json
{"t":"job_open","job":"<uuid>","lease":"<lease id>","req":{"model":"...","messages":[...],"stream":true}}
```

- `job` is a lowercase UUID, random, that the relay makes for the job and never uses again for another job, on any connection.
- `lease` is the id of the lease the job runs under; the relay sends a lowercase UUID.
  The lease itself is a bearer document of the hub service and the relay, and never reaches a worker; the worker receives only its id, to tell the relay's records of one lease apart.
- `req` is an OpenAI `chat/completions` request body with `"stream": true`: the caller's body as the relay received it, with only `model` set to the model's `name` (section 7); the relay drops and adds nothing else.
  It is the same body in meaning, not byte for byte: the relay parses the caller's body and writes it again, so the keys of every object are sorted, numbers are printed again (a float in its shortest form that reads back to the same value; an integer above the 64-bit unsigned range becomes a float), and a key given twice keeps only its last value.
  The worker passes it to its model unchanged except that `model` names the model it has loaded and `stream_options.include_usage` is `true`, so that the model reports the job's usage.

A worker that cannot take a job answers it at once with `job_close` and status `refused`, and sends nothing of it to its model.
It does so when its owner paused it or asked it to drain, when its model list has expired or is missing, when the system's free memory is under its floor, when its model process is not ready, when a job is already open in every slot, and when `req` does not have `"stream": true`.

### 5.5 `chunk`

```json
{"t":"chunk","job":"<uuid>","sse":"{\"id\":\"...\",\"object\":\"chat.completion.chunk\",\"choices\":[...]}"}
```

`sse` is the value of one `data:` line of the model's event stream: the text after `data: `, without the line feed.
The worker sends the lines in the order the model wrote them, one frame each.
It does not send the `[DONE]` line.
The relay passes the lines to its caller unchanged, with one exception: a line whose value, trimmed of ASCII whitespace, starts with `[DONE]` (`[DONE]`, `[DONE] `, ` [DONE]`, `[DONE]x`, ...) is never passed on.
The relay holds such a line back, because a client that trims or matches a prefix would read it as the end of the answer; lines after it are passed on as any others.
The relay writes nothing to its caller until the first line it can pass on (any line but those), and a job that ends before that line, in any way, `ok` included, is answered `503` (`no_worker`) before the first byte, so that the caller falls back.
After a `job_close` with status `ok` the relay ends the answer with one piece carrying the usage of that frame (unless a line it passed on already carried a non-null usage) and then `[DONE]`, always, last.
A job that ends otherwise after its first piece ends the caller's stream with one error event and no `[DONE]`; its `code` is `lease_expired` when the lease's end cut it, `cancelled` for any other cause on the relay's side, and `worker_failed` for a cause on the worker's side, the same split as the report statuses of section 5.6 (`worker_failed` with `error`, the other two with `cancelled`).

### 5.6 `job_close`

```json
{"t":"job_close","job":"<uuid>","status":"ok","usage":{"prompt":1830,"completion":212}}
```

- `status` is one of:
  - `ok`: the model finished;
  - `error`: the worker took the job and it failed, including when the worker stopped while it ran (a signal, the model process lost or over its memory budget);
  - `cancelled`: after `cancel`.
    A `job_close` with status `cancelled` for a job the relay never sent a `cancel` for is a fault on the worker's side: the relay reports the job as `error` and its caller gets `worker_failed`, and keeps the connection, since the frame is well formed.
    A `job_close` that arrives while the relay waits after cutting the job (section 5.7) is reported `cancelled`, whatever its status;
  - `refused`: the worker did not take the job (section 5.4): it sent no `chunk` for it and no byte of it reached the model.
    The relay does not give a refused job to another worker, since every call of one lease goes to the one worker: it answers its caller `503` (`no_worker`) before the first byte of the answer, so that the caller falls back as it would with no worker ready.
- `usage` counts the job's tokens as the model reported them: `prompt` and `completion`, non-negative integers no larger than 10,000,000 (the worker sends a larger count as 10,000,000).
  A job for which the model reported none (one that ended before it did, one refused, or a model that reports no usage) has both at 0.
  A `cancelled` job is one of these whenever the model had not reported its usage yet, so the relay counts nothing of it against the lease: a known limit.
  The relay takes a count of any size and clamps it at 10,000,000 before it reports the job to the hub service; it does not refuse the frame for its size.
  An integer past 2^64 - 1 reads as a floating-point number in JSON, so the relay clamps a float of at least 2^64 too; a smaller float (a fraction or an exponent), a negative number or a value that is not a number is out of form and `bad_frame`.
  The relay reads a `usage` member in a stream line the same way, and ignores one out of form.

Every `job_open` is answered by exactly one `job_close`, after which the worker sends nothing more for that job, unless the connection ends with the worker's own `error` frame (section 5.8).

The relay reports every job to the hub service at most once; exactly once unless the relay stops before it has delivered the report.
A job still open when its connection ends, without its `job_close`, is reported by the cause:
- `error` for a cause on the worker's side: its own `error` frame, the connection dropping, a `ping` not answered, a frame the relay refuses with `bad_frame` or `bad_hello`, a message over 1 MiB;
- `cancelled` for a cause on the relay's side: the lease's end, a `revoked` answer, an answer that the hub service does not know the worker, an answer naming another key or company for the worker, 120 seconds without a readable status, the relay stopping.

Its usage is the last the model reported in the stream, otherwise 0/0.

### 5.7 `cancel` and `drain`

- `cancel`: `{"t":"cancel","job":"<uuid>"}`.
  The worker stops the job, sends no further `chunk` for it and answers with `job_close` and status `cancelled`.
  The relay cancels a job when its caller goes away or stops reading the answer, when the lease has expired (a job whose lease has already expired when it opens is cancelled at once), and when it sees that the worker was revoked.
  It also cancels a job that has sent no line it can pass on (any line but one starting with `[DONE]`, section 5.5) within its first-line deadline after the `job_open` (120 seconds by default; the relay's operator can set it from 10 to 600 seconds); the caller, who has had nothing yet, then falls back, so a worker that is still loading its model when a job arrives loses that job.
  After a `cancel` the relay waits at most 5 seconds for the `job_close`; without it, it treats the job as ended `cancelled` with the last usage it saw.
  Ending a job at the end of its lease is the relay's duty: the worker knows no lease's end and bounds a job only by its model's silence (a model that writes nothing for 5 minutes ends the job with `error`).
- When a connection ends, the relay ends the jobs still open on it and tells their callers before it writes its `error` frame and its close frame; against a worker that does not read, those two can take up to 2 seconds.
- `drain`: `{"t":"drain"}`.
  The worker takes no new job; the relay sends it none, and the jobs that are open run to their end.
  A worker sends `drain` first, then lets its open jobs end, then closes the connection once it has no open job.
  Until the connection closes the relay reports the worker to the hub service as taking no work (`slots` 0, shown as paused), and when it closes, as gone.

A job open when the worker's model list expires, or when a newer list no longer selects the model, runs to its end; the worker takes no new job (`ready` with `slots` 0) and unloads the model once the job is closed.
A model process over its memory budget is stopped at once, and its open jobs end with `error`.

### 5.8 `error`

`{"t":"error","code":"<code>"}`, after which the sender sends nothing more on the connection and closes it.
A worker that sends `error` with a job open stops that job without sending its `job_close`; the relay reports each job that was open on that connection to the hub service with status `error`.

| `code` | Sent by | Meaning |
|---|---|---|
| `bad_frame` | either | A frame of section 5.1 that is not understood |
| `bad_hello` | relay | The `hello` was missing, late, or did not verify |
| `duplicate` | relay | The worker already has a connection (section 4.3) |
| `revoked` | relay | The hub service answered that the worker is revoked (section 6) |
| `shutdown` | relay | The relay is stopping, has had no successful read of the worker's status for 120 seconds, the hub service no longer knows the worker or names another key or company for it (section 6), or the relay is over its cap of connected workers (section 4.3) |

A receiver treats a code it does not know as an error without a reason.

The relay closes the WebSocket with close code 1008 after a policy refusal (`bad_hello`, `bad_frame`, `duplicate`, `revoked`, or a cut for a status it read or could not read), 1009 after a message over 1 MiB, 1001 when it stops, and 1013 when it is over its cap of connected workers (section 4.3).
These are not the only codes: after the worker's own `error` or a dropped connection it closes with 1000, and after a fault of its own with 1011.
A worker connects again after an error, waiting as after a lost connection (section 6), except after `revoked`: then it stops for good and says so.

## 6. Liveness

- The relay sends `ping` every 20 seconds, the first 20 seconds after it has verified the `hello`, whether or not the worker has sent `ready`; the worker answers each with `pong`.
- A `pong` carries no id and answers the oldest `ping` still outstanding; a `pong` with no `ping` outstanding is ignored.
  At most 4 `ping`s are outstanding at once.
- A `ping` that is not answered within 30 seconds (the oldest outstanding one) closes the connection, and the relay forgets the worker.
- A worker that has received nothing from the relay for 60 seconds closes the connection.
- The relay asks the hub service for a connected worker's status every 60 seconds, on a grid that starts when its read for the connect request began; a successful read counts from when it began.
  - When the hub service answers that the worker is revoked, the relay cancels its open jobs, sends `error` `revoked` and closes the connection; the worker stops for good.
    Only this answer produces `revoked`.
  - When the hub service answers that it does not know the worker (or no longer offers workers), the relay cancels its open jobs, sends `error` `shutdown` and closes the connection; the worker connects again as after a lost connection, and its next connect request is refused with `401` (section 4.1).
  - When the hub service answers with another key or another company for the worker, the relay cancels its open jobs, sends `error` `shutdown` and closes the connection.
  - A status the relay cannot read (the query fails, takes longer than its limit, is refused or limited, or returns an answer the relay does not understand) is asked again at the next 60 seconds, but never before the time a `Retry-After` of the answer names, even when that is later.
    When the reads since the last successful one have failed, the relay makes one more attempt 110 seconds after that success (120 seconds less the 10 seconds a query may take), so that its answer is known by the 120-second mark; a `Retry-After` forbids that attempt too.
    Until the 120 seconds below are reached the relay keeps giving the worker jobs on the status it last read.
    When the relay has had no successful read of a worker's status for 120 seconds, it treats the worker as not active: exactly then, it cancels its open jobs, sends `error` `shutdown` and closes the connection, and the worker connects again as after a lost connection.
    While the relay cannot read the hub service at all it takes no new connection (section 4.1).
  Revoking a worker therefore stops its new and running jobs, when the hub service can be reached, at the next 60-second read plus the time that read takes (at most 10 seconds), so within 70 seconds; when it cannot, 120 seconds after the last successful read.
  Any cut of a worker can be delayed further by one write to that worker that is blocked, by at most 10 seconds (after which the relay counts the connection as dropped): the bounds are 80 and 130 seconds, never later.
- A worker connects again after a lost connection: 10 seconds, doubling to 5 minutes, with a random addition of at most a quarter.
- Every timer of this document counts monotonic time: on a computer that slept, the time it was awake.
- The relay keeps its connected workers in memory only.
  When it starts again, open jobs are lost and the workers connect again.

## 7. Model list

The hub service tells a worker which models it may load through a signed list.
A worker asks for it with `GET /api/ops/workers/models`, signed as `worker:<id>` (protocol.md section 5), with no query string and no body, and receives:

```json
{"list":{"v":1,"seq":3,"expires":"2027-01-06T00:00:00.000Z","models":[{"name":"example-model-8b-q4","sha256":"<64 hex>","bytes":4920733696,"license":"apache-2.0","minMemoryBytes":8589934592,"nCtx":16384}]},"sig":"<signature>"}
```

| Field | Value |
|---|---|
| `v` | `1` |
| `seq` | A positive integer; a newer list has a larger one |
| `expires` | Exactly `YYYY-MM-DDTHH:MM:SS.fffZ`, UTC |
| `models` | An array of models, in the order the list gives them; the order is part of what is signed |
| `name` | The model's catalog alias, the name the hub service knows it by: 1 to 128 characters of `A-Z`, `a-z`, `0-9`, `.`, `_`, `:`, `/` and `-`, the first a letter or a digit, and never 64 hexadecimal digits alone (in either case) |
| `sha256` | The SHA-256 of the model file, 64 lowercase hex digits |
| `bytes` | The size of the file in bytes |
| `license` | The model's licence |
| `minMemoryBytes` | The least memory the model needs to run, its context included |
| `nCtx` | The context size, in tokens, the model is run with |

- Every value is a value of canonical JSON (protocol.md section 2): no floating-point number, and integers within 2^53 - 1.
- `sig` is the Ed25519 signature, 64 bytes in base64url without padding, over `"spacegoat-model-list/v1\n"` followed by the UTF-8 bytes of the canonical JSON of `list`, with no line feed at the end.
  The prefix keeps a list signature from being taken for a signature of any other message of these documents, each of which has its own.
  The spacing of the answer does not matter; the worker canonicalises `list` itself before it verifies.
- The list is signed by a release key that is kept offline, never by a key of the running service.
  An official build embeds its public part; a build made by someone else is given its own key in its configuration.

A worker takes a list only when:

- the signature verifies with the key it embeds or is configured with;
- `v` is `1`, every field is present once and of the form above;
- `expires` is later than its clock;
- `seq` is not lower than that of the list it holds already.

A list with a `name` out of its form is not taken.
A list it does not take changes nothing: the worker keeps the one it holds.

`ready` names a model by its `sha256`; the relay names it to the hub service by its `name`.
The hub service does not serve the list to the relay in this version: the relay is given the map from `sha256` to `name` in its configuration.
A `ready` whose `model` the relay cannot map to a `name` is not reported to the hub service, which shows the worker as not connected; the relay gives that worker no job, keeps its connection, and logs one warning with the worker's id and the digest.
When such a `ready` follows one that could be mapped, the relay reports the worker as gone and gives it no job until a `ready` it can map arrives.
The worker stores the highest `seq` it has taken in its state directory and keeps it across restarts, so that a restart does not let an older list in.

From a list it has taken, a worker loads only a model whose `minMemoryBytes` fits its memory budget.
It fetches the file from a short-lived address the hub service gives for that `sha256` (`GET /api/ops/workers/models/<sha256>/download`, signed the same way), checks the length against `bytes` and the SHA-256 against `sha256`, and deletes a file for which either does not match without loading it.

The hub service answers that request, when it gives the address, with `200` and:

```json
{"url":"https://files.example/model?X-Amz-Signature=..."}
```

- `url` is an `https` address with a host and without a user name or password.
- The answer is at most 4 KiB; the worker ignores any other field.
- Any other status, an answer of another form or another address means the worker gets no file this time; a `3xx` answer is not followed.
- The worker fetches the address with a plain `GET`, without the `X-VT-*` headers, and follows no redirect from the file host.
- The address grants the file for a short time, so the worker writes it to no log, no message and no file.

## 8. Content

- A prompt and its answer stay in the worker's memory only.
  A worker writes neither to disk nor to a log.
- A worker logs at most a job's id, its duration, its token counts and its status, and events of its connections; never a lease id, a size or any content.
- The model runs in a child process (`llama-server`) that listens only on 127.0.0.1 or on a Unix socket, and requires a key the worker makes at random each time it starts it.
  It is the only thing on the worker's computer that the worker makes listen.
- The worker connects out to the three places of section 1 only: the hub service, the relay and the file host of section 7.
- The relay keeps no prompt and no answer, and logs neither; it reports to the hub service only the job's metadata (job, lease, worker, the model's `name`, token counts, duration, status).

## 9. Vectors

[`vectors/worker-signing.json`](vectors/worker-signing.json) holds, all made with the published test key `vector-key-1` of [`README.md`](README.md):

- `workerEnroll`: the enrollment request of section 3, its signed message and signature;
- `workerConnect`: the connect request of section 4.1 for the worker `00000000-0000-4000-8000-000000000002`;
- `challenge`: a challenge from the relay `relay.example` to that worker, the signed message of section 4.2, its signature, and the `challenge` and `hello` frames that carry them;
- `modelList`: a model list of section 7, the bytes that are signed (the prefix and the canonical list), the signature and the whole answer.
  The test key stands in for a release key here.

[`vectors/gen_worker.py`](vectors/gen_worker.py) builds the file byte for byte; [`verify/test_worker_vectors.py`](verify/test_worker_vectors.py) rebuilds each signed message from its fields, verifies each signature, and checks that a challenge with another nonce, relay name or worker id does not verify.
