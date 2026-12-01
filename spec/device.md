# Display device

What a SpaceGoat display device (a desk display that shows a company's status) says to the hub service to be paired, and how it behaves while it has no network.
The request signature and the key format are those of [`protocol.md`](protocol.md), sections 3 and 5; this document adds what is particular to a display device.

A display device is not an evidence source.
It reads; it reports nothing about the network it sits on.

Reading the status after pairing is not specified here yet.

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
- The device repeats the same request while it waits, every 10 seconds.
- A device talks to one origin, over TLS with the server certificate verified, and never follows a redirect.

| Answer | Meaning | What the device does |
|---|---|---|
| `202 {"status":"pending","expiresAt":"<UTC time>"}` | The request is held until that time | Shows the code and the fingerprint; asks again in 10 seconds with the same code |
| `200 {"status":"enrolled","deviceId":"<uuid>"}` | The key is paired | Stores the id, forgets the code |
| `409 {"error":"new_code_required"}` | Another request holds this code | Makes a new code. The first is tried at once; further ones wait as for 503 |
| `401` | Not accepted. The service does not say why | Sets its clock again and tries once; after a second 401 in a row it says it is refused and asks again every 5 minutes |
| `404` | The service does not offer pairing | Waits and asks again, as for 503 |
| `429`, `503` | Busy | Waits and asks again: 10 seconds, doubling to 5 minutes, with a random addition of at most a quarter |
| anything else, or a body over 512 bytes | Unexpected | As for 503 |

A pending request expires after 15 minutes.
The device does not change its code then: its next request starts the request again under the same code.

A 401 is the same for a wrong clock, a malformed request and a key the service will not pair again (one reported lost or stolen).
A device cannot tell these apart and must not guess on its screen.

Vectors: [`vectors/device-signing.json`](vectors/device-signing.json) holds the signed message and the signature of this request (`machineDeviceEnroll`) and of a request by a paired device (`machineDevice`), made with the published test key of `signing.json`.
Its fingerprint is `5647 5AA7 5463 474C`.

## 4. The clock

The device sets its clock by SNTP before its first request.
The server is a build setting; the time service is the only address a device contacts besides its hub service.
A device whose time service does not answer waits longer between tries, as it does for a busy hub service.

## 5. Setup network

A display device has no keyboard.
To receive the name and password of the network it should join, it opens a network of its own.
This is the one case in which a SpaceGoat device accepts a connection, and it is bounded as follows:

- It opens only when the device has no saved network, cannot find its saved network when it starts, or a person holds the screen for 5 seconds. It cannot be opened remotely.
- WPA2-PSK. The password is made once per device from its random generator and shown only on its screen, as text and as a QR code.
- While it is open the device is joined to no other network: it sends nothing to the hub service and shows no status.
- It serves one page with one form (network name, password, language), only on the setup network's own address.
- The form carries a token made for that session; a submission without it is refused. The body is at most 1024 bytes.
- The network password is written to no log.
- It closes after 15 minutes, or when the submitted network has been joined. If the network cannot be joined, nothing is saved and the setup network opens again.
- Names resolve to the device's own address inside the setup network only, so that a phone opens the form by itself.

## 6. Reset

A person at the device can erase its key, its code and its saved network; it then starts as a new device with a new key.
A device that was revoked or changes hands is cleared this way.
