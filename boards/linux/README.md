# Display device on Linux

The same display device as [`../m5stack-cores3/`](../m5stack-cores3/), for a Linux machine with a screen.
It runs on a Raspberry Pi's own screen as a service, in a desktop window, and without a display for tests.

What is here:

| Part | File |
|---|---|
| The screens, drawn with LVGL from the core's screen flow (shared by every LVGL board) | `../common/lvgl/src/ui.c` |
| The setup network: the form and its lines (`src/setup_form.c`), the service (`src/setup_daemon.c`) | `sg-setup` |
| The loop: clock, random bytes, storage, the hub; one worker thread for requests | `src/app.c` |
| Storage: small files in one directory of the device's own user | `src/store.c` |
| The two signed requests, over libcurl | `src/hub.c` |
| The device itself: the machine's own screen, as a service | `src/main_drm.c`, `src/backend_drm.c` |
| Keyboards, a single button, touch screens | `src/input_evdev.c`; what a press means, by its length: `../common/lvgl/src/press.c` |
| The sounds | `src/tone_alsa.c` |
| Cards: the service that takes them, the command that sends them, a sender for any number | `src/cards_daemon.c`, `src/card_cli.c`, `tools/sg-send-number` |
| The service unit, an example configuration, the installer | `deploy/` |
| The updater: a release's check, its download, RAUC, the trial | `sg-update`: `src/update_main.c`, `src/update_flow.c`, `src/update_state.c`, `src/update_rauc.c`, `src/update_slots.c` |
| A window on a desktop, for development | `src/main_sdl.c` |
| No display at all, for tests: inputs on standard input, frames as images | `src/main_headless.c` |

## Build

```
cmake -S . -B build && cmake --build build       # tests and the headless runner
./build/shots [out-dir]                          # every screen, four sizes, both languages; fails if one does not fit
./build/store_test
./build/view_leave_test                          # a view left for every screen and back, 800 times: LVGL logs no error (Linux; elsewhere it may say SKIPPED)
cmake -S . -B build-sdl -DSG_BACKEND=sdl && cmake --build build-sdl
./build-sdl/sg-display-sdl --state ~/.local/state/spacegoat-display --hub https://hub.example
```

Needs CMake, a C compiler, libcurl and, for the window, SDL2; LVGL's build files also ask for a C++ compiler, though nothing of it is used here.
On Debian and Raspberry Pi OS: `apt install gcc g++ make cmake libcurl4-openssl-dev`. LVGL is fetched at a pinned commit ([`../common/lvgl/`](../common/lvgl/README.md)).
The two fonts are built into the program: IBM Plex Sans for every text, Space Grotesk (a subset) for a view's eyebrow and line; both under the SIL Open Font License 1.1, whose texts are next to them in [`../common/lvgl/fonts/`](../common/lvgl/fonts/).

## On a device (Raspberry Pi OS Bookworm, 64-bit, Lite)

The Lite edition only: on a desktop edition another program holds the screen and the service cannot have it.

```
sudo apt install gcc g++ make cmake pkg-config libcurl4-openssl-dev libdrm-dev libasound2-dev
cmake -S . -B build-drm -DSG_BACKEND=drm -DCMAKE_BUILD_TYPE=Release && cmake --build build-drm
sudo sh deploy/install.sh https://hub.example
sudo systemctl enable --now spacegoat-display
```

The installer makes a system user that owns nothing but the device's state, puts the program in `/usr/local/bin`, writes `/etc/spacegoat/display.conf` if there is none and installs the unit.
The first build fetches LVGL (about 110 MB) and takes some ten minutes on a Raspberry Pi 3.
A device installed this way is not updated by itself: `sg-update` updates only a device that runs a SpaceGoat image ([`../../images/`](../../images/README.md)). To take a new version, build and install it again, then `sudo systemctl restart spacegoat-display` (and `spacegoat-cards`, if it runs): the installer leaves those two on the old program while they run (it restarts only the setup service).

Day to day:

| To | Do |
|---|---|
| See what it is doing | `journalctl -u spacegoat-display -f` (status codes, and whether the card service is connected; never a pairing code, a device id, an answer or a card's text). A line the drawing library said at error level starts with `lvgl-error`: `journalctl -u spacegoat-display -g lvgl-error` |
| Change the hub, the language, the sound output | Edit `/etc/spacegoat/display.conf` (see `deploy/display.conf.example`), then `systemctl restart spacegoat-display`. The program refuses the file if anyone but root can write it |
| Pair again | On the device, when it says the connection was refused: "Pair again" |
| Erase the device | On the device: hold for five seconds, then choose "Yes, erase". Or stop the service and empty `/var/lib/spacegoat-display`. Either way, revoke the device at the service too |
| Get the console back | `systemctl disable --now spacegoat-display && systemctl start getty@tty1`, over SSH. The service takes the screen and the keyboards, so there is no key that switches to a console. Without SSH: add `systemd.mask=spacegoat-display.service` to the kernel command line (`/boot/firmware/cmdline.txt` on the card) and restart |
| After an upgrade of the operating system | Build and install again: the program is linked against the system's libcurl, libdrm and libasound |

What the unit does:

- The program runs as its own user without any capability. Its state directory (`/var/lib/spacegoat-display`, mode 0700) is made by the service manager when the service starts, never by the program.
- **It is not able to accept a connection.** The unit refuses the system calls that do it (`listen`, `accept`, `accept4`, and io_uring whole, which can do the same by another road); a program that makes one of them is killed by the kernel. This was tried on a Raspberry Pi 3 with a probe program that listens: it runs without the line and is killed with it. `SocketBindDeny=any` is set as well, but on that Pi's kernel it had no effect (it needs cgroup BPF). What this does not cover: a datagram sent to a port the program itself had opened to send from. Today it opens none except, briefly, for name lookups.
- **A loop that stops turning does not leave an old status on the screen.** The program watches its own loop from a second thread and makes the screen black after three seconds without a turn; the service manager restarts a program that has been silent for ten seconds (`WatchdogSec=10`). A program that is stopped whole from outside can only be caught by the second of these. Whatever is pressed while the screen is black, or is still held from then when it is drawn again, answers nothing: no screen, no menu and never the reset question (`sg_input_blanked`: the input of that turn is dropped, and anything made before the new frame was on the glass, by the kernel's time stamp, is not taken, a hold neither). Tried by stopping the program with SIGSTOP: restarted within 17 seconds, the pairing and the confirmation intact.
- No core file is written (`LimitCORE=0`, and the program asks for the same itself): it would hold the device key.
- `ProtectClock` is not set: it would also forbid asking whether the clock is synchronised. The program cannot set the clock; it has no capability to.
- When the program ends in order, it makes the screen black before it gives it back. When it is killed, the kernel takes its picture off the screen with it; that is the kernel's documented behaviour and was not looked at on the glass.

Inputs, on any screen (section 8.1 of the device spec):

| Device | Move the focus | Choose | Tap | Hold |
|---|---|---|---|---|
| Keyboard | arrows, Tab | Enter | Space | F12 for 5 seconds: the device's menu |
| A single button | a short press | released after 1 to 5 seconds | a short press where there is nothing to choose | 5 seconds |
| Touch screen | | a touch on a button | a touch elsewhere | 5 seconds |

- The focus starts on the safe choice of every screen. A press of five seconds or more is never a choice.
- Input devices are taken for the program alone, so a key does not also reach a console behind the screen. Devices that come and go are found within two seconds; what a device was holding when it went away was not pressed.
- A keyboard without an F12 key cannot ask for a reset; erase such a device from the console (above).
- **A single button** is taken only when the configuration names its input device (`button = <name>`, the name as `cat /proc/bus/input/devices` shows it), and only if that device reports exactly one key that is not the power key. Nothing is taken for a button by guessing: an infrared receiver or a board's own power button stays what it is. With the `gpio-key` overlay, wire the button between a GPIO pin and ground and give it a key code that means nothing to the system, for example `dtoverlay=gpio-key,gpio=17,keycode=148,label="sg-button"` in `/boot/firmware/config.txt` (148 is "program 1"); the overlay's default key code is the power key and would shut the machine down. Not tried on hardware.
- **A touch screen** is one finger: a second finger on the glass makes the touch nothing. It is used as it reports: the program does not turn its coordinates. On a display that is rotated by the system, touches land in the wrong place; the keyboard and the button are not affected. Tried on hardware with one resistive panel only (see "A touch screen" below); a capacitive multi-touch panel was not tried.
- **Sound** goes to the system's default output; on a Raspberry Pi that is the headphone jack. `sound = <device>` in the configuration names another, with a name from `aplay -L` (on a Raspberry Pi 3 the HDMI screen is `default:CARD=vc4hdmi`). A sound that cannot be made within five seconds is not made later.
  The settings of the hub service (spec/device.md 7.8) hold for every sound, the "stopped" sound included: in the quiet time, or with the sound set off, none is made, and one held back is not made later.
  Low, normal and high are levels of the samples (0.12, 0.35 and 0.70 of full scale; normal is the sound it always had), not the output's mixer.
  The loudness is told to the sound thread as soon as an answer is taken, before anything else of the turn.
  When sound turns off, a sound still waiting is dropped, and one that plays is cut: the thread writes a hundredth of a second at a time and plays out what it wrote in 5 ms steps, never in one blocking drain, so what is still heard after it turns off is at most about 50 ms (a write can wait up to one period of the output, about 50 ms) plus the output's own latency (a few ms on the headphone jack; more on an output with a large buffer of its own, such as a sound server).
  While sound stays on a sound plays whole: 100 ms of silence follows it before the output is closed, so nothing of it is left in a rate converter. Another level applies from the next note.
  The screen ignores `quiet` and `screenOff` (spec/device.md 8.5): the DRM backend can only draw black, and the screen's light stays on, so the screen never goes dark.

## Cards

Small things of your own beside the status ([`spec/device.md`](../../spec/device.md), section 9): a card has a title, a value, an optional note and bar, and a time to live. That is the first of two formats; the second, which says more, is in "Your own number on the screen" below.

```
sudo systemctl enable --now spacegoat-cards
sudo usermod -aG spacegoat-cards "$USER"     # then log in again
sg-card set claude --title Claude --value "62%" --note "resets 14:00" --bar 62 --ttl 900
sg-card clear claude
```

- `sg-card` exits 0 when the card service took the card, 1 when it was refused (it says why), 2 when the card service cannot be reached, 64 when the command was not used as it should be. Taken is not shown: a card comes up in its turn while the level is calm or a decision is pending, and under a critical level only by hand.
- A card lives for `--ttl` seconds, from 60 to 86400; 900 when not given. Send it again under the same id before then to keep it on; there is no need to clear it first.
- From a service or a timer, give the unit `SupplementaryGroups=spacegoat-cards`; from a shell without logging in again, `sg spacegoat-cards -c 'sg-card ...'`.
- The card service (`sg-cards`) is a program of its own under its own user. It listens on no network port unless a person opened one at the device (see "Cards from another machine"), and then only on that one, for addresses of the local network; the device's key and configuration, at the paths the installer uses, are hidden from it by its unit. It can still reach other local sockets of the machine. It listens on two local sockets in `/run/spacegoat`: `cards.sock` for senders (members of the group `spacegoat-cards`), and `display.sock`, on which only the display's user is let in. The display connects to it; the display still listens to nothing.
- A card is a view ([`spec/device.md`](../../spec/device.md), section 10). Views take turns on the status screen while the level is calm (the status, then every card in the order of its id, 9 seconds each), and while a decision is pending (the status between every two cards). Under a critical level the device shows the status screen it always showed, its items in turn with how long each has been down, and nothing turns by itself; a swipe or key shows another view, and the status is back 15 seconds after the last one, or at once when an alert is new or grows; under `unknown` the status view alone. A card is never shown on a device that is not paired and confirmed.
- `views = <id>[:seconds] ...` in `/etc/spacegoat/display.conf` sets the order and the time (5 to 60 seconds, one time for every view); a card it does not name is not shown, and `status` comes first when it is not named. A line the device cannot read is said once in the journal and not used.
- A swipe from right to left on a touch screen, Enter on a keyboard, or a long press of a single button shows the next view; a swipe from left to right, or Tab or an arrow key on a keyboard, the one before. A single button only goes forward. A tap silences the reminders of a critical level while the status stands, and does nothing on a card.
- Whoever is in the group can put any text on the screen. A card looks different from the status (its own frame, a "Local card" label, no face), but its words are the sender's.
- When a card does not come up: the level is `unknown`, or critical and nobody turned to it, the `views` line does not name it, or the device is not paired and confirmed (then no card is shown, by rule); `spacegoat-cards` is not running; the sender is not in the group (`sg-card` says it cannot reach the socket); the display has not connected to the card service yet (it tries every five seconds). `journalctl -u spacegoat-cards -u spacegoat-display` says which: the display writes when it connects to the card service and when a `views` line cannot be read. It does not write each turn of the views, and never a card's text.
- If the display runs under another user than `spacegoat-display`, give that name to `sg-cards` as its second argument.
- Tried on a Raspberry Pi 3, before cards were views: two cards took turns with the status; a critical status and stopping the card service each brought the status back at once; a user outside the group was refused by the socket. The views' turns, the swipe and the `views` line are tried by `tests/rotation_app_test.py` and `tests/press_test.c`, not on hardware yet.

## Views from the hub service

Up to three views of the company's services, made by the hub service ([`spec/device.md`](../../spec/device.md), section 7.7), take their turns right after the status and before the cards, each in the colour of its own tone. Nothing is set up for them: the display asks for them in its `lang` when the status leaves room, and shows nothing new when the hub service has none.

- The request is signed as the status request is. Its whole exchange, the name lookup included, is held to 5 seconds by libcurl's own limit, and a lookup still running then is left behind, so a status read waits for it by about that much at most. Measured with libcurl 7.88.1 by the tests: a name server that never answers (`tests/silent_lookup_test.py`) and a server that reads the request and never answers (`tests/rotation_app_test.py`) each ended the request after 5.0 seconds. Seen once by hand, not tested: an address that never answers a connection ended it after 5.0 seconds too. What the measurements do not cover (another libcurl version, the time a slow board spends on the secure channel's arithmetic between libcurl's checks of its clock) is bounded by libcurl's limit alone. That takes a libcurl of version 7.87 or later whose name lookup does not block (`curl-config --features` lists `AsynchDNS`); with another the display reads no hub views and says so in the journal.
- The journal gets one line for each views request, as for each status request: the path and how it ended (`status 200`, `network 0`, `tls 0`), never a body.
- A hub view makes no sound and changes neither the dot nor the face; a tap on it does nothing. The `views` line cannot name one.
- They go when the status is no longer fresh, and 2 x the hub service's pace + 30 seconds after the last answer that was read, whatever has failed since. While the menu or the setup network is on the screen no request starts, and an answer that comes back meanwhile is not taken.
- Tried by `tests/rotation_app_test.py` against a stand-in hub that verifies every request's signature (three views in turn, an answer that never comes, 401, 404, a body too long or not JSON, the menu or the setup network opened while a request is out), by `tests/silent_lookup_test.py` (below) and by `build/shots`, not on hardware yet.

## A name server that never answers

The status request and the views request are each the one thing the display's network thread does while they are out, so a name lookup that gets no answer must not hold either past its limit: 10 seconds to connect (the lookup is part of connecting) and 20 in all for the status request, 5 in all for the views request.

- With libcurl 7.87 or later and a name lookup that does not block (`AsynchDNS`), a lookup still running at the limit is left behind, and the request ends at its limit. Measured with libcurl 7.88.1 (Debian bookworm, as on Raspberry Pi OS bookworm) and a resolver told to wait 30 seconds: the status request ended after 10.0 seconds and the views request after 5.0, timed on the display's side.
- A lookup left behind keeps a thread of the C library's resolver until the resolver gives up on its own, which its settings decide (more name servers, `options timeout:` and `attempts:` in `/etc/resolv.conf`), and a resolver that stays stuck would never. So the display counts its threads before every request (enrollment, status, views), against the count before its first request. While 4 or more are left over (`SG_RESOLVER_LEFTOVER_MAX`), it makes no request: each ends at once as "no network", the status goes stale and the screen says the hub cannot be reached, which is true while lookups hang. The journal says so once when this begins and once when it ends. The display therefore never has more than 4 threads beside its own (the main thread and the network thread), the one of a request that is out included, whatever the resolver does. Without `/proc` (not Linux) the count cannot be read and there is no such ceiling.
- Observed with the resolver's defaults (one name server, 2 tries of 5 seconds): 30 status and 30 views requests whose lookups were never answered, made back to back with no pause (denser than the device ever asks), left at most 2 threads beside the program's own, none once the resolver had given up, and the same resident memory after 20, 40 and 60 requests. With three silent name servers and 5 tries of 30 seconds, requests at the device's pace stopped after the fourth lookup left behind, and started again once the name was answered and the lookups ended.
- With an older libcurl, or one whose name lookup blocks, the status request works exactly as before: its 10 and 20 seconds bound connecting and the transfer, but a name lookup that never answers holds it until the C library's resolver gives up (about 10 seconds with its defaults, more with more name servers or longer timeouts). Such a display reads no hub views.
- `tests/silent_lookup_test.py build` checks all of this against a name server of its own (about 11 minutes). It needs root inside a container, or `sudo` without a password for a mount namespace of its own (`unshare -m`), so that the `resolv.conf` it writes is seen by nothing else; elsewhere it says SKIPPED on one line. CI runs it in a job of its own, where skipping fails.

## Cards from another machine

Closed until you open it at the device ([`spec/device.md`](../../spec/device.md), section 9.5).

1. At the device, hold for five seconds: the device's menu. Choose "Turn on cards from the network (now off)".
2. Choose "Add a sender". The screen shows a sender name, a secret of 32 hex digits and the device's address, once, until you choose "I wrote it down" or leave the menu alone for a minute. Write the secret into a file on the machine that will send, readable by you alone (`chmod 600`); it may be written as the screen shows it, with its spaces and on two lines.
3. On that machine, build `sg-card` (the board's build makes it: `cmake -S boards/linux -B build && cmake --build build --target sg-card`), or send the request of section 9.5 with any other program. Then:

```
sg-card --to 192.168.1.50 --sender k3m9x2pa --secret-file ~/.config/sg-card.secret \
        set claude --title Claude --value "62%" --bar 62
```

- While the door is open every screen of the device says so. What you chose is kept across restarts until you close the door in the same menu; the port itself is open only while the display is running and connected to the card service, so that an open door is always one a screen announces. A screen says the door is open only while the port is listening: when something else holds port 8765 the door is closed, the journal says why, and it stays closed until you open it again in the menu. "Remove senders" takes a sender's secret away.
- `sg-card --to` gives finding the device and connecting to it 5 seconds in all, however many addresses its name has and however slow the name lookup is, and the whole exchange 10; then it says so and exits 2.
- One secret for one machine: a sender's times only go up, so two machines sharing a secret refuse each other's requests.
- At most four senders. The secret is never given on a command line (other users of a machine can read command lines); it comes from the file, or from `$SG_CARD_SECRET`.
- `sg-card` says "not accepted (401)" for a wrong secret, an unknown sender, and clocks that differ by more than five minutes alike: the device does not say which. Both machines need a synchronised clock, and just after it starts the device believes nobody until its own is. With the door closed nothing answers at all, and `sg-card` says so.
- The installer sets up no firewall. The card service itself answers only addresses of a local network; if the device is on a network you do not trust, leave the door closed.
- Anyone on the same network can slow cards from the network down without a secret (section 9.5 says how far that goes); nobody can read anything through the door.
- The text of a card travels unencrypted and can be read on the network. The secret does not travel.
- The card service keeps the senders' secrets and the setting in `/var/lib/spacegoat-cards` (its own user, mode 0700). A change whose file was written but whose directory could not be synced holds for the running service and is not called saved: the journal says "not proven saved", and a power cut may bring the earlier state back. The display never stores a secret; it shows it once.
- The menu's other item, "Reset device", asks the same question the hold used to ask directly.
- Tried on a Raspberry Pi 3 from another machine, and on every change by `tests/cards_net_test.py`: a signed card is taken; a replayed one, a wrong secret, an unknown sender and anything that is not a request of section 9.5 get 401; the port is closed with no display connected; four silent connections do not keep a sender out.

## Your own number on the screen

A view is what stands on the status screen for its turn: a short name, one sentence, and one shape that the words sit beside ([`spec/device.md`](../../spec/device.md), section 10).
Every card is a view of its own, drawn in the owner's blue and never in the colours or with the face of a level.

The shapes, and what each is for:

| Shape | Its numbers | For |
|---|---|---|
| ring | a fill, 0 to 100 | one amount that runs out or fills up: a quota, a disk, a time |
| stream | a fill and a peak, 0 to 100 each | a flow, now and at its highest, as a share of a limit: traffic |
| horizon | none | words only: an agenda, an announcement |
| row | 1 to 9 steps, each done or not | steps in order: a build, a chain of backups |
| bodies | 1 to 6 things, each a name, a fill and a size (1 to 3) | a few things of one kind and how full each is: disks, servers |
| constellation | 2 to 7 nodes, each a name and a count (0 to 999) | a centre and the families joined to it |

Bodies and a constellation are drawn large, in the right half of the screen, with their names in a list under them: each name whole (a body's up to 16 letters, a node's up to 12), its number beside it, and a numbered mark in the colour of its body or node, the same mark that stands beside the body or node in the shape. On the 800x480 and 1024x768 screens long names make the list's letters smaller, never the shape.
A fill is always the used part: a sender whose number is what is left turns it round (100 minus it) before sending.
Which views take turns, in which order and for how long, is the `views =` line of "Cards" above; without one every card takes its turn.

**The two formats.** A card of the first format (`--title`, `--value`, `--note`, `--bar`) keeps working as it always did: it is drawn as a view whose eyebrow is the title, whose line is the value, and whose shape is a ring when it has a bar and a horizon when it has none.
A card of the second format names the parts of the view itself:

```
sg-card set quota --eyebrow Quota --line "*62%* of the week used" --more "Resets on Monday." \
        --figure 62%:used --ring 62 --ttl 3600
```

| Flag | What it is | Example |
|---|---|---|
| `--eyebrow TEXT` | the view's short name, 1 to 32 letters (required) | `--eyebrow Backups` |
| `--line TEXT` | the sentence, 1 to 48 letters (required). One part may stand between two `*` to be emphasised; the marks are not drawn and not counted, and a line cannot show a `*` as a character | `--line "Step 3 *failed*"` |
| `--more TEXT` | one or two sentences more, up to 96 letters; not shown on a small screen | `--more "Resets on Monday."` |
| `--figure VALUE:LABEL` | a number with its name, the value 1 to 8 letters and the label 1 to 12; again for each, at most 3. The last colon separates: `02:30:start` is the value `02:30` with the label `start`, and a label cannot hold a colon | `--figure 81%:web-1` |
| `--ring FILL` | the shape ring | `--ring 62` |
| `--stream FILL:PEAK` | the shape stream | `--stream 40:85` |
| `--horizon` | the shape horizon (takes no value) | `--horizon` |
| `--row STEPS` | the shape row, a string of `1` (done) and `0` (not) | `--row 1101` |
| `--body NAME:FILL[:SIZE]` | one body of the shape bodies, the size 1 when left out; again for each. Read from the right, so a name may hold colons; a name that ends in a colon and digits needs its size given | `--body web-1:81:2 --body web-2:40` |
| `--node NAME:COUNT` | one node of the shape constellation, the name 1 to 12 letters; again for each | `--node mail:3 --node web:0` |
| `--print` | write the body to standard output and send nothing | `sg-card set quota ... --print` |

- A card has exactly one shape, and the flags of the two formats are not mixed: `sg-card` refuses such a command before it sends anything (exit 64).
- Every text is checked before anything is sent, as the device would check it: valid UTF-8, no line break, tab or other control character, and its length in letters (a letter outside ASCII is still one letter). Quotes and backslashes are fine. The whole card is at most 1024 bytes, and a letter outside ASCII takes two to four of them, so a card that fills every part with such letters does not fit: `sg-card` says so and sends nothing (exit 1), naming the flag or the limit.
- `--ttl` and the network options (`--to`, `--sender`, `--secret-file`) are the same for both formats.

### A sender for any number

`tools/sg-send-number` (installed as `/usr/local/bin/sg-send-number` with the card service) runs a command, takes the first number it prints, and sends it as a card with `sg-card`:

```
sg-send-number <id> --eyebrow TEXT --line TEMPLATE [--of TOTAL] [--more TEXT] [--ttl SECONDS] -- COMMAND [ARGS...]
```

- With `--of TOTAL` the number becomes a share of TOTAL (rounded, and held to 0..100) and the card is a ring filled that much; without it the card is a horizon, and only its words carry the number.
- In the line and in `--more`, `{n}` is the number as the command printed it and `{p}` the share. A template with neither is sent as written.
- A number is digits with an optional point and more digits (`62`, `62.5`), and a minus sign right before the digits when that sign is not part of a word (`-7` is -7, `web-1` is 1). Separators of thousands are not understood: `1,234` is read as 1, so have the command print `1234`. A number in exponent form (`1.5e3`, `1E-9`, `2e+6`) is not read at all: nothing is sent and the script says why, rather than putting its first part on the screen. An `e` that does not start an exponent (`5 events`, `62errors`) is ordinary text.
- When `sg-card` cannot be found or run (`$SG_CARD`, or `sg-card` on the PATH), the command is not run at all. When that happens, or the command fails, prints no number, or prints one with more than 15 digits before its point, nothing is sent and the script exits 1 with one line saying why. Otherwise it exits as `sg-card` does.
- What the command prints is only searched for a number: it is never run, expanded or read as an option.
- `--to HOST[:PORT] --sender ID --secret-file FILE`, before the id, are handed to `sg-card` for a display on another machine (see "Cards from another machine").

For example, a quota. The command that prints how much of it you have used is yours to supply: this repository holds nothing that reads anyone's credentials or asks any service for them. Put it in `my-quota-used` (here it prints a line such as `used 62 of 100`), and every ten minutes, from a timer or `cron`:

```
sg-send-number quota --eyebrow Quota --line '*{p}%* of the week used' --of 100 --ttl 1200 -- my-quota-used
```

The card it sends is a ring filled 62, with the line "62% of the week used" and `62%` emphasised. A time to live a little longer than the interval keeps the card on between two runs, and lets it go when the command stops working.

- Not tried on a device yet: the second format through `sg-card` and `sg-send-number`. `tests/card_cli_test.sh` checks every body `sg-card` builds against the device's own reading of a card (the test program `card_check`), and `tests/send_number_test.sh` tries the script with a stand-in for `sg-card`, under `sh` and `dash`.

## A touch screen

A panel that says it is a screen (most capacitive ones, over USB or I2C) is taken as it is.
A resistive panel on SPI, such as the ADS7846 / XPT2046 of the common 5 inch HDMI displays, does not say so, and the program leaves alone what could be a touch pad; name it in `/etc/spacegoat/display.conf`:

```
touch = ADS7846 Touchscreen
touch_range = 200 3900 470 3895
```

`touch` is the device's name as `cat /proc/bus/input/devices` shows it.
`touch_range` is what the panel reports at the screen's left, right, top and bottom edges: the kernel gives the range of the panel's converter, not of the glass, and on the display this was tried with the vertical axis was off by about a tenth of the screen without it.
To find the four numbers, run `sudo evtest` on the device and touch the corners.
A panel mounted the other way round has its two numbers the other way round.
The display's own overlay goes in `/boot/firmware/config.txt` as its maker says (for the one above: `dtparam=spi=on` and `dtoverlay=ads7846,cs=1,penirq=25,...`).

- A touch counts where the finger leaves the glass; five seconds on the glass opens the device's menu, as holding the hold key does.
- Tried on a Raspberry Pi 4 with a 5 inch 800x480 HDMI display (ADS7846): the company question answered by touch, the menu opened by holding and its items chosen by touch.

## The setup network

For a device with no keyboard, with or without a cable: the device opens a short-lived WiFi network of its own, and a phone that joins it is shown one form for the name and password of the network the device should use ([`spec/device.md`](../../spec/device.md), section 5).
Optional, and it needs NetworkManager, hostapd, dnsmasq, `nft`, `iw` and polkit (on Raspberry Pi OS Bookworm: `sudo apt install hostapd`; the rest is there, and hostapd's own service stays off):

```
sudo sh deploy/install.sh https://hub.example --with-setup
sudo systemctl enable --now spacegoat-setup
sudo systemctl restart spacegoat-display
```

On a Raspberry Pi restart the machine once after the first install: see "The wireless driver" below.

1. At the device, hold for five seconds and choose "WiFi setup". (A device that starts with no cable and no saved WiFi opens it by itself, once, after it has seen for half a minute that it is on no network; a saved WiFi, from an earlier setup or from Raspberry Pi Imager, is waited for five minutes first.)
2. The screen shows the network's name, its password and a QR code. Join it with a phone: the form opens by itself, or at `http://10.97.83.1/`.
3. Enter the network's name and password. The device leaves its setup network and tries yours; its screen says how that went, and names the network it joined. If it could not join, nothing is saved, what was saved before is as it was, and the setup network comes back with a new password on the screen (join it again with the new one) and the form says so.

- It closes after fifteen minutes, when you choose "Cancel", when the network was joined, or when the display program stops (while a network is being tried, up to about two minutes, that is noticed only afterwards; the setup network is not reopened without a display).
- While it is open the device asks the hub service nothing and shows no status, cable or no cable. The radio is taken from NetworkManager for that time, so the WiFi the device was on is dropped, and comes back by itself afterwards.
- The setup network has the same name each time and a new password each time it opens, also when it comes back after a network that could not be joined. A phone that joined it once remembers the old password: forget the network on the phone before joining again, or the phone says it cannot join.

**Who does what.**

- `sg-setup` is a program of its own under its own user, not root. It decides when the network opens, serves the form, and has NetworkManager join and save the network you entered. A polkit rule gives its user leave for that. NetworkManager has no narrower leave than these: the one for saving is leave to change, delete and read any network saved on the machine, its password included, and the one for bringing networks up and down is leave to take the machine off its network. That is what a fault in `sg-setup` could reach, and why it is a program of its own that takes two form fields and nothing else.
- The access point itself is opened by a unit that runs as root, `spacegoat-setup-ap.service` (the script `deploy/setup-ap`): hostapd, addresses and name resolution for what joins, and a fence of packet rules. `sg-setup` may start and stop that one unit and no other; it hands it the network's name and password in a file only the two of them read (the unit reads it as a member of `sg-setup`'s group, not by a privilege that reads every file), and the unit reads it once, checks both again and takes nothing else from anywhere. That file is there for as long as the setup network is open and is removed when it closes. The unit is stopped when `sg-setup` stops, and `sg-setup` stops it when it starts, so a setup network is not left on the air by a service that was restarted; apart from that it ends by itself after seventeen minutes. If the access point ends by itself, `sg-setup` closes the setup network and the screen says so.
- The device's key, its configuration and the card service's secrets are hidden from both by their units.

**What is around the setup network.**

- A phone on it reaches the form, DNS and DHCP on the device and nothing else: not the cable the device may be plugged into, not the internet, not another port of the device. The rules are by interface, not by address, and they stand before anything is on the air; when the network closes the access point goes off the air first and the rules after. If the rules cannot be put up the network is not opened, and `sg-setup` serves nothing until the unit says they stand. When it closes the radio is also taken down by itself, whatever became of the access point.
- What a phone on it can still learn about the device: its hardware address and its link-local IPv6 address (address resolution is not packet traffic the rules see), and nothing that is served.
- A machine with two wireless interfaces: the setup network takes the first one the kernel names, which may be the one the device is on.
- Phones on it are kept from each other (`ap_isolate`). A program running on the device itself is not served the form.
- It announces WPA2-PSK and nothing else. NetworkManager's own access point is not used: it announces WPA2-PSK-SHA256 beside WPA2-PSK whatever its profile says, and on the radios this was tried on phones did not get through.
- Every name resolves to the device inside the setup network only (the unit's own dnsmasq, bound to that interface).
- No password is put on a command line: the setup network's own goes to hostapd in a file root alone reads, removed once hostapd has it; yours goes to NetworkManager in a file only the service's user reads, removed at once, every byte as you typed it. hostapd writes to the system's log which station came and whether it got through.
- A network whose name was not among those the device saw nearby when the setup network opened is joined, and saved, as a hidden network: the device asks for it by name, also later, wherever it is.
- The network you enter is saved by NetworkManager as `spacegoat-wifi`, once it was joined; the one a previous setup saved is removed after that. Networks saved by other means (Raspberry Pi Imager, `nmcli`) are left as they are, and NetworkManager goes on choosing among all of them. The names `spacegoat-wifi` and `spacegoat-wifi-new` are the setup's own: a profile of yours under either name is removed by it (`spacegoat-wifi` after the next network entered is joined, `spacegoat-wifi-new` whenever the setup service starts or stops). Give your own profiles other names.
- A network that offers WPA3 only (SAE, no WPA2) is not supported on this board yet: the try asks for WPA2 and is not joined. WPA2 and mixed WPA2/WPA3 networks are.
- The setup network is `10.97.83.1/24`, on channel 6. A device whose own network uses those addresses cannot use it.
- There is no TLS on the form: what you type is protected by the setup network's WPA2, whose password is on the device's screen. Someone who can see the screen and is in radio range can read it.

**The wireless driver.**
On the radios of the Raspberry Pi (driver `brcmfmac`) the firmware takes a joining phone's handshake on itself and gets it wrong for an access point: the phone associates and is gone within seconds.
The installer writes `/etc/modprobe.d/spacegoat-brcmfmac.conf` (`options brcmfmac feature_disable=0x82000`) when that driver is loaded or the machine is a Raspberry Pi, which turns that off; it takes effect when the driver is next loaded, so restart once.
The cost: with it the device may not be able to join a network that offers WPA3 only (WPA2 and mixed networks are not affected). A narrower value that keeps WPA3 was not tried.
Remove the file and restart to undo it; the setup network then opens, and a phone cannot join it.

- `install.sh` installs the setup network's files only when it is given `--with-setup`; give it again when you install a newer build; a setup service that is running is restarted on the new build (an open setup network closes). To remove it: `systemctl disable --now spacegoat-setup`, then delete `/usr/local/bin/sg-setup`, `/usr/local/lib/spacegoat/setup-ap`, the two units, `/etc/polkit-1/rules.d/49-spacegoat-setup.rules`, `/etc/modprobe.d/spacegoat-brcmfmac.conf` and the user `spacegoat-setup`.
- Tried on a Raspberry Pi 4 (BCM43455) with an iPhone, from the device's own touch screen: joined by QR, the form opened by itself, the network entered was joined, named on the screen and saved; and with a second device as a client: joined, an address, names resolving to the device, everything taken down afterwards. On a Raspberry Pi 3 (BCM43438) with a second device as a client: the same. An earlier version, with NetworkManager's access point, was tried on that Raspberry Pi 3 with an iPhone; this one was not yet tried there with a phone, and on neither with an Android phone.

## The updater

`sg-update` updates a device that runs a SpaceGoat image ([`../../images/`](../../images/README.md)) by the update contract ([`../../spec/update.md`](../../spec/update.md)).
One run does what is due and ends: `spacegoat-update.timer` starts it 20 seconds after every start (no random delay, one-second accuracy, so that the confirming status read comes well within even a 60-second trial time), `spacegoat-update-poll.timer` every 15 minutes, up to a minute late at random, and `spacegoat-update.path` starts it when the display writes the update hint.
It runs as its own user, `sg-update`, never as the display's.

What it needs from the image, and where the image gives it:

| Need | Where |
|---|---|
| Its state directory, `/data/spacegoat/update`, sg-update's, 0700, made with the data partition | `images/common/make-data.sh`; the unit requires the path |
| The device key and id, handed over by systemd (`LoadCredential=`) from the display's state on the data partition | `deploy/spacegoat-update.service` |
| RAUC with `activate-installed=false`, so that an install changes no boot target | `images/common/rootfs/etc/rauc/system.conf.in` |
| Only `sg-update` may call RAUC's `InstallBundle` and `Mark` | the image's bus policy for RAUC |
| Only `sg-update` may ask logind for a restart; every other user is refused, root aside | the image's polkit rule |
| The counter checked again by RAUC itself before any slot is written, and bound to the release judged: the updater writes the judged counter to `/run/spacegoat-update/installing` before each install | `install-check`, the image's pre-install handler; `src/update_rauc.c` |
| A trial that is never confirmed is ended from outside, without the bus or `/data` | `spacegoat-trial-watchdog.timer` and the model's `boot-trial` hook |
| One trial time for the updater and the watchdog | `build-rootfs.sh --trial-seconds` (the unit's `--trial-seconds` and the watchdog's first run, at 1.5 times it) |

The bundle it hands to RAUC is its own download, `<sha256>.part` in its state directory, mode 0600, still open: RAUC (as root) reads it by path.
The slot RAUC wrote is read back from RAUC's own record (`installed.count` and `installed.timestamp` before and after the install, `src/update_slots.c`), never taken to be "the slot that is not running"; an install after which no slot, more than one, or the running one shows a new record counts as failed.

Before pairing there is no device key: `LoadCredential=` alone would fail the unit for the missing file, so the unit names `-` as the default (`SetCredential=`), and the updater runs, applies the start-up rule, says it has no identity and asks nothing.
The QEMU test showed the unit failing at its credentials (status 243) without the default, and running cleanly with it.

**What the display can and cannot do to it.**
The display writes the hint, a counter in a file of its own runtime directory; the updater takes it as a hint only.
The file is 0640 whatever the display's umask; on an image its directory is `/run/spacegoat-hint`, setgid to the group `spacegoat-hint` that only the updater is given, so the updater can read it and no other user can (images/common: `tmpfiles.d/spacegoat-hint.conf`, the units' `image.conf`).
A status whose hint field is malformed, or there twice, leaves a hint already written as it is.
It can never cause an install: every install is judged by the release check under the release keys built into the updater, and RAUC checks the bundle's signature and counter again.
It can keep a release from confirming, by changing its own identity files (the updater signs as the device with them): the trial then runs out and the previous image starts.
That is a denial, not a takeover; the display could as well stop drawing.

**Two cases that cost one restart.**

- M1: the updater is killed after it stored that a restart is due and before the boot-target call. The next run asks for the restart; the device starts the same slot, and the start-up rule empties `trying` (no marker, `lastResult` `none`).
- M2: the boot-target call fails, and clearing the stored "restart due" fails too (the run ends as a fault). The next run asks for the restart in the same way, with the same result.

Neither installs, confirms or fails a release; each costs one restart that was not needed.

**A platform call whose reply is lost.**
RAUC may carry out a `Mark` whose answer never reaches the updater (a timeout, a dropped bus connection).
The updater then reads back what RAUC holds instead of guessing:

- the boot-target call: when `GetPrimary` names the new slot, the switch happened and the attempt goes on as if the call had answered (marker, restart). When RAUC answered with an error and does not name the new slot, the attempt is given up as section 5 of the contract says. When no answer came and RAUC does not name the new slot, `trying` stays, no marker is written (one could record a failed trial that never happened), and the device starts again: the start-up rule then finds the new image (it confirms as usual) or the old one and no marker (`trying` emptied, `lastResult` `none`).
- marking good: after a status answer the updater first writes `confirming <counter>` to its state directory (whole, as the other files), then asks RAUC to mark the slot good. Only a call that returns success counts: the mark is then rewritten as `marked-good <counter>` and `confirmed` is stored. A call with no answer is made again at the next turn within the trial time, without a new status answer; a refused one removes the mark, and only a new status answer leads to another call. A run stopped on the way goes on from the mark for the counter on trial: from `marked-good` it only stores `confirmed`; from `confirming` it calls mark-good again. The slot's `boot-status` is never read as proof: a boot path can read a fresh trial slot as good (RAUC's U-Boot and GRUB backends do). The mark is removed once `confirmed` is stored, and before every install.

A connection to the system bus that drops during a call (the bus daemon restarted, the connection reset) is opened again before the next call, once per drop, so that a moment without the bus does not fail every call left in the trial time. This is not covered by a test: neither the host tests nor the QEMU test drop the bus in the middle of a run.
When the session under `/run` cannot be written at all, an install whose boot-target step cannot go ahead still empties `trying` on the data partition, and the run ends as a fault.

At the end of the trial time the device starts again, so that the platform returns to the previous image. When the platform names the running slot as the next start (a mark-good that took effect with its answer lost, or a boot path that holds the trial slot), or cannot say, a plain restart could begin the same trial again, so the updater rolls back itself. First it writes `rolled-back <counter>` over the confirming mark (whole; if it cannot, nothing more happens in that run and `trying` and the marker stay). Then RAUC's `Mark good other`, `Mark active other` and `Mark bad booted`, all three made whatever an earlier one returned. Only when all three returned success, and the boot target (when it can be read) names another slot, does it keep `rolled_back` and "restart due" in the session, store `lastFailed` and ask for the restart; after it the start-up rule reports `rolled_back` from the record, which stays while the rolled-back image runs (a device found running it again rolls back again) and goes once another image runs. A rollback that does not go through is asked again after 10, 20, 40, 80 and 120 seconds; one that never does ends the run as a fault with no restart and nothing confirmed, and the bus-free trial watchdog is the last line. An image at or below `lastFailed` is never confirmed, a hand-flashed one included.
"Restart due" is kept in the session before `trying` is stored, so a run stopped between the two is followed by a restart (the start-up rule then empties `trying`), never by runs that find `trying` set on an image that is not on trial.
A report that is not acknowledged is tried once per run, and its body no longer counts as recorded: the hub service may have kept it, so the next due report sends the current values even when they equal the last body acknowledged.

`lastResult` is kept before the values it goes with, so a run stopped between the two decides the same again at its next run, and a report never carries values without their result.
The values gone in a boot whose start-up rule already ran are a fault, never a first start: a first start would set `confirmed` to the running image and could lower it.

## Known limits

- The device key is a plain file. A general Linux board has no hardware to protect it: whoever can read the disk can read the key. Revoking the device at the service is the remedy.
- Erasing a value removes its file; it does not overwrite the flash cells that held it.
- The state directory is not made by the program on a device: the service manager makes it when the service starts. Whether a missing directory stops the device depends on where it was: on a volume that the service manager mounts (fstab or a mount unit) whose mount failed, the service does not start; missing from the root file system, the service manager makes it empty and the device starts as a new one, with a new key, and has to be paired again (the old pairing stays on the hub until it is revoked). The two development runners make their own.
- `--ca FILE` (development) trusts that root instead of the system's roots, not beside them.
- The display has two buffers: a frame is drawn in the one that is not on the screen and shown when it is whole, by a page flip at the screen's next refresh. Drawing waits for that flip at most 100 ms. A screen that refuses a flip, or does not show one before the next frame is finished, is not asked again until the program restarts: frames then reach the buffer on the screen as they did with one buffer (every other one is drawn there, the rest are copied there when finished), and a change can be seen while it is drawn. A flip whose event has not come a second after it was asked for is given up on the same way, so a new question is still presented and can be answered. The log says which way frames are shown.
- Not tried on hardware yet: a touch screen other than the resistive ADS7846 panel of "A touch screen" (a capacitive multi-touch panel above all), a GPIO button, any board other than a Raspberry Pi 3 with an HDMI screen at 1024x768 and a Raspberry Pi 4 with a 5 inch 800x480 HDMI display. The sounds were seen to play on the sound devices but were not heard.
- An HDMI screen that is unplugged, or changes its resolution, while the program runs stays dark until the service is restarted.
- The program never sets the clock. It waits for the operating system to say the clock is synchronised.
