# SpaceGoat

Open-source on-site devices for continuous compliance.

A SpaceGoat device sits in an office or a server room, observes what a compliance programme needs to see there, signs each observation with its own key and sends it to a hub service that records it as evidence.
The principle is simple: you cannot fix what you cannot see.

> **Status: early development.**
> Nothing here is ready for production use.
> This repository holds the protocol, its test vectors, a first hub agent (`hub/`) and the portable core of a display device (`core/`).
> The agent signs, queues and delivers events, but it observes a simulated network only: it has no real network observer and no display yet, and it has not run on a real board or against a real hub service.
> The display device core makes a device key, signs requests, decides how to ask to be paired, reads a company's status and decides what of it may be shown; it is tested on a host. A first firmware runs it on one development board (`boards/m5stack-cores3/`), and has been paired with VeriTeknik's own hub service since December 2026, for in-house use only.
> The same core runs as a Linux display device (`boards/linux/`), installed by hand on a Raspberry Pi, and is used in-house against the same hub service. Its updater is tested on a host, and the Linux image it updates (`images/`) is built and started in an emulator (QEMU): no hardware model has an image yet (see [Models](#models)).

## Why open source

A device that observes a network has to be trusted by the people on that network.
The device software is published so that anyone can read what it collects, what it sends and what it never touches.

## What a device does and does not do

- It connects outbound only. It accepts no inbound connection and takes no commands from the network it sits on.
  There are two exceptions, both opened only by a person at the device, never remotely. The first is network setup on a display device: when it has no network, or when a person at the device asks, it opens its own short-lived WPA2 network and serves a single form to receive the WiFi credentials. Nothing is sent to the hub service while that network is open, and it cannot be opened remotely ([`spec/device.md`](spec/device.md), section 5).
  The second is cards over a network on a Linux display device: a person may open a port at the device so that other machines of the same network can send it small cards to show. That port only takes signed cards; no answer has a body, no request reads anything, it does not manage the device, and the program behind it is not the one that holds the device key ([`spec/device.md`](spec/device.md), section 9.5).
- It signs every request with a per-device Ed25519 key.
- It listens first. The first hub release sends no port scans; industrial equipment can fail under a scan.
- Detection only: no deauthentication, containment or jamming; no password cracking; no capture of traffic content from neighbouring networks.
- A device that cannot reach its hub service says so: its status shows that it is waiting for the service and what kind of answer it got, and the agent says it once on its error output. It never shows a stale "all clear".

## Repository layout

| Path | What it is | Licence |
|---|---|---|
| `hub/` | The Linux hub agent, in Rust: signs, queues and delivers observations to the hub service. Today it observes a simulated network only; listening on a real network, classifying devices and driving a display are not written yet | AGPL-3.0 |
| `hub/profiles/` | The planned shape of a per-hardware profile (interface, display, key store, radios); nothing reads profiles yet | AGPL-3.0 |
| `core/` | Portable C core of a display device: key, request signature, pairing code and fingerprint, the enrollment and status state machines, the screen flow every board follows, and cards. Plain C99 with host tests | AGPL-3.0 (Monocypher under its own licence) |
| `boards/` | Thin per-board layers around `core/`: the M5Stack CoreS3 firmware (`boards/m5stack-cores3/`), the DFRobot DFR1221 firmware with its round screen (`boards/dfrobot-dfr1221/`, development) and the Linux display device with its updater (`boards/linux/`) | AGPL-3.0 |
| `images/` | The Linux images a display device runs: a verified root in two slots, updated with RAUC, and the emulator test that boots them | AGPL-3.0 |
| `worker/` | The worker, in Rust: runs a language model on a company's own computer for that company (see [Worker](#worker)) | AGPL-3.0 |
| `contrib/` | Small programs that send cards from other sources; today model quotas from a [Maylo Quota Dial](https://github.com/ugurozer84/maylo-quota-dial) feed (`contrib/maylo-quota-cards/`) | AGPL-3.0 |
| `spec/` | The wire contract and shared test vectors, so that other hardware can implement it without copying this code | Apache-2.0 |
| `docs/` | Design notes | AGPL-3.0 |

## Models

A model is one kind of hardware and the way its software reaches it.
The table lists the display device models (family `gosterge`); no hub model, such as `rpi-hub` in the contract, is built yet.
The image models (every row updated by `sg-update` below) run an image of their own and are updated whole, by the update contract ([`spec/update.md`](spec/update.md)): a release signed with release keys, a bundle RAUC checks again, one trial start, and a return to the previous image when the new one does not reach its hub service ([`images/README.md`](images/README.md)).

| Model | Hardware | Boot path | Signed boot | Updated by | State |
|---|---|---|---|---|---|
| `cores3` | M5Stack CoreS3 (ESP32-S3), [`boards/m5stack-cores3/`](boards/m5stack-cores3/README.md) | ESP-IDF bootloader | no | flashing by hand | firmware runs; its storage, the device key included, is plain text in flash; the contract's `esp-app` updater is not written |
| Linux display, installed by hand | Raspberry Pi 3 or 4 with Raspberry Pi OS Lite ([`boards/linux/`](boards/linux/README.md#on-a-device-raspberry-pi-os-bookworm-64-bit-lite)) | Raspberry Pi OS | no | building and installing by hand | runs; no image, so no automatic update |
| `qemu-test` | an emulated aarch64 machine | a record on one partition, read by the test harness | no | `sg-update` and RAUC | the emulator test passes when run by hand (not in CI), with test keys and bundles on the disk, no hub service; not hardware |
| `rpi-display` | Raspberry Pi 4 and 5 | the firmware's tryboot | Pi 5: planned; Pi 4: not planned | `sg-update` and RAUC | not built |
| `rpi3-display` | Raspberry Pi 3 | U-Boot | not possible (the board has none) | `sg-update` and RAUC | not built |
| `getac-t800` | Getac T800 tablet (amd64) | GRUB | UEFI Secure Boot planned | `sg-update` and RAUC | not built |

Known limits of the image models:

- No model has signed boot yet: the root is checked by dm-verity against a hash read from a boot partition that nothing signs, so whoever can write the disk can replace the root and its hash together. Dm-verity stops a root that was changed without its hash, not one changed with it. On `rpi3-display`, and on Pi 4 under `rpi-display`, this stays so.
- The device key is a plain file on the data partition; a general Linux board has no hardware to protect it. The same holds for a device installed by hand, where the key is under `/var/lib/spacegoat-display`.
- A model is only "built" once its boot path has been tried on its hardware: each needs its own `boot-trial` hook, which tells whether a start is a trial without the system bus or the data partition, and a production image is refused without one.

## Worker

The worker (`worker/`) is a separate program, not a SpaceGoat device, and the promises above are about devices, not about it.
It runs a language model on a computer of the company that paired it and answers that company's requests to the model, which the relay hands it ([`spec/worker.md`](spec/worker.md)).

### Building and installing

The worker builds with the Rust toolchain that `worker/rust-toolchain.toml` names, on Linux or macOS:

```sh
cd worker
cargo build --release --locked
```

The program is `worker/target/release/spacegoat-worker`; copy it to a directory on your `PATH`.
Then, as the user that will run it:

1. `spacegoat-worker enroll --base-url https://<panel> --relay wss://<relay>` shows what the worker shares and asks you to agree, makes its key, and prints its pairing code and its fingerprint.
   In the panel, register the fingerprint first, then type the pairing code and confirm; `enroll` asks the panel every 10 seconds until it is paired.
2. Put a `llama-server` binary at `bin/llama-server` in the worker's state directory (see [Its files](#its-files)).
   The `bin` directory must belong to that user and not be writable by others, and the file's SHA-256 must be the one [`worker/build/llama-server.pin`](worker/build/llama-server.pin) names for the platform; any other file is never started.
3. `spacegoat-worker run` connects to the relay and works until it is stopped (SIGTERM or SIGINT; a second signal stops the model process and ends it at once), drained, or revoked.
   `spacegoat-worker status` prints where it stands.

### What it shares and what it sees

- It shares the computer's memory, processor and disk with the company's jobs, one job at a time, within a memory budget and a disk quota set in its `config.json`.
- Unlike a device, it sees content: each prompt and its answer pass through it as plain text.
  They stay in its memory only: it writes neither to disk nor to its log.
  Its log holds at most a job's id, its duration, its token counts and its status, with the worker's own words for why something failed; and connection events.
- It runs only a model named in a model list signed by a release key, and only a `llama-server` whose digest is built into it.

### What it connects to

- It makes outbound connections only, to three places: to the panel, over `https`, to be paired and to ask for the model list and for a model file's download address; to the file host that address names, over `https`, to fetch the model file; and to the relay, over `wss`, to take jobs.
  The download address is short-lived and is written to no log or file.
- It listens on nothing itself.
  Its model process (`llama-server`) listens only on a Unix socket in the worker's state directory, with a key made at random at each start.

### Its files

Everything is in its state directory, readable by its owner only: `~/Library/Application Support/spacegoat-worker` on macOS, `$XDG_STATE_HOME/spacegoat-worker` or `~/.local/state/spacegoat-worker` elsewhere, or the directory given with `--state-dir`.
It holds the key, the worker id, the owner's consent, the two addresses, the model list, the model files, the pairing code until it is paired, the `llama-server` binary in `bin/`, a lock file, and the model process's socket while it runs.

### Pause, drain and leave

- `spacegoat-worker pause` makes the running worker tell the relay it takes no job and keep its connection; a job that still comes is refused, and none reaches the model.
  `pause --off` takes jobs again.
- `spacegoat-worker drain` lets the running job finish, tells the relay to send no more, closes the connection and stops the worker; `drain --off` withdraws it before then.
- `spacegoat-worker leave` deletes the key, the worker id, the models, the model list and the consent.
  It keeps `config.json`, `bin/llama-server` and the lock file; deleting the state directory removes them too.
  The panel lists the worker until it is revoked there.
- A worker the relay says is revoked stops with exit status 1.

### Known limits

- The memory budget is checked, not enforced: on macOS no hard memory limit can be set for one process, and the memory a GPU uses may not show in what the worker reads.
- A model process left running by a worker that was killed outright is found only while it answers on its socket; one that has not bound its socket yet, or whose socket was removed by hand, goes unnoticed.
- A cancelled job's request to the model process is dropped at once; that a real `llama-server` then stops generating has not been measured yet.
- This build embeds a placeholder model list key (a published test key it does not trust): until the release key is embedded, it takes a model list only with a `trustedListKey` in its `config.json`.
  No `llama-server` release is pinned yet either, so this build never starts a model process.
- The panel does not serve the model list or the model download addresses yet: `run` logs `the panel offers no model list to this worker (404)` and takes no job.
- The release build uses `panic = "abort"`: a panic ends the process at once, and where the system writes core dumps, a dump of the worker can hold the prompts and answers in its memory then, and its private key.
  Turn core dumps off for the user that runs it (for example `ulimit -c 0`, or `LimitCORE=0` in a systemd unit).
  That limit covers a dump the kernel writes to a file; on Linux, when `/proc/sys/kernel/core_pattern` starts with `|`, the dump is piped to a handler and the kernel does not apply the limit (`core(5)`).
  There, turn off capture or storage in that handler as well (for systemd-coredump, `Storage=none` in `coredump.conf`).
- TLS to the panel and to the relay is verified against the built-in Mozilla roots, but has not yet been exercised end to end against a deployed relay.

### Supporting different devices

Hardware differences are to live in a **profile**, not in the agent.
A profile will declare the capabilities of one device: its network interface, whether it has a display and which kind, where the device key is stored, and which radios are present.
The agent will load only the modules a profile declares, so adding a device will mean adding a profile and, if needed, one driver module.
Nothing reads profiles yet.
See [`hub/profiles/README.md`](hub/profiles/README.md).

## Licence

The device software is licensed under the GNU Affero General Public License v3.0 (see [`LICENSE`](LICENSE)).
The contents of `spec/` are licensed under the Apache License 2.0 (see [`spec/LICENSE`](spec/LICENSE)).

## Contributing and security

See [`CONTRIBUTING.md`](CONTRIBUTING.md) and [`SECURITY.md`](SECURITY.md).

SpaceGoat is developed by [VeriTeknik](https://veriteknik.com).
