#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Installs a built sg-display as a service on this machine. Run as root, after building in boards/linux:
#   cmake -S . -B build-drm -DSG_BACKEND=drm -DCMAKE_BUILD_TYPE=Release && cmake --build build-drm
#   sudo sh deploy/install.sh https://hub.example [--with-setup]
# --with-setup also installs the setup network (sg-setup): it needs NetworkManager, hostapd, dnsmasq, nft and iw,
# gives one system user leave to change this machine's network through NetworkManager and to start one root unit,
# and on a machine whose wireless driver is brcmfmac writes a setting for that driver (see the README).
# It makes a user that owns nothing but the device's state, and starts nothing by itself (a setup service that was
# running is stopped and started again on the new build): see the last lines.
set -eu
here="$(cd "$(dirname "$0")/.." && pwd)"
hub="${1:-}"
# https://host[:port] and nothing else: this value is written into a file the device trusts. One line: grep looks at
# each line on its own, and a second line would be a second "hub =" in that file, which the device reads last.
nl='
'
case "$hub" in *"$nl"*) hub="" ;; esac
if ! printf '%s' "$hub" | grep -Eq '^https://[A-Za-z0-9.-]+(:[0-9]{1,5})?$'; then
  echo "usage: sh deploy/install.sh https://host[:port] [--with-setup]" >&2
  exit 2
fi
# A port is 1 to 65535, as the device reads it; anything else would be written here and refused there.
case "$hub" in
  https://*:*)
    port="${hub##*:}"
    if [ "$port" -lt 1 ] || [ "$port" -gt 65535 ]; then
      echo "usage: sh deploy/install.sh https://host[:port] [--with-setup]   (a port is 1 to 65535)" >&2
      exit 2
    fi ;;
esac
setup=0
case "${2:-}" in
  "") ;;
  --with-setup) setup=1 ;;
  *) echo "usage: sh deploy/install.sh https://host[:port] [--with-setup]" >&2; exit 2 ;;
esac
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

if [ "$setup" = 1 ]; then
  # Looked at before anything is installed, so that a machine that cannot have the setup network is left as it was.
  [ -x "$here/build-drm/sg-setup" ] || { echo "build first: $here/build-drm/sg-setup is missing" >&2; exit 2; }
  if ! { [ -x /usr/bin/nmcli ] && [ -x /usr/sbin/nft ] && [ -x /usr/sbin/hostapd ] && [ -x /usr/sbin/dnsmasq ] && [ -x /usr/sbin/iw ] &&
         [ -d /etc/polkit-1/rules.d ]; }; then
    echo "stop: the setup network needs NetworkManager (nmcli), hostapd, dnsmasq, nft, iw and polkit on this machine:" >&2
    echo "  apt install hostapd dnsmasq-base nftables iw   (hostapd's own service stays off; it is not used)" >&2
    exit 1
  fi
  # A setup service that is running would go on with the program it started with, and an older one with the way it
  # opened its network (some of it is removed below). It is stopped here, under its own unit as it is now, so that
  # its own way of closing runs, before any file of this install is replaced; it is started again on the new build at
  # the end. A setup network that is open closes; it can be opened again at the device.
  if systemctl is-active --quiet spacegoat-setup; then
    systemctl stop spacegoat-setup || echo "note: the running setup service did not stop cleanly" >&2
    # Still running: a start at the end would "succeed" against it, and it would go on with the old program and
    # its old setup network. Nothing has been replaced yet; it is left to a person.
    if systemctl is-active --quiet spacegoat-setup; then
      echo "stop: the setup service is still running after it was asked to stop; nothing was installed." >&2
      echo "Stop it (systemctl stop spacegoat-setup, see systemctl status spacegoat-setup) and run this again." >&2
      exit 1
    fi
    setup_was_running=1
  fi
fi

id spacegoat-display >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-display
install -m 0755 -o root -g root "$here/build-drm/sg-display" /usr/local/bin/sg-display
# The card service and its command, when they were built. Its user is not the display's: it never sees the key.
if [ -x "$here/build-drm/sg-cards" ] && [ -x "$here/build-drm/sg-card" ]; then
  id spacegoat-cards >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-cards
  install -m 0755 -o root -g root "$here/build-drm/sg-cards" /usr/local/bin/sg-cards
  install -m 0755 -o root -g root "$here/build-drm/sg-card" /usr/local/bin/sg-card
  install -m 0755 -o root -g root "$here/tools/sg-send-number" /usr/local/bin/sg-send-number
  install -m 0644 -o root -g root "$here/deploy/spacegoat-cards.service" /etc/systemd/system/spacegoat-cards.service
  cards=1
else
  cards=0
fi
# The setup network, when it was asked for. Its user is neither the display's nor the card service's.
if [ "$setup" = 1 ]; then
  id spacegoat-setup >/dev/null 2>&1 || useradd --system --no-create-home --home-dir /nonexistent --shell /usr/sbin/nologin spacegoat-setup
  install -m 0755 -o root -g root "$here/build-drm/sg-setup" /usr/local/bin/sg-setup
  install -m 0644 -o root -g root "$here/deploy/spacegoat-setup.service" /etc/systemd/system/spacegoat-setup.service
  install -m 0644 -o root -g root "$here/deploy/49-spacegoat-setup.rules" /etc/polkit-1/rules.d/49-spacegoat-setup.rules
  # The access point: a script that runs as root, as a unit only the setup service starts. Root's own, written by
  # nobody else.
  install -d -m 0755 -o root -g root /usr/local/lib/spacegoat
  install -m 0755 -o root -g root "$here/deploy/setup-ap" /usr/local/lib/spacegoat/setup-ap
  install -m 0644 -o root -g root "$here/deploy/spacegoat-setup-ap.service" /etc/systemd/system/spacegoat-setup-ap.service
  # What an earlier version of this installer put in NetworkManager's directories is not used any more.
  rm -f /etc/NetworkManager/dispatcher.d/90-spacegoat-setup /etc/NetworkManager/dispatcher.d/pre-up.d/90-spacegoat-setup \
        /etc/NetworkManager/dnsmasq-shared.d/spacegoat-setup.conf
  # On the radios of the Raspberry Pi (driver brcmfmac) the firmware takes the handshake of a joining phone on
  # itself and gets it wrong for an access point: no phone gets in. This turns that off in the driver. It takes
  # effect when the driver is next loaded (the next start).
  # Also when the driver is not loaded at this moment, on a Raspberry Pi, whose radio is always this one.
  if { [ -d /sys/module/brcmfmac ] || grep -qa 'Raspberry Pi' /proc/device-tree/model 2>/dev/null; } &&
     [ ! -e /etc/modprobe.d/spacegoat-brcmfmac.conf ]; then
    printf '%s\n' '# Written by the SpaceGoat installer for the setup network (see boards/linux/README.md).' \
      'options brcmfmac feature_disable=0x82000' > /etc/modprobe.d/spacegoat-brcmfmac.conf
    chmod 0644 /etc/modprobe.d/spacegoat-brcmfmac.conf
    brcmfmac_note=1
  fi
fi
install -d -m 0755 -o root -g root /etc/spacegoat
if [ ! -e /etc/spacegoat/display.conf ]; then
  printf 'hub = %s\nlang = tr\n' "$hub" > /etc/spacegoat/display.conf
  chown root:root /etc/spacegoat/display.conf
  chmod 0644 /etc/spacegoat/display.conf
fi
# Compared as text: in a pattern the dots of the address would stand for any character.
if ! sed -n 's/^hub *= *//p' /etc/spacegoat/display.conf | grep -Fxq -- "$hub"; then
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
if [ "$setup" = 1 ]; then
  if [ "${setup_was_running:-0}" = 1 ]; then
    if systemctl start spacegoat-setup; then
      echo "The setup service was running: it was started again on what was just installed."
    else
      echo "The setup service was running and could not be started again:  systemctl status spacegoat-setup" >&2
    fi
  else
    echo "Setup network (optional):  systemctl enable --now spacegoat-setup ; then at the device: hold, \"WiFi setup\""
  fi
  [ "${brcmfmac_note:-0}" = 1 ] && echo "  A setting for the wireless driver was written (/etc/modprobe.d/spacegoat-brcmfmac.conf): restart the machine once before the setup network is used."
fi
echo "To give the screen back:  systemctl disable --now spacegoat-display && systemctl start getty@tty1"
