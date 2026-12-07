#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Points a Debian machine or container at the same snapshot the image is built from (snapshot) and installs the build
# tools from it, so that the tools are as fixed as the image's own packages: the same recipe gives the same bytes on
# another day, not only within one run. Prints the tools' versions (build-rootfs.sh records them next to the output).
#
#   build-env.sh [extra packages...]      as root, on Debian trixie
set -eu
here=$(cd "$(dirname "$0")" && pwd)
. "$here/snapshot"
[ "$(id -u)" = 0 ] || { echo "build-env: needs root" >&2; exit 1; }
archive=http://snapshot.debian.org/archive
rm -f /etc/apt/sources.list.d/debian.sources
cat > /etc/apt/sources.list <<EOF
deb [check-valid-until=no] $archive/debian/$SNAPSHOT $SUITE main
deb [check-valid-until=no] $archive/debian/$SNAPSHOT $SUITE-updates main
deb [check-valid-until=no] $archive/debian-security/$SNAPSHOT $SUITE-security main
EOF
apt-get -o Acquire::Check-Valid-Until=false update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
  mmdebstrap squashfs-tools cryptsetup-bin openssl python3 ca-certificates "$@" >/dev/null
sh "$here/tool-versions.sh"
