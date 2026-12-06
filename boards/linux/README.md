# Display device on Linux

The same display device as [`../m5stack-cores3/`](../m5stack-cores3/), for a Linux machine with a screen.
It runs on a Raspberry Pi's own screen as a service, in a desktop window, and without a display for tests.

What is here:

| Part | File |
|---|---|
| The screens, drawn with LVGL from the core's screen flow | `src/ui.c` |
| The loop: clock, random bytes, storage, the hub; one worker thread for requests | `src/app.c` |
| Storage: small files in one directory of the device's own user | `src/store.c` |
| The two signed requests, over libcurl | `src/hub.c` |
| The device itself: the machine's own screen, as a service | `src/main_drm.c`, `src/backend_drm.c` |
| Keyboards, a single button, touch screens | `src/input_evdev.c`; what a press means, by its length: `src/press.c` |
| The sounds | `src/tone_alsa.c` |
| Cards: the service that takes them, the command that sends them | `src/cards_daemon.c`, `src/card_cli.c` |
| The service unit, an example configuration, the installer | `deploy/` |
| A window on a desktop, for development | `src/main_sdl.c` |
| No display at all, for tests: inputs on standard input, frames as images | `src/main_headless.c` |

## Build

```
cmake -S . -B build && cmake --build build       # tests and the headless runner
./build/shots [out-dir]                          # every screen, four sizes, both languages; fails if one does not fit
./build/store_test
cmake -S . -B build-sdl -DSG_BACKEND=sdl && cmake --build build-sdl
./build-sdl/sg-display-sdl --state ~/.local/state/spacegoat-display --hub https://hub.example
```

Needs CMake, a C compiler, libcurl and, for the window, SDL2; LVGL's build files also ask for a C++ compiler, though nothing of it is used here.
On Debian and Raspberry Pi OS: `apt install gcc g++ make cmake libcurl4-openssl-dev`. LVGL is fetched at a pinned commit ([`third_party/`](third_party/README.md)).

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

Day to day:

| To | Do |
|---|---|
| See what it is doing | `journalctl -u spacegoat-display -f` (status codes and the ids of cards; never a pairing code, a device id, an answer or a card's text) |
| Change the hub, the language, the sound output | Edit `/etc/spacegoat/display.conf` (see `deploy/display.conf.example`), then `systemctl restart spacegoat-display`. The program refuses the file if anyone but root can write it |
| Pair again | On the device, when it says the connection was refused: "Pair again" |
| Erase the device | On the device: hold for five seconds, then choose "Yes, erase". Or stop the service and empty `/var/lib/spacegoat-display`. Either way, revoke the device at the service too |
| Get the console back | `systemctl disable --now spacegoat-display && systemctl start getty@tty1`, over SSH. The service takes the screen and the keyboards, so there is no key that switches to a console. Without SSH: add `systemd.mask=spacegoat-display.service` to the kernel command line (`/boot/firmware/cmdline.txt` on the card) and restart |
| After an upgrade of the operating system | Build and install again: the program is linked against the system's libcurl, libdrm and libasound |

What the unit does:

- The program runs as its own user without any capability. Its state directory (`/var/lib/spacegoat-display`, mode 0700) is made by the service manager when the service starts, never by the program.
- **It is not able to accept a connection.** The unit refuses the system calls that do it (`listen`, `accept`, `accept4`, and io_uring whole, which can do the same by another road); a program that makes one of them is killed by the kernel. This was tried on a Raspberry Pi 3 with a probe program that listens: it runs without the line and is killed with it. `SocketBindDeny=any` is set as well, but on that Pi's kernel it had no effect (it needs cgroup BPF). What this does not cover: a datagram sent to a port the program itself had opened to send from. Today it opens none except, briefly, for name lookups.
- **A loop that stops turning does not leave an old status on the screen.** The program watches its own loop from a second thread and makes the screen black after three seconds without a turn; the service manager restarts a program that has been silent for ten seconds (`WatchdogSec=10`). A program that is stopped whole from outside can only be caught by the second of these. Tried by stopping the program with SIGSTOP: restarted within 17 seconds, the pairing and the confirmation intact.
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
- **A touch screen** is one finger: a second finger on the glass makes the touch nothing. It is used as it reports: the program does not turn its coordinates. On a display that is rotated by the system, touches land in the wrong place; the keyboard and the button are not affected. Not tried on hardware.
- **Sound** goes to the system's default output; on a Raspberry Pi that is the headphone jack. `sound = <device>` in the configuration names another, with a name from `aplay -L` (on a Raspberry Pi 3 the HDMI screen is `default:CARD=vc4hdmi`). A sound that cannot be made within five seconds is not made later.

## Cards

Small things of your own beside the status ([`spec/device.md`](../../spec/device.md), section 9): a card has a title, a value, an optional note and bar, and a time to live.

```
sudo systemctl enable --now spacegoat-cards
sudo usermod -aG spacegoat-cards "$USER"     # then log in again
sg-card set claude --title Claude --value "62%" --note "resets 14:00" --bar 62 --ttl 900
sg-card clear claude
```

- `sg-card` exits 0 when the card service took the card, 1 when it was refused (it says why), 2 when the card service cannot be reached, 64 when the command was not used as it should be. Taken is not shown: a card comes up in its turn, and only while the status is calm.
- A card lives for `--ttl` seconds, from 60 to 86400; 900 when not given. Send it again under the same id before then to keep it on; there is no need to clear it first.
- From a service or a timer, give the unit `SupplementaryGroups=spacegoat-cards`; from a shell without logging in again, `sg spacegoat-cards -c 'sg-card ...'`.
- The card service (`sg-cards`) is a program of its own under its own user. It listens on no network port unless a person opened one at the device (see "Cards from another machine"), and then only on that one, for addresses of the local network; the device's key and configuration, at the paths the installer uses, are hidden from it by its unit. It can still reach other local sockets of the machine. It listens on two local sockets in `/run/spacegoat`: `cards.sock` for senders (members of the group `spacegoat-cards`), and `display.sock`, on which only the display's user is let in. The display connects to it; the display still listens to nothing.
- A card shows only while the status is calm, in turn with it (the status for 20 seconds, a card for 8). Any key or touch brings the status back. A card is never shown on a device that is not paired and confirmed.
- Whoever is in the group can put any text on the screen. A card looks different from the status (its own frame, a "Local card" label, no face), but its words are the sender's.
- When a card does not come up: the status is not calm, or the device is not paired and confirmed (then no card is shown, by rule); `spacegoat-cards` is not running; the sender is not in the group (`sg-card` says it cannot reach the socket); the display has not connected to the card service yet (it tries every five seconds). `journalctl -u spacegoat-cards -u spacegoat-display` says which: the display writes when it connects, and the id of each card as it comes up. It writes a card's id and never its text.
- If the display runs under another user than `spacegoat-display`, give that name to `sg-cards` as its second argument.
- Tried on a Raspberry Pi 3: two cards took turns as described; a key, a critical status and stopping the card service each brought the status back at once; a user outside the group was refused by the socket.

## Cards from another machine

Closed until you open it at the device ([`spec/device.md`](../../spec/device.md), section 9.5).

1. At the device, hold for five seconds: the device's menu. Choose "Turn on cards from the network (now off)".
2. Choose "Add a sender". The screen shows a sender name, a secret of 32 hex digits and the device's address, once, until you choose "I wrote it down" or leave the menu alone for a minute. Write the secret into a file on the machine that will send, readable by you alone (`chmod 600`); it may be written as the screen shows it, with its spaces and on two lines.
3. On that machine, build `sg-card` (the board's build makes it: `cmake -S boards/linux -B build && cmake --build build --target sg-card`), or send the request of section 9.5 with any other program. Then:

```
sg-card --to 192.168.1.50 --sender k3m9x2pa --secret-file ~/.config/sg-card.secret \
        set claude --title Claude --value "62%" --bar 62
```

- While the door is open every screen of the device says so. What you chose is kept across restarts until you close the door in the same menu; the port itself is open only while the display is running and connected to the card service, so that an open door is always one a screen announces. "Remove senders" takes a sender's secret away.
- One secret for one machine: a sender's times only go up, so two machines sharing a secret refuse each other's requests.
- At most four senders. The secret is never given on a command line (other users of a machine can read command lines); it comes from the file, or from `$SG_CARD_SECRET`.
- `sg-card` says "not accepted (401)" for a wrong secret, an unknown sender, and clocks that differ by more than five minutes alike: the device does not say which. Both machines need a synchronised clock, and just after it starts the device believes nobody until its own is. With the door closed nothing answers at all, and `sg-card` says so.
- The installer sets up no firewall. The card service itself answers only addresses of a local network; if the device is on a network you do not trust, leave the door closed.
- Anyone on the same network can slow cards from the network down without a secret (section 9.5 says how far that goes); nobody can read anything through the door.
- The text of a card travels unencrypted and can be read on the network. The secret does not travel.
- The card service keeps the senders' secrets and the setting in `/var/lib/spacegoat-cards` (its own user, mode 0700). The display never stores a secret; it shows it once.
- The menu's other item, "Reset device", asks the same question the hold used to ask directly.
- Tried on a Raspberry Pi 3 from another machine, and on every change by `tests/cards_net_test.py`: a signed card is taken; a replayed one, a wrong secret, an unknown sender and anything that is not a request of section 9.5 get 401; the port is closed with no display connected; four silent connections do not keep a sender out.

## Known limits

- The device key is a plain file. A general Linux board has no hardware to protect it: whoever can read the disk can read the key. Revoking the device at the service is the remedy.
- Erasing a value removes its file; it does not overwrite the flash cells that held it.
- The state directory is not made by the program on a device: the service manager makes it when the service starts. A directory that is missing (a volume that failed to mount) stops the device instead of turning it into a new one. The two development runners make their own.
- `--ca FILE` (development) trusts that root instead of the system's roots, not beside them.
- The display is drawn into one buffer without waiting for the screen's refresh: a change can be seen while it is drawn. For still screens that is nothing; it buys a loop that its own display cannot hold up.
- Not tried on hardware yet: a touch screen, a GPIO button, any board other than a Raspberry Pi 3 with an HDMI screen at 1024x768. The sounds were seen to play on the sound devices but were not heard.
- An HDMI screen that is unplugged, or changes its resolution, while the program runs stays dark until the service is restarted.
- The program never sets the clock. It waits for the operating system to say the clock is synchronised.
