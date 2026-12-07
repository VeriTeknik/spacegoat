#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The data partition as a device is first written: ext4, with the directories the image expects and their owners
# (the fixed ids of rootfs/usr/lib/sysusers.d/spacegoat.conf). No unit makes them: a data partition that is missing
# or did not mount is a fault, never an empty first start (spec/update.md section 5).
#
#   make-data.sh <out.img> <size, e.g. 256M>
#
# /data/spacegoat/update          sg-update 0700: the updater's state, marker, session and download
# /data/spacegoat-display         spacegoat-display 0700: the device key and pairing (bound on /var/lib/spacegoat-display)
# /data/rauc                      root 0700: RAUC's record of what it wrote
# /data/NetworkManager/system-connections  root 0700
# display.conf is written by the device's setup (or a recipe that knows the hub) as /data/spacegoat/display.conf.
# Needs root (the owners) and mkfs.ext4.
set -eu
out=${1:?usage: make-data.sh <out.img> <size>}
size=${2:?usage: make-data.sh <out.img> <size>}
[ "$(id -u)" = 0 ] || { echo "make-data: needs root" >&2; exit 1; }
tree=$(mktemp -d)
trap 'rm -rf "$tree"' EXIT
chmod 0755 "$tree"
install -d -m 0755 -o 0 -g 0 "$tree/spacegoat"
install -d -m 0700 -o 850 -g 850 "$tree/spacegoat/update"
install -d -m 0700 -o 851 -g 851 "$tree/spacegoat-display"
install -d -m 0700 -o 0 -g 0 "$tree/rauc"
install -d -m 0755 -o 0 -g 0 "$tree/NetworkManager"
install -d -m 0700 -o 0 -g 0 "$tree/NetworkManager/system-connections"
rm -f "$out"
mkfs.ext4 -q -L data -d "$tree" "$out" "$size"
