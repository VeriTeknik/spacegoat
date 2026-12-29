<!-- SPDX-License-Identifier: AGPL-3.0-or-later -->
# DFRobot DFR1221

The display device firmware for the DFRobot DFR1221 (ESP32-S3, 16 MB flash, 8 MB octal PSRAM, a 360x360 round touch screen).
It is the thin layer around [`core/`](../../core/), as the [CoreS3 board](../m5stack-cores3/) is: storage, network, clock and the HTTPS client are the shared ESP32 platform layer ([`sg_esp`](../esp-common/sg_esp/), with the core as [`sg_core`](../esp-common/sg_core/)), and the screens are the ones every LVGL board shares ([`common/lvgl`](../common/lvgl/)), drawn in round mode: the screens take the whole circle, with letters sized by it, and every view is drawn as a dial in the same circle.

> **Status: development.**
> It runs the core's screen flow: it asks to be paired, reads the status and the hub views and turns them, and opens the setup network.
> On the test card it has opened its setup network (a phone joined it from the QR code and opened the form), joined the office network and reached the production hub over verified TLS.
> On 18.12.2026 (development build 653a387, production hub), with its fingerprint registered in the panel, it paired, read the status and the views (200 at every poll) and drew them as dials; a swipe turned the views, and the screen went dark after ten calm, untouched minutes and woke on a touch.
> It sends the tones to the board's I2S amplifier, but on the test card none was heard (see "Known limits"), and the screen goes dark as spec/device.md section 8.5 says, by the settings from the hub (never by default).
> **Do not hand a device with this firmware to anyone:** see "Known limits".

## Wiring

| Part | Pins |
|---|---|
| Panel, ST77916 on QSPI (SPI2, 40 MHz, 32-bit commands) | SCLK 9, D0-D3 11-14, CS 10, RESET 47 |
| Backlight, active high, PWM | 15 |
| Touch, CST816 family, I2C address 0x15, 100 kHz | SDA 7, SCL 8, RESET 40, IRQ 41 (not used: the loop polls) |
| Amplifier, I2S (MAX98357 in DFRobot's example), 16 kHz, 16 bits, both slots | BCLK 18, WS 16, DIN 17; enable most likely on 48 (driven high); no tone heard on the test card with 48 high or low (see "Known limits") |

The panel takes RGB565 with the high byte first, colours inverted, MADCTL 0.
Its init sequence is our own file, `main/panel_init_table.h`, converted from Arduino_GFX (see "Third-party code"): the default sequence of the `esp_lcd_st77916` driver draws this glass skewed and without its lower half.
Touch is read from register 0x02, five bytes: the number of fingers, then X and Y, 12 bits each, in panel pixels.

## The loop

`main/app_main.c` is the Linux board's turn (`boards/linux/src/app.c`, `sg_app_turn` and `draw_views`) without cards and without a menu of its own.
Touch is read every 20 ms and given its meaning by the shared press reading (`boards/common/lvgl/src/press.c`): a tap, a swipe that turns the views, and a 5-second hold that opens the setup network, as on the CoreS3.
A reading the touch controller does not answer says nothing about a finger that is down; under the finger that lit a dark screen it counts as neither up nor down (see "Ground, boot screen, sleep and tones").
The controller sleeps by itself when nothing touches it and then answers no reading, so while the screen is lit its auto-sleep is off (register 0xFE, DisAutoSleep, written non-zero and read back): a lift is then a reading that finds no finger, and a silence is a fault on the bus.
A start of the controller (the I2C bus and the device on it) that fails is tried again every 1.5 seconds until it works (`sg_touch_starter`), logged at the first failure of a run and at the start that ends it, so one failure at boot does not leave the device without touch until it restarts; once open, the controller is set up as the screen has it, and a finger already on the glass, which no reading saw come down, answers nothing until a reading finds the glass free (`sg_touch_opened`; also at the first start, where the controller's first answer finds the glass free when nobody touches it).
While the screen is dark the register is 0 again and the controller sleeps; a touch wakes it, its reading lights the screen, and that reading turns auto-sleep off again.
The setting is written at start, again on every wake and checked again every 10 seconds while lit (the controller may reset and lose it; any unanswered reading while lit forgets what was read back, so it is written again at the next answer), only on a turn whose reading the controller answered; a write or read-back that fails is logged (`touch controller: auto-sleep ... not confirmed`, at the first of a run and then once in a hundred) and tried again (`sg_touch_keeper`, `main/sleep_rule.h`).
A finger already on the glass when a question appears (the company, the reset) answers nothing on it: it came down on another screen (`sg_question_is_new` and `sg_turn_spend_finger` in `main/turn_rule.c`).

The loop never waits on the network.
The worker (`main/worker.c`) sends the hub requests and sets the clock on two FreeRTOS tasks of its own, on the second core:

- the hub lane runs the enrollment request, the status request and the clock, and the loop stops waiting for it `SG_HUB_LANE_BOUND_MS` (30 s) after it was handed out: the enrollment and status requests each have a 20-second budget (`SG_HUB_EXCHANGE_BUDGET_MS`, what the Linux board gives them) and the clock waits 15 seconds, with 10 seconds left for what a budget cannot cut (the name lookup, the secure channel's setup);
- the views lane runs the views request, and the loop stops waiting for it `SG_HUBVIEWS_TIMEOUT_S` (5 s) after it was handed out.

`sg_hub_views` bounds what it answers to those 5 seconds but not how long the call takes: a name lookup, a handshake or a peer that trickles its answer can hold it longer.
At the deadline the flow is told the request did not get through (on either lane) and goes on; whatever the late call brings back is dropped, and a new request on that lane is refused until it has returned.
No request is waited for without end (every flow job ends within a time the board sets): a hub that keeps a request open or trickles its answer no longer holds up the setup network, which waits for no request the loop still waits on, or an erase chosen on the reset question, which goes out once the flow's job is done.
The rule is `main/worker_lane.c`, without FreeRTOS, and `tests/worker_lane_test.c` checks it on the host.

A request that does not get through is tried again later, and the wait doubles each time, as on every board (the core's rule).
The enrollment request waits 10 seconds after the first failure, then 20, 40 and so on up to 5 minutes, and starts from 10 seconds again only after an answer the hub accepted (`core/src/sg_enroll.c`).
The views request does the same from 60 seconds up to 10 minutes, and starts again after an answer it read (`core/src/sg_flow.c`).
Each wait has up to a quarter of itself added at random.
A request the worker refuses, because the late one on its lane has not returned, counts as one that did not get through: its wait doubles like any other.

The setup network (`main/setup_net.c`) runs on a task of its own, the CoreS3 board's session with the screen taken out, and the loop draws how it stands as a menu (`main/setup_menu.c`): while it opens or is open, "Cancel" closes it and "Reset" asks the core's reset question (spec/device.md section 6), as the CoreS3's setup screen has its reset button.
The two stand side by side, so that the code keeps its 4 px squares, and "Reset" is on the left: where the reset question has its "cancel", so that a second tap on it erases nothing (spec/device.md section 8; shots checks every point of the button).
A finger already on the glass when the flow's screen comes back, or when a question appears, is spent whatever the time of its first reading: the loop has read it before it draws that screen.
What the loop does about it is one pure step, `main/turn_rule.c`, checked on the host by `tests/turn_rule_test.c`:

- The setup network has the screen, and the flow stands still, while it is asked for, while its task runs and while its outcome is said: after "Cancel" the screen says it is closing, without the password or the code, until the task has closed the network, so that no step of the flow (an erase among them) meets the task's own use of storage.
- A form sent just before "Cancel" is not tried and its network not saved: the task looks again after its 1.5 s pause and stops. A "Cancel" that comes after the network is already being tried is refused, and the screen says it is being tried.
- The reset question is asked once the task has ended; the development image's `SG_DEV_KEEP_NVS` still refuses the erase it leads to.
- A session whose task cannot be made says so once ("could not be opened", with an item that takes the note away) and is not tried again until it is asked for again.
- A session that ends on a fault (storage or the random generator) stops the device in the same turn, before the flow is stepped; "stopped", from a start fault or from this, plays the error tone once.

It opens by itself when no network is saved, or when no saved one comes up within five minutes of starting (spec/device.md section 5).
The last five networks joined are saved (`../esp-common/sg_esp/known_networks.h`): a device carried to another place and back joins the one it finds, without the form.
They are tried in turn, the last used first; a sixth takes the place of the one used longest ago.
A network the device found by itself counts as used once it has held for 60 seconds.

### Ground, boot screen, sleep and tones

Beneath every screen, on LVGL's bottom layer, is the dial's ground (`main/dial.c`): a radial gradient from 0x061017 at the centre to 0x19343c at the edge and two thin arcs at radius 135, after Maylo Quota Dial's boot splash (see "Third-party code").
It is a 360x360 RGB565 image in PSRAM (253 KB), built once; when there is no PSRAM for it, the plain black ground stays and the log says so.
Its colours are none of spec/device.md section 10.3's: they say how things stand, the ground says nothing.
Under the screens the arcs keep 40% of their colour, so that a line of text that crosses them stays readable; the boot screen shows them whole.
While a view is up the ground is drawn without its arcs (`sg_dial_views`), because the view draws its own gauge there.

### Views

Every view, the status and the hub's, is a dial after Maylo Quota Dial's (`boards/common/lvgl/src/view_draw.c`, "a round display: the dial"; see "Third-party code"): ticks around the edge, a gauge with its gap at the foot, the view's title in capitals, its number in seven-segment digits when it has one of up to four digits, its line under it, bars for disks and nodes, and a pill for each view of the turn.
The colours are spec/device.md section 10.3's: the gauge is the view's tone, amber from 75 and red from 90 unless the view is calm, a local view blue only; the status dot stands in the circle's upper left quarter and the status says its level in words.
Nothing else is on a view: the company is left out, and the figures (or else the "more" line) show only as one small line, when they fit on it and the line under the number does not already say the view.
Every view shows a small "!" in a ring across from the dot (`sg_view_set_dev_mark`) and nothing more, because no build of this firmware encrypts its storage yet (see "Known limits"); the sentence it stands for ("storage not encrypted") is said in full on the board's other screens, the setup network's menu among them.
A notice of spec/device.md section 9.5 never shows on this board, which takes no cards; on a dial that shows two, they stand under the dot's row and push the title and the number down, in smaller letters, and a list too long for its room goes into two columns.

At start the boot screen stands for 950 ms (Maylo's): "SpaceGoat" in the display face and, under it, the image's version (`esp_app_get_description()`, from `git describe` when the build sees the repository).
It is the first frame sent: the backlight comes on with it.

The screen goes dark (backlight 0, 155 when lit; `CONFIG_SG_BACKLIGHT_LEVEL`) by spec/device.md section 8.5, under the settings from the hub (7.8): only while the status is calm, and not while the frame of a fresh alert, the pairing code, the setup network or a question (the company, the reset) is up.
Outside the quiet time it goes dark only when a period (`screenOff`: 300, 600 or 1800 seconds) is chosen, that long after the later of the last touch and the moment the screen became calm; by default (`screenOff` 0) it never does.
In the quiet time it goes dark 30 seconds after the last touch, and at once when nothing touched it since the start.
When it is dark is the core's rule (`sg_dark`, `core/src/sg_dark.c`), not this board's: the board gives it whether the screen is calm, when each touch began and the settings the flow holds (`sg_flow_settings`).
A change of settings and a new calm answer start no count again.
The board's own part (which screens are calm, the waking touch, the backlight and the panel wait, the touch controller kept awake) is one pure step, `main/sleep_rule.c`; the loop only gives it the facts, the readings, the settings and the time, and sets the backlight as it says.
`tests/sleep_rule_test.c` runs that step on the host as the loop does, through the shared press reading: a waking tap, swipe or six-second hold gives no input, the next touch acts, and a level that leaves calm lights the screen the same turn, without a touch.
It also runs the settings: 0 stays lit for hours, a 300 second period, the quiet time's 30 seconds, the end of the quiet time lighting the screen, and a change of settings that starts no count again.
It also runs a model of the controller that sleeps by itself unless kept awake: taps whose lifts it would never report, then a five-second hold that opens the setup network; a dark screen woken by a touch; a finger held through a bus fault while an alert comes in, which answers nothing; a controller reset that loses 0xFE; and two opposite swipes around a lift it never reported, which are no tap.
A press the controller did not answer for, even once, does nothing: a reading it does not answer, under the waking touch or any other, ends that press with no input, and until a reading finds the glass free the finger read again does nothing either (no tap, no swipe, no hold). A reading that finds no finger always ends that, so nothing locks out; no time decides any of it.
The touch that lights a dark screen does nothing else, from the moment it comes down until it lifts: not a tap, not a swipe, not a part of the five-second hold.
The flow and the screen go on while it is dark.

The tones (spec/device.md section 7.6) are the CoreS3 board's, note for note (`sg_ui_tone`), as sine waves on the I2S amplifier (`main/tone.c`).
They play on a task of their own, whose stack is in PSRAM: the loop hands them over and goes on turning.
They play only while sound is on (spec/device.md 7.8: not in the quiet time, not with `sound` off), the flow's and the board's own (the "stopped" sound) alike, and `low` and `high` scale every note to about a third and twice the normal loudness.
The loop gives the tone task the loudness every turn: a change reaches the note that plays, and when sound goes off the sets waiting are dropped and the one playing stops at its next chunk (what the DMA buffers hold, at most 45 ms, still goes out).
The I2S DMA buffers are internal (3 x 240 frames, about 3 KB); the log says at start how much internal memory the driver, the queue and the task took.

### Memory

Internal memory is what runs out first: the radio, the setup network's web server, two secure channels and the draw buffers all need it.
Everything that may live in the 8 MB of PSRAM goes there (`sdkconfig.defaults`): every C library allocation tries PSRAM first, the radio's, the IP stack's and mbedTLS's buffers go there, and so do the large buffers marked with `EXT_RAM_BSS_ATTR` and the screen layer's two statics (`main/linker.lf`).
The two worker tasks have their stacks in PSRAM, so they must never reach the flash: every NVS read and write is the loop's or the setup task's, whose stacks stay internal.
The draw buffers (`main/panel.c`) and the radio's static receive buffers (held at 10) stay internal.
The device identity's long-lived copy (`app` in `main/app_main.c`) stays internal too, but secrets do pass through PSRAM: each signed request runs `sg_sign_request` on a worker stack, so the expanded secret scalar and the nonce sit there until they are wiped, and the secure channels' keys, the pairing code, the Wi-Fi passwords the radio keeps and the setup network's password and QR text are there as well.
RAM placement is not what protects the identity: flash encryption is off, so its seed is readable from NVS on the flash; the product image's protection is flash encryption together with NVS encryption.
The log says internal free memory and its largest block at start, once a minute, and before and after each setup session, with the setup task's stack left.

## Tests

From this directory:

```sh
cc -Wall -Wextra -Werror -I main tests/worker_lane_test.c main/worker_lane.c -o /tmp/worker_lane_test && /tmp/worker_lane_test
cc -std=c11 -Wall -Wextra -Werror -I main -I ../common/lvgl/src -I ../../core/include -I ../../core/third_party/monocypher tests/sleep_rule_test.c main/sleep_rule.c ../common/lvgl/src/press.c ../../core/src/*.c ../../core/third_party/monocypher/*.c -lm -o /tmp/sleep_rule_test && /tmp/sleep_rule_test
cc -std=c11 -Wall -Wextra -Werror -I main -I ../esp-common/sg_esp -I ../esp-common/sg_esp/tests/stubs -I ../common/lvgl/src -I ../../core/include -I ../../core/third_party/monocypher tests/turn_rule_test.c main/turn_rule.c main/worker_lane.c ../common/lvgl/src/press.c ../../core/src/*.c ../../core/third_party/monocypher/*.c -lm -o /tmp/turn_rule_test && /tmp/turn_rule_test
cc -std=c11 -Wall -Wextra -Werror -I tests/stubs -I main -I ../esp-common/sg_esp -I ../esp-common/sg_esp/tests/stubs -I ../../core/include -I ../../core/third_party/monocypher tests/setup_net_test.c main/setup_net.c ../esp-common/sg_esp/known_networks.c ../esp-common/sg_esp/wifi_list.c ../esp-common/sg_esp/wifi_pair.c ../../core/src/*.c ../../core/third_party/monocypher/*.c -lm -o /tmp/setup_net_test && /tmp/setup_net_test
```

CI runs all four, with these same commands, in the job "Board firmware (DFRobot DFR1221)" (`.github/workflows/ci.yml`).
The same job builds the product image and the development image, with the placeholder hub origin `https://hub.example.invalid` (`sdkconfig.ci`, written by the job), and checks that the development image fits `app0` (3584K).
Neither image is one to put on a device.
That every line of a round screen stays inside the circle is checked by `round_fit_test`, in the Linux board's job.

## Partition tables

| File | Used by | Layout |
|---|---|---|
| `partitions.csv` | The product image (`sdkconfig.defaults`) | As the CoreS3: `nvs` 0x9000 24K, `nvs_keys` 0xf000 4K, `otadata` 0x10000 8K, `phy_init` 0x12000 4K, `ota_0` 0x20000 6M, `ota_1` 0x620000 6M |
| `partitions-dev.csv` | The development image (`sdkconfig.dev`) | The development device's own table, entry for entry: `nvs` 0x9000 20K, `otadata` 0xe000 8K, `app0` 0x10000 3584K, `app1` 0x390000 3584K, `spiffs` 0x710000 5M, `model` 0xc10000 3968K, `coredump` 0xff0000 64K |

The development image runs on a device that keeps its own bootloader, partition table and NVS: only its first application slot, `app0` at 0x10000, is written.
`partitions-dev.csv` exists so that the image is checked against that slot (it must stay under 3584K) and so that the build's table, decoded with `gen_esp32part.py`, can be compared with the one read from the device.
It is never written to the device.

## Build

ESP-IDF v5.5.6 (pinned in `main/idf_component.yml`, with `espressif/esp_lcd_st77916` 2.0.2).
LVGL is downloaded when the project is configured, as the archive of the commit every LVGL board builds, and checked against its digest (`components/lvgl/CMakeLists.txt`, [`common/lvgl/cmake/lvgl-pin.cmake`](../common/lvgl/cmake/lvgl-pin.cmake)).

`CONFIG_SG_HUB_URL` has no default and the build stops without it (as on the CoreS3).
Keep it in an ignored file, e.g. `sdkconfig.prod.local` (every `*.local` here is ignored):

```sh
printf 'CONFIG_SG_HUB_URL="https://veriteknik.com"\n' > sdkconfig.prod.local
```

The product image, with its own partition table:

```sh
. $IDF_PATH/export.sh
idf.py -B build-prod -D SDKCONFIG=build-prod/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.prod.local" build
```

### Development image

`sdkconfig.dev` selects `partitions-dev.csv`, the flash settings of the device's own bootloader and application (DIO, 80 MHz, 16 MB), and `SG_DEV_KEEP_NVS`: the firmware opens its own NVS namespace beside whatever else the partition holds and never erases the partition.
It also turns off `ESP_PHY_CALIBRATION_AND_DATA_STORAGE`: with it on, the radio layer writes calibration data to a namespace of its own (`phy`), outside ours, whenever the stored data is missing or fails its check.
The radio calibrates in full at every start instead.
It also turns on `SG_DEV_INPUT_TRACE` (`main/Kconfig.projbuild`): lines starting with `trace:` follow a finger from the controller to the setup session.
They say when a finger comes down and lifts, each touch reading that fails while it is down, each input the queue drops, each input a turn takes and where it goes, and each change in how the setup session stands.
They carry kinds, positions, phases and times, never a password or a network's name.
The product configuration leaves the option off.
Two more options of the same menu are for the speaker, which was not heard on the test card with either level (see "Known limits"): `SG_DEV_BOOT_TONE` (on in `sdkconfig.dev`) plays the ready tone at every start, and the choice `SG_DEV_AMP_ENABLE` drives GPIO48 high (the default) or low.
A build without them, the product's, plays no tone at start and drives GPIO48 high.
A partition it cannot read without erasing it stops the device with a storage fault ("storage cannot be read without erasing it, and this build keeps NVS (SG_DEV_KEEP_NVS): stopped" on the console); one it can read is opened ("store opened, NVS kept").

The boot screen shows the image's version, which the build takes from `git describe`.
In a git worktree, `.git` is a file that points into the main repository's `.git` directory.
A build in a container must therefore mount the main repository's `.git` at its own path as well as the worktree; without it the build cannot read the repository, and the boot screen shows "1".

Build it in its own build directory and sdkconfig, and check the result before writing anything:

```sh
idf.py -B build-dev -D SDKCONFIG=build-dev/sdkconfig -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.dev;sdkconfig.prod.local" build
grep -qx 'CONFIG_SG_DEV_KEEP_NVS=y' build-dev/sdkconfig && grep -qx '# CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE is not set' build-dev/sdkconfig && grep -qx 'CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions-dev.csv"' build-dev/sdkconfig && echo keep-nvs on, no phy calibration stored, device table
```

A fragment only fills an sdkconfig that does not exist yet: added to a build directory whose sdkconfig was already written, it changes nothing, and the option stays off.
Do not write the image when the check prints nothing.

### Writing only the application slot

**Never use `idf.py flash` for the development image**: it writes the bootloader, the partition table and the OTA data as well.
Write the application alone, at 0x10000, after the device's backups have been checked against their digests:

```sh
esptool --chip esp32s3 --port <port> write-flash 0x10000 build-dev/spacegoat_dfr1221.bin
```

The device's OTA data selects `app0`, so it starts the new image; writing its own application back to 0x10000 restores it.

### Rules for the development device

The development device is Uğur's (the author of Maylo Quota Dial), and its own program and settings must survive every step.

- Verify the backups first: before anything is written, the device's flash has been read out and each backup checked against its digest.
- Write only the application slot, `app0` at 0x10000, with the command above.
- The development build keeps NVS: it is built with `sdkconfig.dev` (`CONFIG_SG_DEV_KEEP_NVS`, `partitions-dev.csv`), and the check above has printed its line.
- Never run `espefuse`, `idf.py efuse-*`, a build with `SG_SECURE_STORAGE=y`, or an erase of the whole flash (`erase-flash`).
  An eFuse cannot be written back, and an erase takes the device's own program and settings with it.
- NVS backups never leave the owner's machine: they hold Wi-Fi passwords.
- The product's protection is flash encryption together with NVS encryption.
  Neither is enabled in this image, so everything in NVS, the device key's seed included, is plain text in flash.

## Known limits

- Storage is not encrypted: flash encryption and NVS encryption are both off, so the device key's seed and the saved networks' passwords are plain text in flash, readable by anyone with a USB cable (see "Memory").
- This board takes no cards (spec/device.md section 9.3): it runs no second program to take them from senders, and its views are the status and the hub's.
- Five networks are saved; one goes only when a sixth takes its place or at a reset: there is no list of them on the screen to remove one from.
- The storage-fault text is still worded for the Linux board, because the shared screen layer (`boards/common/lvgl/src/ui.c`) uses `SG_T_STORAGE_FAULT_HOST`: it asks the reader to check a storage directory and its owner, which this board does not have.
  The reset question names what goes, the saved networks included (`sg_ui_set_reset_erases_network`).
- There is no software update: the product table has two application slots for it, but the contract's `esp-app` updater is not written.
- Tones (spec/device.md section 7.6): on the test card (17-18.12.2026) the ready tone played at start (`SG_DEV_BOOT_TONE`) was not heard, with GPIO48 driven high and, in a second build, driven low.
  Until that changes, the tones need an external speaker, or are silent on this board.
  It is not known whether a speaker is fitted: only that nothing was heard.
  The one suspect not yet tried is the I2S slot layout (`main/tone.c` sends the same sample in both slots of a 16-bit stereo frame).
  The tone code stays as it is.

## Third-party code

| Part | Where | Version | Licence |
|---|---|---|---|
| Arduino_GFX, the `st77916_150_init_operations` table | `main/panel_init_table.h`, converted to the driver's command list (only the form changed; the file says how) | `src/display/Arduino_ST77916.h` at commit `6c7e342f44273a3c9a3adc853a87b476effda6e2` | BSD (the full notice is in the file) |
| `espressif/esp_lcd_st77916` | fetched by the component manager (`main/idf_component.yml`, `dependencies.lock`) | 2.0.2 | Apache-2.0 |
| `espressif/cmake_utilities` | fetched by the component manager as a dependency of `esp_lcd_st77916` (`dependencies.lock`) | 0.5.3 | Apache-2.0 |
| LVGL and the fonts | [`common/lvgl/README.md`](../common/lvgl/README.md) | | |
| Maylo Quota Dial, the boot splash (`MayloQuotaDial/BootSplash.h`, with `Dial::arc`, `Dial::mix`, `Dial::c565` and `radialBackground`) | `main/dial.c`, written again in C: the gradient's palette, the arcs and the splash's 950 ms (the file says what changed); the views' dial is the shared [`common/lvgl`](../common/lvgl/README.md)'s | [github.com/ugurozer84/maylo-quota-dial](https://github.com/ugurozer84/maylo-quota-dial) at commit `3a343806e9a5f0f25efc2dac14e2f3312fd32a8b` | MIT (the full notice is in the file) |
