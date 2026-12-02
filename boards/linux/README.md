# Display device on Linux

The same display device as [`../m5stack-cores3/`](../m5stack-cores3/), for a Linux machine with a screen.
In progress: it runs on a desktop and without a display; it does not yet drive a real screen or real input devices.

What is here:

| Part | File |
|---|---|
| The screens, drawn with LVGL from the core's screen flow | `src/ui.c` |
| The loop: clock, random bytes, storage, the hub; one worker thread for requests | `src/app.c` |
| Storage: small files in one directory of the device's own user | `src/store.c` |
| The two signed requests, over libcurl | `src/hub.c` |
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

## Known limits

- The device key is a plain file. A general Linux board has no hardware to protect it: whoever can read the disk can read the key. Revoking the device at the service is the remedy.
- Erasing a value removes its file; it does not overwrite the flash cells that held it.
- The state directory is not made by the program on a device: it is made when the software is installed. A directory that is missing (a volume that failed to mount) stops the device instead of turning it into a new one. The two development runners make their own.
- `--ca FILE` (development) trusts that root instead of the system's roots, not beside them.
- The program never sets the clock. It waits for the operating system to say the clock is synchronised.
