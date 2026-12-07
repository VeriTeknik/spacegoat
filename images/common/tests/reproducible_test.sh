#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The same recipe and the same snapshot give the same root file system, byte for byte: the common layer is built twice
# into two directories and rootfs.img (the root and its dm-verity hash tree), verity.env, the kernel and the initrd are
# compared. On a difference, the two trees' listings are compared to say where.
#
#   reproducible_test.sh [<work>]    (as root, in a Debian trixie container or machine; the network to the snapshot)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
common=$(cd "$here/.." && pwd)
work=${1:-$(mktemp -d)}
mkdir -p "$work"
if ! command -v mmdebstrap >/dev/null; then
  apt-get update -qq
  DEBIAN_FRONTEND=noninteractive apt-get install -y -qq mmdebstrap squashfs-tools cryptsetup-bin openssl python3 ca-certificates >/dev/null
fi
sh "$common/test-bundle-keys.sh" "$work/keys"
printf '[slot.rootfs.0]\ndevice=/dev/disk/by-partlabel/root-a\ntype=raw\nbootname=A\n' > "$work/slots.conf"
for n in 1 2; do
  sh "$common/build-rootfs.sh" --out "$work/build-$n" --model reproducible-test --counter 1 --version 1.0.1 \
    --bootloader noop --slots "$work/slots.conf" --keyring "$work/keys/test-keyring.pem" --packages linux-image-arm64
done
failed=0
for f in rootfs.img verity.env vmlinuz initrd.img image packages.txt; do
  if cmp -s "$work/build-1/$f" "$work/build-2/$f"; then
    echo "same: $f $(sha256sum "$work/build-1/$f" | cut -c1-64)"
  else
    echo "DIFFERENT: $f"
    failed=1
  fi
done
if [ "$failed" = 1 ] && command -v unsquashfs >/dev/null; then
  for n in 1 2; do unsquashfs -lls -d / "$work/build-$n/rootfs.img" > "$work/list-$n.txt" 2>/dev/null || true; done
  diff "$work/list-1.txt" "$work/list-2.txt" | head -40 || true
fi
[ "$failed" = 0 ]
