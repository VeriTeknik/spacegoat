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

```
sudo apt install gcc g++ make cmake pkg-config libcurl4-openssl-dev libdrm-dev libasound2-dev
cmake -S . -B build-drm -DSG_BACKEND=drm -DCMAKE_BUILD_TYPE=Release && cmake --build build-drm
sudo sh deploy/install.sh https://hub.example
sudo systemctl enable --now spacegoat-display
```

The installer makes a system user that owns nothing but the device's state, puts the program in `/usr/local/bin`, writes `/etc/spacegoat/display.conf` and installs the unit.
The service takes the screen from the login prompt on tty1; `systemctl disable --now spacegoat-display && systemctl start getty@tty1` gives it back.
The first build fetches LVGL (about 110 MB) and takes some ten minutes on a Raspberry Pi 3.

What the unit does:

- The program runs as its own user without any capability. Its state directory (`/var/lib/spacegoat-display`, mode 0700) is made by the service manager, never by the program.
- **It cannot accept a connection.** `SystemCallFilter=~listen accept accept4` makes the kernel kill the program if it ever tries. This was tried on a Raspberry Pi 3 with a probe program under the same line. `SocketBindDeny=any` is set as well, but on that Pi's kernel it had no effect (it needs cgroup BPF); the first line is the guarantee.
- **A loop that hangs is restarted** (`WatchdogSec=20`): an old status does not stand on the screen. Tried by stopping the program with SIGSTOP; the pairing and the confirmation survive the restart.
- `ProtectClock` is not set: it would also forbid asking whether the clock is synchronised. The program cannot set the clock; it has no capability to.

Inputs, on any screen (section 8.1 of the device spec):

| Device | Move the focus | Choose | Tap | Hold |
|---|---|---|---|---|
| Keyboard | arrows, Tab | Enter | Space | F12 for 5 seconds |
| A single button | a short press | held for 1 second | a short press where there is nothing to choose | 5 seconds |
| Touch screen | | a touch on a button | a touch elsewhere | 5 seconds |

- Input devices are taken for the program alone, so a key does not also reach a console behind the screen. Devices that come and go are found within two seconds; what a device was holding when it went away was not pressed.
- A single button is a `gpio-keys` device. With the `gpio-key` overlay, give it a key code that means nothing to the system, for example `dtoverlay=gpio-key,gpio=17,keycode=28,label="sg-button"` in `config.txt`; the overlay's default key code is the power key and would shut the machine down.
- Sound goes to the system's default output; on a Raspberry Pi that is the headphone jack. `sound = default:CARD=vc4hdmi` in the configuration sends it to the HDMI screen.

## Known limits

- The device key is a plain file. A general Linux board has no hardware to protect it: whoever can read the disk can read the key. Revoking the device at the service is the remedy.
- Erasing a value removes its file; it does not overwrite the flash cells that held it.
- The state directory is not made by the program on a device: it is made when the software is installed. A directory that is missing (a volume that failed to mount) stops the device instead of turning it into a new one. The two development runners make their own.
- `--ca FILE` (development) trusts that root instead of the system's roots, not beside them.
- The display is drawn into one buffer without waiting for the screen's refresh: a change can be seen while it is drawn. For still screens that is nothing; it buys a loop that its own display cannot hold up.
- Not tried on hardware yet: a touch screen, a GPIO button, a physical keyboard (a virtual one was used), any board other than a Raspberry Pi 3 with an HDMI screen at 1024x768. The sounds were seen to play on the sound devices but were not heard.
- The program never sets the clock. It waits for the operating system to say the clock is synchronised.
