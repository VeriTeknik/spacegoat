#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Installs a built sg-display as a service on this machine. Run as root, from boards/linux, after building:
#   cmake -S . -B build-drm -DSG_BACKEND=drm -DCMAKE_BUILD_TYPE=Release && cmake --build build-drm
#   sudo sh deploy/install.sh https://hub.example
# It makes a user that owns nothing but the device's state, and starts nothing by itself: see the last lines.
set -eu
hub="${1:-}"
case "$hub" in https://*) ;; *) echo "usage: sh deploy/install.sh https://host[:port]" >&2; exit 2 ;; esac
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }
[ -x build-drm/sg-display ] || { echo "build first: build-drm/sg-display is missing" >&2; exit 2; }

id spacegoat-display >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-display
install -m 0755 -o root -g root build-drm/sg-display /usr/local/bin/sg-display
install -d -m 0755 -o root -g root /etc/spacegoat
if [ ! -e /etc/spacegoat/display.conf ]; then
  printf 'hub = %s\nlang = tr\n' "$hub" > /etc/spacegoat/display.conf
  chmod 0644 /etc/spacegoat/display.conf
fi
install -m 0644 -o root -g root deploy/spacegoat-display.service /etc/systemd/system/spacegoat-display.service
systemctl daemon-reload
echo "installed. To start it now and at every boot (it takes the screen from the login prompt on tty1):"
echo "  systemctl enable --now spacegoat-display"
echo "To give the screen back:  systemctl disable --now spacegoat-display && systemctl start getty@tty1"
