#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Installs a built sg-display as a service on this machine. Run as root, after building in boards/linux:
#   cmake -S . -B build-drm -DSG_BACKEND=drm -DCMAKE_BUILD_TYPE=Release && cmake --build build-drm
#   sudo sh deploy/install.sh https://hub.example
# It makes a user that owns nothing but the device's state, and starts nothing by itself: see the last lines.
set -eu
here="$(cd "$(dirname "$0")/.." && pwd)"
hub="${1:-}"
# https://host[:port] and nothing else: this value is written into a file the device trusts.
if ! printf '%s' "$hub" | grep -Eq '^https://[A-Za-z0-9.-]+(:[0-9]{1,5})?$'; then
  echo "usage: sh deploy/install.sh https://host[:port]" >&2
  exit 2
fi
[ "$(id -u)" = 0 ] || { echo "run as root" >&2; exit 2; }
[ -x "$here/build-drm/sg-display" ] || { echo "build first: $here/build-drm/sg-display is missing" >&2; exit 2; }

# Looked at before anything is installed: a configuration that someone other than root could have written is not made
# root's own here (that would make what they wrote trusted). It is for a person to read it and decide.
conf=/etc/spacegoat/display.conf
if [ -e "$conf" ] || [ -L "$conf" ]; then
  if [ -L "$conf" ] || [ ! -f "$conf" ] || [ "$(stat -c %u "$conf")" != 0 ] || [ -n "$(find "$conf" -maxdepth 0 -perm /022)" ]; then
    echo "stop: $conf exists and is not a plain file that only root can write. Read it; then either remove it and run" >&2
    echo "this again, or fix it yourself:  chown root:root $conf && chmod 0644 $conf" >&2
    exit 1
  fi
fi

id spacegoat-display >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-display
install -m 0755 -o root -g root "$here/build-drm/sg-display" /usr/local/bin/sg-display
# The card service and its command, when they were built. Its user is not the display's: it never sees the key.
if [ -x "$here/build-drm/sg-cards" ] && [ -x "$here/build-drm/sg-card" ]; then
  id spacegoat-cards >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-cards
  install -m 0755 -o root -g root "$here/build-drm/sg-cards" /usr/local/bin/sg-cards
  install -m 0755 -o root -g root "$here/build-drm/sg-card" /usr/local/bin/sg-card
  install -m 0644 -o root -g root "$here/deploy/spacegoat-cards.service" /etc/systemd/system/spacegoat-cards.service
  cards=1
else
  cards=0
fi
install -d -m 0755 -o root -g root /etc/spacegoat
if [ ! -e /etc/spacegoat/display.conf ]; then
  printf 'hub = %s\nlang = tr\n' "$hub" > /etc/spacegoat/display.conf
  chown root:root /etc/spacegoat/display.conf
  chmod 0644 /etc/spacegoat/display.conf
fi
if ! grep -Eq "^hub *= *$hub\$" /etc/spacegoat/display.conf; then
  echo "note: /etc/spacegoat/display.conf exists and names another hub; it was left as it is. Edit it to change the hub."
fi
install -m 0644 -o root -g root "$here/deploy/spacegoat-display.service" /etc/systemd/system/spacegoat-display.service
systemctl daemon-reload
if systemctl is-active --quiet spacegoat-display; then
  echo "installed. The service is running the old program until:  systemctl restart spacegoat-display"
else
  echo "installed. To start it now and at every boot (it takes the screen from the login prompt on tty1):"
  echo "  systemctl enable --now spacegoat-display"
fi
if [ "$cards" = 1 ]; then
  echo "Cards (optional):  systemctl enable --now spacegoat-cards ; usermod -aG spacegoat-cards <user> ; sg-card set hello --title Hello --value 1"
fi
echo "To give the screen back:  systemctl disable --now spacegoat-display && systemctl start getty@tty1"
