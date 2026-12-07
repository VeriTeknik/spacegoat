# Linux images

A Linux display device runs an image of its own: a read-only root in two slots, A and B, and a data partition that an update never touches.
The whole image, the operating system and the SpaceGoat programs alike, is replaced by an update.
An update is a RAUC bundle signed for the image's keyring, offered by the hub service under a release manifest signed with the release keys ([`../spec/update.md`](../spec/update.md)), and installed by the updater `sg-update` ([`../boards/linux/`](../boards/linux/README.md#the-updater)).
A device starts a new image once, on trial; the image stays only when it reaches its hub service.

Every model shares the common layer here and adds its kernel, its boot path and its partition table.

| Model | Boot path | Recipe |
|---|---|---|
| `qemu-test` | the test harness (an aarch64 `virt` machine, no board firmware) | [`qemu-test/`](qemu-test/) |
| `rpi-display`, `rpi3-display`, `getac-t800` | tryboot, U-Boot, GRUB | not yet |

## What is here

| Part | File |
|---|---|
| The Debian snapshot every image is built from | [`common/snapshot`](common/snapshot) |
| The packages of the common layer | [`common/packages`](common/packages) |
| The root file system builder | [`common/build-rootfs.sh`](common/build-rootfs.sh), run inside the new root: [`common/customize.sh`](common/customize.sh) |
| What the common layer puts in the root | [`common/rootfs/`](common/rootfs/) |
| The data partition as a device is first written | [`common/make-data.sh`](common/make-data.sh) |
| The TEST bundle keys | [`common/test-bundle-keys.sh`](common/test-bundle-keys.sh) |
| Tests that need no image | [`common/tests/`](common/tests/) |
| The QEMU test image and its harness | [`qemu-test/`](qemu-test/) |

## The layout

A disk holds, in a model's own partition table:

| Partition | What | Written by |
|---|---|---|
| boot path | the board's firmware or loader and its record of which slot to start (`bootstate` in the QEMU test) | the recipe; the record by RAUC through the model's boot path |
| `boot-a`, `boot-b` | a slot's kernel, initrd and the part of the command line that belongs to its root: `sg.verity=<offset>:<root hash>` | RAUC, with its slot |
| `root-a`, `root-b` | the root file system (squashfs), then its dm-verity hash tree from `<offset>` | RAUC |
| `data` | what an update never touches | the recipe, once (`make-data.sh`); then the device |

The root is opened only through dm-verity ([`common/rootfs/usr/share/initramfs-tools/scripts/local-top/spacegoat-verity`](common/rootfs/usr/share/initramfs-tools/scripts/local-top/spacegoat-verity)).
The boot path passes the slot's root partition (`sg.root=PARTLABEL=root-a`), its bootname for RAUC (`rauc.slot=A`), and the slot's own `sg.verity=` from its boot partition.
A block of the root whose hash does not match restarts the device (`restart-on-corruption`); nothing runs from it.
The root hash comes from the boot partition, which nothing signs yet: a later signed-boot step signs a slot's boot partition (`boot.img`) and the chain then reaches the root.

`/var` is the root's `/var` with a layer in memory over it, gone at the next start.
What lasts is on the data partition:

| On `/data` | Owner, mode | Seen as |
|---|---|---|
| `spacegoat/update/` | `sg-update`, 0700 | the updater's state (`confirmed trying lastFailed`), marker, session and download |
| `spacegoat-display/` | `spacegoat-display`, 0700 | `/var/lib/spacegoat-display`: the device key and pairing (a bind mount) |
| `spacegoat/display.conf` | root, 0644 | `/etc/spacegoat/display.conf` (a bind mount, when the file is there) |
| `rauc/` | root, 0700 | RAUC's record of what it wrote (`data-directory`) |
| `NetworkManager/system-connections/` | root, 0700 | `/etc/NetworkManager/system-connections`, on a model with NetworkManager |

The two users have fixed ids, 850 (`sg-update`) and 851 (`spacegoat-display`), because the data partition is made with files they own before the image ever starts.
No unit makes these directories.
A data partition that does not mount stops what needs it (the updater and the display require their paths) and nothing else: a slot on trial whose data partition failed is still left by the trial watchdog.

The image says what it is in `/etc/spacegoat/image` on the verified root: `family=`, `model=`, `counter=`, `version=`.

## RAUC

[`common/rootfs/etc/rauc/system.conf.in`](common/rootfs/etc/rauc/system.conf.in) becomes `/etc/rauc/system.conf` with the model's name, boot path and slots:

- `compatible` is the model's name: a bundle for another model is refused (spec section 10).
- Verity bundles only (`bundle-formats=-plain`).
- `activate-installed=false`: an install writes the other slot and changes no boot target. `sg-update` changes the boot target itself, after it has stored `trying`.
- `data-directory=/data/rauc`: RAUC's record of what it wrote, from which the updater reads back the slot an install wrote.
- `pre-install=/usr/lib/spacegoat/install-check`: the image's own counter check, below.
- The keyring is `/etc/rauc/<the keyring's file name>`, checked for code signing.

Only the updater's user may write a slot or change the boot target.
The image replaces the package's bus policy (which lets every user install) with [`common/rootfs/usr/share/dbus-1/system.d/de.pengutronix.rauc.conf`](common/rootfs/usr/share/dbus-1/system.d/de.pengutronix.rauc.conf): `InstallBundle` and `Mark` for `sg-update`, reading the slot status for anyone, nothing else for anyone, root included.
The package's file is set aside with `dpkg-divert`, not edited.
A polkit rule ([`common/rootfs/etc/polkit-1/rules.d/50-spacegoat-update.rules`](common/rootfs/etc/polkit-1/rules.d/50-spacegoat-update.rules)) lets `sg-update`, and no other user without a session, ask logind for a restart.

### install-check

[`common/rootfs/usr/lib/spacegoat/install-check`](common/rootfs/usr/lib/spacegoat/install-check) runs before RAUC writes any slot, as a handler of the image's `system.conf`, so a bundle cannot leave it out.
It lets a bundle through only when:

- its `[meta.spacegoat] counter=` (signed with the bundle) is a counter of spec section 2;
- that counter equals the counter the bundle's own image embeds (`etc/spacegoat/image` in `rootfs.img`);
- it is above the device's `confirmed` and above its `lastFailed` when one is stored (`/data/spacegoat/update/state`).

Anything it cannot read refuses: a missing or malformed state file, a bundle without the counter or without the image.
A refusal exits 10 with one line, which RAUC reports.
The updater has judged the release before (spec section 4); this is the second look, so that a bundle the updater did not judge cannot roll the device back.

### A bundle

A bundle carries the slot's two images and the counter:

```
[update]
compatible=<model>
version=<version>

[bundle]
format=verity

[meta.spacegoat]
counter=<counter>

[image.rootfs]
filename=rootfs.img

[image.boot]
filename=boot.img
```

The manifest's `artifact.sha256` and `artifact.size` are the bundle file's (spec section 2).

## The trial

`sg-update` stores `trying`, makes the new slot the boot target for one trial start (`Mark active`), writes its marker and asks for a restart.
The boot path starts the trial slot once; a start that does not mark it good returns to the previous slot.
The updater marks the slot good when it confirms (spec section 5).

When the new image's updater never runs, or never confirms, something outside it must end the trial: `spacegoat-trial-watchdog.timer` runs 15 minutes after every start (the updater's trial time is 600 s) and, when the root slot the device started from is still not marked good in RAUC's view of the boot path, starts the device again, so that the boot path starts the previous image.
It leaves a good slot alone, every time.
It reads RAUC, never the data partition.
When RAUC cannot answer, or gives a boot status that is neither `good` nor `bad`, it does nothing but say so: restarting then would restart a good slot at every start for as long as RAUC cannot answer (the QEMU test met exactly that, when the bus policy refused a status call the watchdog makes). A trial in that state is still left at the next start, since the boot path starts a trial slot once, and a hang by the hardware watchdog.
`rauc-mark-good.service` is masked: a mark at every start would end every trial at once.
The hardware watchdog, where the board has one, is armed by systemd (30 s) for a kernel or service manager that hangs.

A model's boot path must give what the QEMU test's does: a slot made the boot target that is not the good one is started once; a good slot is started at every start without anything marking it again.
The boot paths of `rpi-display`, `rpi3-display` and `getac-t800` are their own tasks.

## How to build

On a Debian trixie machine or container, as root (mmdebstrap's root mode), with the network to `snapshot.debian.org`:

```
apt install mmdebstrap squashfs-tools cryptsetup-bin openssl python3 ca-certificates
sh images/common/build-rootfs.sh --out out --model <model> --counter <n> --version <x.y.z> \
  --bootloader <rauc bootloader> --slots <slots.conf> --keyring <keyring.pem> \
  [--handlers <file>] [--programs <dir>] [--overlay <dir>] [--packages <kernel,...>] [--production]
```

It writes `rootfs.img` (the root, then its hash tree), `verity.env` (`ROOT_HASH`, `HASH_OFFSET`), the kernel and initrd the root carries, `image` and `packages.txt`.
`sh images/common/make-data.sh data.img 256M` makes the data partition.

A build from these files is a TEST build unless it says `--production`, and says so.
`--production` refuses:

- a keyring whose file name starts with `test-`, or that holds a certificate whose subject starts with `test-` (the test keyring is `test-keyring.pem`, subject `test-spacegoat-bundle-keyring`);
- an `sg-update` that embeds the published test release keys (`test-release-primary`, `test-release-backup`, [`../boards/linux/release-keys/test.keys`](../boards/linux/release-keys/test.keys)), or none at all.

`sh images/common/tests/production_refusal_test.sh` checks both without building anything.

### The TEST bundle keys

[`common/test-bundle-keys.sh`](common/test-bundle-keys.sh) makes `test-keyring.pem`, `test-signer.pem` and `test-signer.key` from the published test key bytes of [`../spec/README.md`](../spec/README.md) (0 to 31 for the keyring, 32 to 63 for the signer), each taken as a P-256 private key.
Their private bytes are public: an image that trusts them installs whatever anyone signs with them.
They are for test images only.
They are P-256, not Ed25519, because RAUC 1.13 cannot sign a bundle with an Ed25519 key.
Every field is fixed and the certificates are signed with deterministic ECDSA, so the same files come out on every run, and the keyring, which is part of the root, does not change the root's bytes.

### Same bytes twice

The same recipe and the same snapshot give the same `rootfs.img`, byte for byte, and so the same root hash.
`SOURCE_DATE_EPOCH` is the snapshot's time; mmdebstrap, the initramfs and mksquashfs follow it; the build removes what changes from one run to the next (package lists, logs, caches, the machine id); the dm-verity salt and id are made from the model and counter.
`sh images/common/tests/reproducible_test.sh` builds the common layer twice and compares; CI runs it.

## The QEMU test

[`qemu-test/`](qemu-test/) builds the model `qemu-test` (Debian's arm64 kernel, two slots, no board firmware) and starts it on an aarch64 `virt` machine.
RAUC's boot path there is [`qemu-test/rootfs/usr/lib/spacegoat/qemu-boot-backend`](qemu-test/rootfs/usr/lib/spacegoat/qemu-boot-backend) (`bootloader=custom`): one record on the partition `bootstate`, which the harness reads before each start as a board's boot path would.

```
sh images/qemu-test/build.sh work        # keys, sg-update and rauc_probe, three roots and bundles, the disk
python3 images/qemu-test/run.py work      # six starts; exit 0 when every check passed
```

Needs, besides the build's tools: `qemu-system-arm`, `rauc`, `mtools`, `dosfstools`, `fdisk`, `e2fsprogs`, cmake, a C compiler, `libcurl4-openssl-dev`, `libsystemd-dev`, `pkg-config`.
The guest runs sg-update's own RAUC binding (`rauc_probe`, [`../boards/linux/tests/rauc_probe.c`](../boards/linux/tests/rauc_probe.c)) as `sg-update` and as another user.
The starts:

1. Slot A: the verity root, the data partition and its binds, the fixed ids; the trial watchdog, run by hand, reads RAUC and leaves the good slot alone; the updater's unit runs and ends cleanly on a device that is not paired, storing its first state; another user's `InstallBundle`, `Install`, `Mark` and `rauc install` are refused by the bus, its restart request by polkit; a bundle of the counter the device runs is refused by install-check; bundle-2 (counter 2) is installed by the updater's call from a 0600 file of `sg-update`'s that is still open for writing, and the slot RAUC wrote is read back (`rootfs.1`); the install changes no boot target; the step stores `trying` and the marker as the updater does, the updater's `Mark active` changes the boot target; the updater asks for the restart.
2. Slot B on trial: counter 2, the data partition kept; nothing confirms, and the trial watchdog restarts the device.
3. Slot A again (B's one trial was used): the updater's start-up rule records the failed trial (`1 - 2`); bundle-2 is now refused by install-check (the counter that failed); bundle-3 installs, and the restart.
4. Slot B on trial with counter 3: the updater marks it good; the trial watchdog runs later and leaves it alone.
5. Slot B again, at the next start.
6. Slot A's root with one flipped byte: dm-verity reports the block and the start ends; nothing ran from it.

## The updater on the image

The updater and what it needs from the image are described in [`../boards/linux/README.md`](../boards/linux/README.md#the-updater).
Two things about it matter for the image as a whole:

- The display cannot cause an install. It writes the update hint, a counter the updater takes as a hint only; every install is judged by the release check under the release keys built into the updater, and RAUC checks the bundle's signature and counter again (install-check). The display can keep a release from confirming, by changing its own identity files, which the updater signs with: the trial then runs out and the previous image starts. That is a denial, not a takeover.
- Two cases cost one restart that was not needed, and nothing else. M1: the updater is killed after it stored that a restart is due and before the boot-target call. M2: the boot-target call fails, and clearing the stored "restart due" fails too. In both the next run asks for the restart, the device starts the same slot, and the start-up rule empties `trying` (no marker, `lastResult` `none`).

## Known limits

- Images are built with mmdebstrap from the pinned snapshot, not yet with rpi-image-gen: the Raspberry Pi recipes take this layer (its package list, `customize.sh` and `rootfs/`) into rpi-image-gen's layers.
- RAUC is 1.13 (Debian trixie, with the fix for CVE-2026-34155), not 1.15: the image takes the snapshot's package. Plain bundles, which that issue concerns, are refused anyway.
- The root hash is read from an unsigned boot partition until a model's signed boot signs it.
- The QEMU test's boot path is the harness; each model's real one is tried on its hardware.
- Not tried yet: a data partition that fails to mount (the trial watchdog should still run, since nothing it needs requires `/data`), and the `display.conf` bind mount with a real file.
