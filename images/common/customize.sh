#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Run by build-rootfs.sh inside the new root (chroot), with what it staged under /tmp/sg. Everything here is a
# function of the staged files and SOURCE_DATE_EPOCH: no clock, no randomness.
set -eu
sg=/tmp/sg
. "$sg/env"

# RAUC's bus policy is the image's: the package's own (which lets every user install) is set aside, not edited.
policy=/usr/share/dbus-1/system.d/de.pengutronix.rauc.conf
dpkg-divert --quiet --local --rename --divert "$policy.rauc-package" --add "$policy"

(cd "$sg/overlay" && tar -cf - --exclude=./etc/rauc/system.conf.in .) | (cd / && tar -xpf - --no-same-owner)

# /etc/rauc/system.conf from its template: the model, its boot path, its keyring, its handlers and slots.
install -d -m 0755 /etc/rauc
awk -v model="$MODEL" -v bootloader="$BOOTLOADER" -v keyring="$KEYRING" -v handlers="$sg/handlers" -v slots="$sg/slots" '
  /^@HANDLERS@$/ { while ((getline l < handlers) > 0) print l; next }
  /^@SLOTS@$/ { while ((getline l < slots) > 0) print l; next }
  { gsub(/@MODEL@/, model); gsub(/@BOOTLOADER@/, bootloader); gsub(/@KEYRING@/, keyring); print }
' "$sg/overlay/etc/rauc/system.conf.in" > /etc/rauc/system.conf
chmod 0644 /etc/rauc/system.conf
install -m 0644 "$sg/$KEYRING" "/etc/rauc/$KEYRING"

# What the image is (spec/update.md section 5: each image knows its own counter), on the verified root.
install -d -m 0755 /etc/spacegoat
install -m 0644 "$sg/image" /etc/spacegoat/image
# The file display.conf is mounted on, from the data partition (etc-spacegoat-display.conf.mount).
: > /etc/spacegoat/display.conf
chmod 0644 /etc/spacegoat/display.conf

# The name the device calls itself (not the build machine's, which mmdebstrap would copy).
echo spacegoat > /etc/hostname
printf '127.0.0.1\tlocalhost\n127.0.1.1\tspacegoat\n::1\tlocalhost ip6-localhost ip6-loopback\n' > /etc/hosts

# The users, with the ids the data partition is made with.
systemd-sysusers /usr/lib/sysusers.d/spacegoat.conf

# The programs and their units. A unit is enabled only when its program is there.
for p in "$sg/programs/"*; do
  [ -f "$p" ] || continue
  install -m 0755 "$p" "/usr/local/bin/$(basename "$p")"
done
for u in "$sg/units/"*; do install -m 0644 "$u" "/usr/lib/systemd/system/$(basename "$u")"; done
if [ -x /usr/local/bin/sg-update ]; then systemctl enable spacegoat-update.timer spacegoat-update-poll.timer spacegoat-update.path; fi
if [ -x /usr/local/bin/sg-display ]; then systemctl enable spacegoat-display.service; fi

# One trial time for the updater and its watchdog: the watchdog's first look is at 1.5 times the updater's trial, so
# that it never ends a trial the updater would still confirm.
install -d -m 0755 /usr/lib/systemd/system/spacegoat-update.service.d /usr/lib/systemd/system/spacegoat-trial-watchdog.timer.d
printf '# Written by customize.sh from build-rootfs.sh --trial-seconds.\n[Service]\nExecStart=\nExecStart=/usr/local/bin/sg-update --trial-seconds %s\n' \
  "$TRIAL_SECONDS" > /usr/lib/systemd/system/spacegoat-update.service.d/trial.conf
# An empty OnBootSec= clears every monotonic timer of the unit, so the repeat is said again here.
printf '# Written by customize.sh from build-rootfs.sh --trial-seconds: 1.5 times the updater'"'"'s trial time.\n[Timer]\nOnBootSec=\nOnBootSec=%ss\nOnUnitActiveSec=2min\n' \
  "$((TRIAL_SECONDS * 3 / 2))" > /usr/lib/systemd/system/spacegoat-trial-watchdog.timer.d/trial.conf

install -d -m 0755 /data
# Where the display's state is bound from the data partition (var-lib-spacegoat\x2ddisplay.mount).
install -d -m 0700 /var/lib/spacegoat-display
systemctl enable data.mount 'var-lib-spacegoat\x2ddisplay.mount' etc-spacegoat-display.conf.mount \
  'etc-NetworkManager-system\x2dconnections.mount' spacegoat-trial-watchdog.timer
# Nothing marks a slot good but the updater when it confirms: a mark at every start would end every trial at once.
systemctl mask rauc-mark-good.service
# A read-only root has nothing to update in place.
systemctl mask apt-daily.timer apt-daily-upgrade.timer apt-daily.service apt-daily-upgrade.service

# The initramfs, with the dm-verity root (usr/share/initramfs-tools).
update-initramfs -u -k all
