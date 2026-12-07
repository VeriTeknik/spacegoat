#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The same recipe and the same snapshot give the same root file system, byte for byte: the common layer is built twice
# into two directories and rootfs.img (the root and its dm-verity hash tree), verity.env, the kernel and the initrd are
# compared. On a difference, the two trees' listings are compared to say where. The build machine's own files must not
# reach the image: /etc/resolv.conf is changed between the two builds, and the root's resolv.conf must be the image's
# fixed link, not the machine's.
#
#   reproducible_test.sh [<work>]    (as root, in a Debian trixie container or machine; the network to the snapshot)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
common=$(cd "$here/.." && pwd)
work=${1:-$(mktemp -d)}
mkdir -p "$work"
# The build tools at the versions recorded in build-tools, from the same snapshot as the image (build-env.sh), so
# that this holds on another day too; the build refuses when they differ.
sh "$common/build-env.sh" >/dev/null
sh "$common/test-bundle-keys.sh" "$work/keys"
printf '[slot.rootfs.0]\ndevice=/dev/disk/by-partlabel/root-a\ntype=raw\nbootname=A\n' > "$work/slots.conf"
cp /etc/resolv.conf "$work/resolv.conf.host"
restore() { cat "$work/resolv.conf.host" > /etc/resolv.conf; }
trap restore EXIT
for n in 1 2; do
  # The machine's resolver differs between the two builds (still resolving: only a comment and an option are added).
  if [ "$n" = 2 ]; then printf '# changed between the two builds\noptions timeout:3\n' >> /etc/resolv.conf; fi
  sh "$common/build-rootfs.sh" --out "$work/build-$n" --model reproducible-test --counter 1 --version 1.0.1 \
    --bootloader noop --slots "$work/slots.conf" --keyring "$work/keys/test-keyring.pem" --packages linux-image-arm64
done
restore
failed=0
for n in 1 2; do
  link=$(unsquashfs -lls -d / "$work/build-$n/rootfs.img" etc/resolv.conf 2>/dev/null | sed -n 's|.*/etc/resolv.conf -> ||p')
  if [ "$link" = /run/resolv.conf ]; then echo "same: build $n etc/resolv.conf -> /run/resolv.conf"; else
    echo "DIFFERENT: build $n etc/resolv.conf is not the image's link to /run/resolv.conf ($(unsquashfs -lls -d / "$work/build-$n/rootfs.img" etc/resolv.conf 2>&1 | tail -1))"
    failed=1
  fi
done
for f in rootfs.img verity.env vmlinuz initrd.img image packages.txt tool-versions.txt; do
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
