#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The versions of the tools that shape the root's bytes, one `package version` per line (build-rootfs.sh writes them
# to tool-versions.txt next to its output; reproducible_test.sh compares them between builds).
dpkg-query -W -f='${Package} ${Version}\n' mmdebstrap squashfs-tools cryptsetup-bin libcryptsetup12 libzstd1 \
  apt dpkg 2>/dev/null | sort
