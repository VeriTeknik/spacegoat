#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The QEMU test image of the common layer (images/README.md, "The QEMU test"): the model `qemu-test` on an aarch64
# `virt` machine, no board firmware. Builds, under <work>:
#   keys/         the TEST bundle keys (../common/test-bundle-keys.sh)
#   programs/     sg-update (built with the published test release keys) and rauc_probe
#   a/, b/, c/    the roots of counters 1 (slot A as written), 2 and 3
#   bundle-1.raucb, bundle-2.raucb, bundle-3.raucb  a bundle of each counter
#   disk.img      bootstate, boot-a, boot-b, root-a, root-b, data; slot A written, slot B empty
#
#   build.sh <work>
# Needs root, the tools of ../common/build-rootfs.sh, cmake, a C compiler, libcurl and libsystemd headers, rauc,
# mtools, dosfstools, fdisk.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
work=${1:?usage: build.sh <work>}
mkdir -p "$work"
work=$(cd "$work" && pwd)
. "$repo/images/common/snapshot"
SOURCE_DATE_EPOCH=$(date -u -d "$(echo "$SNAPSHOT" | sed -E 's/^(....)(..)(..)T(..)(..)(..)Z$/\1-\2-\3T\4:\5:\6Z/')" +%s)
export SOURCE_DATE_EPOCH

sh "$repo/images/common/test-bundle-keys.sh" "$work/keys"

# The programs are built every time (an incremental build: quick when nothing changed), so that the image never
# carries an sg-update or rauc_probe older than the tree.
cmake -S "$repo/boards/linux" -B "$work/cmake" -DCMAKE_BUILD_TYPE=Release \
  -DSG_RELEASE_KEYS="$repo/boards/linux/release-keys/test.keys" -DCMAKE_C_FLAGS="-ffile-prefix-map=$repo=." >/dev/null
cmake --build "$work/cmake" -j"$(nproc)" --target sg-update rauc_probe >/dev/null
mkdir -p "$work/programs"
cp "$work/cmake/sg-update" "$work/cmake/rauc_probe" "$work/programs/"

# What a root is made from: the programs, the common layer, this model's files, the units, the keyring, and this script
# (its arguments to build-rootfs.sh, --trial-seconds among them). Each entry counts by its path, its type, its mode and
# what it holds (a file's bytes, a link's target), since the copy keeps modes and links. A root built from other inputs
# is built again; one whose inputs are the same is kept.
inputs() {
  { find "$work/programs" "$repo/images/common" "$here/rootfs" "$repo/boards/linux/deploy" \( -type f -o -type l \) ! -path '*/tests/*' -print
    echo "$here/handlers.conf"; echo "$here/slots.conf"; echo "$work/keys/test-keyring.pem"; echo "$here/build.sh"; } |
    LC_ALL=C sort | while read -r f; do
      if [ -L "$f" ]; then printf '%s link %s\n' "${f#"$repo"/}" "$(readlink "$f")"
      else printf '%s file %s ' "${f#"$repo"/}" "$(stat -c %a "$f")"; sha256sum < "$f"; fi
    done | sha256sum | cut -c1-64
}
key=$(inputs)

rootfs() { # <dir> <counter>
  if [ -f "$work/$1/verity.env" ] && [ "$(cat "$work/$1/inputs.sha256" 2>/dev/null)" = "$key" ]; then return 0; fi
  rm -rf "$work/$1"
  sh "$repo/images/common/build-rootfs.sh" --out "$work/$1" --model qemu-test --counter "$2" --version "1.0.$2" \
    --bootloader custom --handlers "$here/handlers.conf" --slots "$here/slots.conf" \
    --keyring "$work/keys/test-keyring.pem" --programs "$work/programs" --overlay "$here/rootfs" \
    --packages linux-image-arm64 --trial-seconds 160
  echo "$key" > "$work/$1/inputs.sha256"
}
rootfs a 1
rootfs b 2
rootfs c 3

# A slot's boot partition: the kernel, the initrd, and the part of the command line that belongs to the root it is
# started with (its hash tree's offset and root hash). The boot path adds which partition and which slot.
boot_img() { # <dir>
  . "$work/$1/verity.env"
  rm -f "$work/$1/boot.img"
  mkfs.vfat -C -n BOOT --invariant "$work/$1/boot.img" 163840 >/dev/null
  printf 'sg.verity=%s:%s\n' "$HASH_OFFSET" "$ROOT_HASH" > "$work/$1/cmdline"
  for f in vmlinuz initrd.img cmdline; do touch -d "@$SOURCE_DATE_EPOCH" "$work/$1/$f"; done
  mcopy -m -i "$work/$1/boot.img" "$work/$1/vmlinuz" "$work/$1/initrd.img" "$work/$1/cmdline" ::/
}
boot_img a
boot_img b
boot_img c

bundle() { # <name> <dir> <counter>
  rm -rf "$work/bundle-src" "$work/$1"
  mkdir -p "$work/bundle-src"
  cp "$work/$2/rootfs.img" "$work/$2/boot.img" "$work/bundle-src/"
  printf '[update]\ncompatible=qemu-test\nversion=1.0.%s\n\n[bundle]\nformat=verity\n\n[meta.spacegoat]\ncounter=%s\n\n[image.rootfs]\nfilename=rootfs.img\n\n[image.boot]\nfilename=boot.img\n' \
    "$3" "$3" > "$work/bundle-src/manifest.raucm"
  printf '[system]\ncompatible=qemu-test\nbootloader=noop\n[keyring]\npath=%s\ncheck-purpose=codesign\n' \
    "$work/keys/test-keyring.pem" > "$work/bundle.conf"
  rauc bundle --conf "$work/bundle.conf" --cert "$work/keys/test-signer.pem" --key "$work/keys/test-signer.key" \
    --keyring "$work/keys/test-keyring.pem" "$work/bundle-src" "$work/$1"
}
bundle bundle-2.raucb b 2
bundle bundle-1.raucb a 1
bundle bundle-3.raucb c 3

# The disk: sizes in MiB.
sh "$repo/images/common/make-data.sh" "$work/data.img" 1G
rm -f "$work/disk.img"
truncate -s 3400M "$work/disk.img"
sfdisk -q "$work/disk.img" <<'EOF'
label: gpt
unit: sectors
first-lba: 2048
start=2048, size=2048, name=bootstate
size=327680, name=boot-a
size=327680, name=boot-b
size=1572864, name=root-a
size=1572864, name=root-b
size=2097152, name=data
EOF
part_start() { sfdisk -J "$work/disk.img" | python3 -c "import json,sys; print(json.load(sys.stdin)['partitiontable']['partitions'][$1]['start'])"; }
put() { # <index> <file>
  dd if="$2" of="$work/disk.img" bs=512 seek="$(part_start "$1")" conv=notrunc,sparse status=none
}
printf 'good=A try=- tried=0\n' > "$work/bootstate"
truncate -s 512 "$work/bootstate"
put 0 "$work/bootstate"
put 1 "$work/a/boot.img"
put 3 "$work/a/rootfs.img"
put 5 "$work/data.img"
echo "qemu-test: $work/disk.img"
