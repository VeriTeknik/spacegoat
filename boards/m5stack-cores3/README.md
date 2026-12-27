# M5Stack CoreS3

The display device firmware for the M5Stack CoreS3 (ESP32-S3, 16 MB flash, 320x240 touch screen, speaker).
It is the thin layer around [`core/`](../../core/): storage, network, clock, the HTTPS client, the screen and the setup network.
Storage, network, clock, the HTTPS client and the setup network are the shared ESP32 platform layer, the [`sg_esp`](../esp-common/sg_esp/) component; this directory keeps the board's loop (`main/app_main.c`) and its screen.
Which screen is shown, what a button on it means and what is stored when are the core's (`sg_flow`, [`spec/device.md`](../../spec/device.md) section 8), the same code the Linux board follows; what is this board's own is the setup network behind the 5-second hold.
The contract is [`spec/device.md`](../../spec/device.md).

> **Status: development.**
> It makes its key, joins a network through its setup network, asks to be paired and shows the code and the fingerprint.
> Once paired it asks the person to confirm the company on the device, then reads the company's status and shows it.
> It runs in-house against VeriTeknik's own hub service; it is not offered to customers.
> **Do not hand a device with this firmware to anyone:** see "Known limits".

## Build

ESP-IDF v5.5.6 (the version is pinned in `main/idf_component.yml`, with M5Unified and M5GFX 0.3.1).

```sh
. $IDF_PATH/export.sh
printf 'CONFIG_SG_HUB_URL="https://hub.example"\n' > sdkconfig.local
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.local" build
idf.py -p <port> flash monitor
```

`CONFIG_SG_HUB_URL` has no default: the build stops without it, and it stops for anything that is not `https://host[:port]`: a host name or address of dot-separated labels, a port from 1 to 65535.
The device talks to that one origin, verifies its certificate against the built-in root store, and follows no redirect.

| Option | What it does |
|---|---|
| `SG_HUB_URL` | The hub service origin. Required |
| `SG_NTP_SERVER` | The time server; default `pool.ntp.org`. The only other address the device contacts |
| `SG_SECURE_STORAGE` | Encrypts stored secrets. **Burns an eFuse key block; cannot be undone.** Off by default; see below |
| `SG_DEV_EXTRA_CA` | Development: trust one CA file instead of the built-in roots, for a test hub on your machine |
| `SG_DEV_WIFI_SSID`, `SG_DEV_WIFI_PASSWORD` | Development: a network to join when none is saved. The values end up in the image |
| `SG_DEV_KEEP_NVS` | Development: never erase NVS. A partition the firmware cannot read stops the device with a storage fault instead of being erased, and reset is refused with the same fault |

`SG_DEV_WIFI_SSID` and `SG_DEV_WIFI_PASSWORD` are this board's (`main/Kconfig.projbuild`); the others are the shared component's ([`sg_esp/Kconfig`](../esp-common/sg_esp/Kconfig)).
A relative `SG_DEV_EXTRA_CA` path is read from this directory.
Any development option, and `SG_SECURE_STORAGE` being off, puts an orange banner on every screen: "Development mode: storage not encrypted".

For a device whose key and pairing must survive every flash, build with the `sdkconfig.keepnvs` fragment in its own build directory and sdkconfig, and check the result before flashing:

```sh
idf.py -B build-keepnvs -D SDKCONFIG=build-keepnvs/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.local;sdkconfig.keepnvs" build
grep -qx 'CONFIG_SG_DEV_KEEP_NVS=y' build-keepnvs/sdkconfig && echo keep-nvs on
idf.py -B build-keepnvs -D SDKCONFIG=build-keepnvs/sdkconfig flash
```

A fragment only fills an sdkconfig that does not exist yet: added to a build directory whose sdkconfig was already written, it changes nothing, and the option stays off.
Do not flash when the check prints nothing.

## What it stores

One NVS namespace: the 32-byte key seed, the device id, the pairing code, the network name and password (one value, so that a power cut never leaves a name without its password), the language, and the device id for which the company was confirmed on the device. The setup network's password is never stored.
The company's name and status are never stored: they are held in memory, for at most a minute after they were read. Two exceptions, both while the loop is held elsewhere: when a request to the hub or a clock sync is under way at that minute, the screen is cleared then, but the memory only when that request ends (each read of a request waits up to 10 seconds, a clock sync up to 15, and a request has no overall deadline, see "Known limits"); and while the setup network opened by the 5-second hold is up (at most 15 minutes), the last status stays in memory, not on the screen, until setup closes.
The WiFi driver's own storage is turned off, so the network passwords exist only in our own values: the list of known networks, and a copy of the last used one that an earlier firmware can read.
None of it is written to the console: the radio driver, which would print the network's name, is held to warnings.

**With `SG_SECURE_STORAGE` off, all of it is plain text in flash**, and anyone with a USB cable can read it.

## `SG_SECURE_STORAGE`

It stands for NVS encryption with keys derived from an HMAC key held in an eFuse block (ESP-IDF's HMAC-based NVS encryption).
The option does not switch that on by itself: the build also needs `CONFIG_NVS_ENCRYPTION=y` and `CONFIG_NVS_SEC_KEY_PROTECT_USING_HMAC=y` (with its eFuse key id) in its sdkconfig, and refuses to compile without either.
The other key protection scheme ESP-IDF offers, keys in a flash partition, is refused: without flash encryption that partition is plain text.
**The warning banner stays even with the option on.** The firmware does not yet claim encrypted storage, because that has not been seen on a board; it will once it has.
Two things to know before turning it on:

- **It is not reversible.** The first start writes a key to an eFuse block; the block is used up for good.
- **Alone, it protects against reading the flash, not against reflashing.** Without Secure Boot, someone holding the device can load their own firmware, which can use the same eFuse key and read the data. Full protection is NVS encryption together with flash encryption and Secure Boot v2, with the download mode and JTAG disabled.

This option has not been exercised on a board yet.
In particular, where the HMAC key's randomness comes from when ESP-IDF generates it at first start has not been verified here; until it is, generate the key on a host and burn it with `idf.py efuse-burn-key`, or leave the option off.

## Screens

| When | What it shows |
|---|---|
| No saved network, or none of the saved ones is found at start | The setup network: its name, password and a QR code; a reset button |
| Joined, not paired | The pairing code (two groups of four), the whole fingerprint, the time left |
| The hub service is busy, unreachable, not offering pairing, or refuses | The code and fingerprint stay; a line says which, and that it will be tried again |
| Paired, company not confirmed yet | "This device was paired with", the company's name in full, the fingerprint, "Correct" and "Not my company". Nothing else of the company |
| Paired and confirmed | A dot in the level's colour and the company's name; the face (two eyes of 16 x 12 dots, in the level's colour: half-lidded, blinking and looking about when calm, lids slanted when a decision waits, slanted and trembling when critical, nearly closed and grey when the level is unknown); under it the status view's eyebrow and line, the same sentences as every other board, the emphasised word in the level's colour. When critical, also: the unreachable services in turn (kind, name, for how long), "+N more", a frame that flashes for 10 seconds |
| The hub cannot be read for a minute | The face's eyes nearly closed, in grey; "Hub unreachable" and why. No status |
| Refused (two 401s) | "Connection refused" and "Pair again". No status |
| The hub answers in a newer version | "Update needed". No status |

"Not my company" leads to the reset confirmation.
"Pair again" keeps the device key, forgets the pairing and shows a new code.
A touch on the status screen silences the reminder sound of the current outage; it sends nothing.
Holding the screen for 5 seconds opens the setup network again.
Reset is a button on that screen, with a second confirmation whose "erase" button is on the other side of the screen: it erases the whole NVS partition and restarts as a new device with a new key.
If the erase fails the device says so and does not restart.

## Sound and the screen's light

The device takes the settings of the hub service (spec/device.md 7.8) with each status.
Every sound it makes, its own "stopped" sound and a setup network that cannot open included, goes through the core's sound gate (`sg_flow_sound`): in the quiet time, or with the sound set off, it makes none, and a sound held back is not made later.
The loudness sets the speaker's volume before each sound (`M5.Speaker.setVolume`, of 0 to 255): 30 for low, 90 for normal (the sound it always had), 180 for high.

The screen goes dark by spec/device.md 8.5, through the core's rule (`sg_dark`; the board's part is `main/screen_light.h`, checked on the host by `tests/screen_light_test.c`).
Without settings it never darkens: a calm screen stays lit unless the quiet time is on (dark 30 seconds after the last touch) or a period was chosen in the hub service (dark that long after the later of the last touch and the moment the screen became calm).
Only the status screen of a calm status read within its minute is calm; anything else, the setup screens included, lights the screen in the same turn, drawn first and then lit.
A dark screen has its backlight at 0 (`M5.Display.setBrightness`) and nothing is drawn on it; lit, the backlight is 160.
A new touch on a dark screen only lights it, in the turn that reads it: until that finger lifts it taps nothing, holds nothing and silences no reminder.
A finger that came down while the screen was dark is the waking touch whatever lit the screen, a critical answer included.
A finger that stays down is no new touch: a screen that went dark under it stays dark until it lifts and a new touch comes.
The offline screen that takes an old status off while a request waits lights the screen too, and a stopped device is never dark.

## Known limits

- Storage is not encrypted on the development board, and no build of this firmware says its storage is encrypted: `SG_SECURE_STORAGE` has not been exercised on a board, so the banner stays with it too (see above).
- The status of version 1 carries no list of all services: the screen shows a count when all is calm.
- The alerts are tones. Spoken phrases are not here yet.
- The screen fonts hold Latin letters, Turkish included. Any other character in a company or service name is shown as `?`.
- The eyes are drawn again on their own, at most about 14 times a second, and only while the loop is not waiting on the hub: during a request they stand still. This board takes no cards, so the face is never blue and its views do not turn.
- The four status colours are placeholders until the panel's palette is fixed; they are in one place in `ui.cpp`.
- How long a service has been unreachable is counted on the device's clock, which comes from the network.
- While a request to the hub is under way (up to 10 seconds a read) the screen does not react to a touch, and a touch on a dark screen lights it only once the request is over. A finger that is on the glass when the screen under it is replaced (the setup screens close, or an old status was taken off while a request waited) does nothing until it has left the glass: its release and its hold answer no screen.
- The clock comes from SNTP only: on a network that blocks outbound UDP 123 the device never reaches the hub service and says "The clock could not be set".
- The setup network's password is on the screen, a new one each time setup opens. Someone who can see the screen and is in range during the 15 minutes can make the device join a network of their choosing. The device still talks only to its hub service, over verified TLS, and pairing still needs the fingerprint to be confirmed.
- A 401 does not say why: a revoked key and a wrong clock look the same.
- There is no software update yet. The partition table already has two application slots for it.
- An NVS partition that is full, or in a newer format than this firmware reads, is erased at start: the device starts as a new device with a new key, and its old pairing stays on the hub until a member revokes it in the panel. A build with `SG_DEV_KEEP_NVS` stops with a storage fault instead and erases nothing.
- A network joined through the setup form is kept beside the earlier ones: the passwords of the last five stay stored and in use until a reset, and there is no list on the screen to remove one from. The bytes of one that was replaced or dropped stay in the flash page until the storage recycles it. Reset erases the whole partition and leaves nothing.
- Reset erases the key on its own first, then the whole partition. A power cut during the partition erase leaves the pages it had not reached: the device starts as a new device with a new key and erases the old pairing values and the saved networks before it makes the key; the language can still be there, and the old bytes stay readable to someone who dumps the flash until those pages are recycled. Reviewed in code, not exercised on a board.
- The setup network does not send DHCP option 114. It was tried: with a plain page address in it an iPhone (iOS 18) did not open the form at all, because that option must name an HTTPS service that answers in a set JSON form (RFC 8908), which a device without a certificate cannot offer. Phones find the form through their own connectivity probe, which is answered at once.
- `SG_DEV_SETUP_TRACE` is a development option: it writes to the console what a phone asks the setup network for.
- When no saved network answers at start (the last five used are kept and tried in turn; one the device found by itself counts as used once it has held for 60 seconds), the device tries them for 45 seconds, waits for them for five more minutes and then opens the setup network for 15 minutes, during which they are not tried. A router that takes longer than five minutes to come back leaves the device offline until that window closes.
- The clock comes from plain SNTP. Someone on the network path can set it, and with it defeat the expiry check on the hub's certificate (not its signature or its name).
- One request to the hub has no overall deadline: each read waits up to 10 seconds, so a path that delays every packet can hold the screen, and the 5-second hold, for longer than that.
- A setup form body must arrive whole within 10 seconds, but the request line and headers before it have no overall deadline (each read waits up to 5 seconds): a client on the setup network that trickles its headers holds the one server task, and the closing of the setup network waits for it.
- The setup form's two refusals that need a second client on the setup network (a save without the token, a body over 1 KiB) were reviewed in code and not exercised on a board.
- "Refresh networks" on the setup form searches with the radio that also carries the setup network: for those few seconds the form answers nothing else, a phone may show a weaker signal, and a close waits for the search to end. What was typed in the form is not kept over it. Only 2.4 GHz networks are ever listed.
- The setup form answers only under the device's own address (`192.168.4.1`), and a save is refused when it names another site as its origin. A missing origin and the origin `null` are accepted: browsers and captive-portal sheets differ in what they send, and the per-session token is what guards the save.
