#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""The QEMU test of the common image layer (images/README.md, "The QEMU test").

Boots the disk that build.sh made on an aarch64 `virt` machine (TCG is enough) and, start by start, checks:

  1. RAUC installs a test-signed verity bundle into the other slot, called by sg-update's own RAUC binding as the
     updater's user; the slot it wrote is read back from RAUC's record; the new slot then starts, on trial.
  2. A bundle whose counter is not above the device's `confirmed` is refused by the image's install-check.
  3. Another user cannot install, mark or ask for a restart: refused by the bus policy and by polkit.
  4. A root with one flipped byte is never used: dm-verity stops the start.
  and around them: the trial watchdog leaves a trial that is not marked good, and the previous slot starts; it leaves a
  good slot alone; the updater's unit starts on a device that is not paired and has its identity on one that is; the
  update hint is readable by the updater alone; from its confirming mark the updater marks the slot good without a
  status answer, and confirms only on that call's success; the data partition survives.

The harness is the board's boot path: before each start it reads the record on `bootstate` (the format of
rootfs/usr/lib/spacegoat/qemu-boot-backend), picks the slot, and starts that slot's kernel and initrd with its command
line. Inside, spacegoat-qemu-test.service runs the step this harness put in the shared directory.

    run.py <work>      (the directory build.sh filled)
Exit 0 when every check passed.
"""
import json
import os
import shutil
import subprocess
import sys
import time

WORK = os.path.abspath(sys.argv[1])
SHARE = os.path.join(WORK, "share")
RESULTS = []


def parts(disk):
    out = subprocess.run(["sfdisk", "-J", disk], check=True, capture_output=True, text=True).stdout
    return {p["name"]: (p["start"] * 512, p["size"] * 512) for p in json.loads(out)["partitiontable"]["partitions"]}


def read_bootstate(disk):
    off, _ = parts(disk)["bootstate"]
    with open(disk, "rb") as f:
        f.seek(off)
        rec = f.read(512).rstrip(b"\0").decode().split()
    return dict(kv.split("=", 1) for kv in rec)


def write_bootstate(disk, st):
    off, _ = parts(disk)["bootstate"]
    rec = ("good=%s try=%s tried=%s\n" % (st["good"], st["try"], st["tried"])).encode().ljust(512, b"\0")
    with open(disk, "r+b") as f:
        f.seek(off)
        f.write(rec)


def boot_path(disk):
    """What a board's boot path does at a start: the trial slot once, else the good one."""
    st = read_bootstate(disk)
    if st["try"] != "-" and st["tried"] == "0":
        slot = st["try"]
        st["tried"] = "1"
    else:
        if st["try"] != "-":
            st["try"], st["tried"] = "-", "0"
        slot = st["good"]
    write_bootstate(disk, st)
    return slot


def slot_files(disk, slot):
    """The kernel, initrd and command line from the slot's boot partition, read as the boot path reads them."""
    off, _ = parts(disk)["boot-" + slot.lower()]
    d = os.path.join(WORK, "boot-" + slot.lower())
    shutil.rmtree(d, ignore_errors=True)
    os.makedirs(d)
    for f in ("vmlinuz", "initrd.img", "cmdline"):
        subprocess.run(["mcopy", "-n", "-i", "%s@@%d" % (disk, off), "::/" + f, os.path.join(d, f)], check=True)
    with open(os.path.join(d, "cmdline")) as f:
        cmdline = f.read().strip()
    return os.path.join(d, "vmlinuz"), os.path.join(d, "initrd.img"), cmdline


def start(disk, step, name, timeout=1500, slot=None, extra="", append=None):
    """One start: the step script in the share, QEMU until the guest powers off or restarts. Returns the console."""
    if os.path.isdir(SHARE):
        for f in os.listdir(SHARE):
            if f.startswith("result") or f == "step.sh":
                os.remove(os.path.join(SHARE, f))
    os.makedirs(SHARE, exist_ok=True)
    with open(os.path.join(SHARE, "step.sh"), "w") as f:
        f.write(STEP_COMMON + step)
    if slot is None:
        slot = boot_path(disk)
    kernel, initrd, cmdline = slot_files(disk, slot)
    if append is None:
        append = "console=ttyAMA0 panic=5 ro root=/dev/mapper/sgroot rootfstype=squashfs sg.root=PARTLABEL=root-%s rauc.slot=%s %s %s" % (
            slot.lower(), slot, cmdline, extra)
    log = os.path.join(WORK, "console-%s.log" % name)
    cmd = ["qemu-system-aarch64", "-M", "virt", "-cpu", "cortex-a72", "-smp", "4", "-m", "1536", "-nographic",
           "-no-reboot", "-kernel", kernel, "-initrd", initrd, "-append", append,
           "-drive", "file=%s,if=virtio,format=raw,cache=unsafe" % disk,
           "-device", "i6300esb", "-action", "watchdog=reset",
           "-fsdev", "local,id=qt,path=%s,security_model=none" % SHARE, "-device", "virtio-9p-pci,fsdev=qt,mount_tag=qtest",
           "-netdev", "user,id=n0,restrict=on", "-device", "virtio-net-pci,netdev=n0"]
    t0 = time.time()
    with open(log, "w") as out:
        p = subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
            check(name, "the start ended by itself within %d s" % timeout, False, "QEMU killed")
    with open(log, errors="replace") as f:
        console = f.read()
    print("--- start %s: slot %s, %.0f s, console %s" % (name, slot, time.time() - t0, log), flush=True)
    for f in ("diag.log", "update-unit.log", "rauc-status-after-install.txt"):
        if os.path.exists(os.path.join(SHARE, f)):
            os.replace(os.path.join(SHARE, f), os.path.join(WORK, "%s-%s" % (name, f)))
    return slot, console


def guest_results(name):
    """The lines `PASS <what>` / `FAIL <what>: <detail>` the step wrote."""
    path = os.path.join(SHARE, "result")
    if not os.path.exists(path):
        check(name, "the step inside the guest ran", False, "no result file")
        return
    with open(path) as f:
        lines = [line.rstrip("\n") for line in f]
    check(name, "the step ran to its last check (its completion record)", "DONE" in lines, "no DONE line: the step was cut short")
    for line in lines:
        if line.startswith("PASS "):
            check(name, line[5:], True)
        elif line.startswith("FAIL "):
            what, _, detail = line[5:].partition(": ")
            check(name, what, False, detail)
        elif line.startswith("NOTE "):
            print("    note: " + line[5:])


def check(start_name, what, ok, detail=""):
    RESULTS.append((start_name, what, ok, detail))
    print("  %s [%s] %s%s" % ("PASS" if ok else "FAIL", start_name, what, "" if ok else ": " + detail), flush=True)


# Shell helpers every step starts with. `as_user` runs a command as another user, without a session and without
# privileges, as a service would.
STEP_COMMON = r'''#!/bin/sh
set -u
R=/run/qemu-test/result
: > "$R"
pass() { echo "PASS $1" >> "$R"; echo "qemu-test: PASS $1"; }
fail() { echo "FAIL $1: $2" >> "$R"; echo "qemu-test: FAIL $1: $2"; }
note() { echo "NOTE $1" >> "$R"; }
expect() { # <what> <command...>: passes when the command succeeds
  what=$1; shift
  if out=$("$@" 2>&1); then pass "$what"; else fail "$what" "$(echo "$out" | tail -3 | tr '\n' ' ')"; fi
}
# journalctl --since counts whole seconds: each `since` is taken a second after the last line it must not take in.
as_user() { u=$1; shift; setpriv --reuid="$u" --regid="$u" --clear-groups --inh-caps=-all --bounding-set=-all "$@"; }
# What the system said, for the report: failed units and their logs, logind and the updater's unit.
diag() {
  { systemctl --failed --no-pager; for u in $(systemctl --failed --plain --no-legend | awk '{print $1}') systemd-logind.service spacegoat-update.service; do
      echo "== $u"; journalctl -u "$u" -b --no-pager | tail -15; done; } > /run/qemu-test/diag.log 2>&1
}
probe() { as_user sg-update /usr/local/bin/rauc_probe "$@"; }
# The updater's unit, started by hand: its start limit (5 in 10 s) is for a device, not for a step that starts it
# several times in a row while the hint's path unit may start it too.
ustart() { systemctl reset-failed spacegoat-update.service 2>/dev/null; systemctl start spacegoat-update.service; }
# The step's last required check is done: the host takes a report without this line as a step cut short.
complete() { echo "DONE" >> "$R"; sync; }
# RAUC's journal from a point taken just before an install, so that each refusal is judged by its own hook line.
rauc_cursor() { journalctl -u rauc.service -n 0 --show-cursor --no-pager | sed -n 's/^-- cursor: //p'; }
hook_line() { journalctl -u rauc.service --after-cursor "$1" --no-pager | grep 'spacegoat install-check' | tail -1; }
booted() { /usr/local/bin/rauc_probe running | head -1; }
# A bundle placed where sg-update keeps its download: the updater's file, 0600, as the downloaded file is.
place() { # <bundle> -> prints the path
  name=$(sha256sum "/run/qemu-test/$1" | cut -c1-64).part
  as_user sg-update sh -c "umask 077; cat /run/qemu-test/$1 > /data/spacegoat/update/$name"
  echo "/data/spacegoat/update/$name"
}
'''

STEP_FIRST = r'''
[ "$(booted)" = rootfs.0 ] && pass "slot A (rootfs.0) is the running slot" || fail "slot A is running" "$(booted)"
grep -qx 'counter=1' /etc/spacegoat/image && pass "the image embeds counter 1" || fail "image counter" "$(cat /etc/spacegoat/image)"
[ "$(findmnt -n -o SOURCE /)" = /dev/mapper/sgroot ] && pass "the root is the dm-verity device" || fail "root is verity" "$(findmnt -n -o SOURCE,FSTYPE /)"
veritysetup status sgroot | grep -q 'status:.*verified' && pass "veritysetup says the root is verified" || fail "verity status" "$(veritysetup status sgroot | tr '\n' ' ')"
touch /etc/x 2>/dev/null && fail "the root is read-only" "a file could be written in /etc" || pass "the root is read-only"
findmnt -n /data >/dev/null && pass "the data partition is mounted" || fail "data mounted" "$(systemctl status data.mount | tail -3)"
[ "$(findmnt -n -o SOURCE /var/lib/spacegoat-display)" = "/dev/vda6[/spacegoat-display]" ] && pass "/var/lib/spacegoat-display is bound from /data" || fail "display state bind" "$(findmnt -n -o SOURCE /var/lib/spacegoat-display)"
[ "$(id -u sg-update):$(id -g sg-update)" = 850:850 ] && pass "sg-update has its fixed id 850" || fail "sg-update id" "$(id sg-update)"
[ "$(stat -c '%u %a' /data/spacegoat/update)" = "850 700" ] && pass "/data/spacegoat/update is sg-update's, 0700" || fail "update dir" "$(stat -c '%u %a' /data/spacegoat/update)"
grep -qx 'activate-installed=false' /etc/rauc/system.conf && pass "RAUC: activate-installed=false" || fail "activate-installed" "$(grep activate /etc/rauc/system.conf)"
grep -qx 'bundle-formats=-plain' /etc/rauc/system.conf && pass "RAUC: plain bundles are not accepted" || fail "bundle formats" "$(grep bundle-formats /etc/rauc/system.conf)"
[ -c /dev/watchdog0 ] && [ "$(systemctl show -p RuntimeWatchdogUSec --value)" = 30s ] && pass "the hardware watchdog is armed by systemd (30 s)" || fail "hardware watchdog" "$(ls /dev/watchdog* 2>&1; systemctl show -p RuntimeWatchdogUSec)"
systemctl is-enabled spacegoat-trial-watchdog.timer >/dev/null && pass "the trial watchdog timer is enabled" || fail "trial watchdog enabled" "$(systemctl is-enabled spacegoat-trial-watchdog.timer)"
out=$(/usr/lib/spacegoat/trial-watchdog 2>&1) && echo "$out" | grep -q '(A) is good' && pass "the trial watchdog asks the boot path and leaves the good slot A alone ($out)" || fail "trial watchdog on a good slot" "$out"
# One trial time: the updater's and the watchdog's come from the same build value (160 s here; the watchdog at 1.5 times).
systemctl show -p ExecStart --value spacegoat-update.service | grep -q -- '--trial-seconds 160' && pass "the updater runs with the image's trial time (160 s)" || fail "updater trial time" "$(systemctl show -p ExecStart --value spacegoat-update.service)"
timers=$(systemctl show -p TimersMonotonic --value spacegoat-trial-watchdog.timer)
echo "$timers" | grep -q 'OnBootUSec=4min' && echo "$timers" | grep -q 'OnUnitActiveUSec=' && pass "the trial watchdog is due at 1.5 times the trial time and then repeats ($timers)" || fail "watchdog timer" "$timers"
[ "$(systemctl is-enabled rauc-mark-good.service 2>&1)" = masked ] && pass "rauc-mark-good is masked" || fail "rauc-mark-good" "$(systemctl is-enabled rauc-mark-good.service 2>&1)"

# The updater's unit on a device that is not paired (no seed, no device_id yet).
[ ! -e /var/lib/spacegoat-display/seed ] && note "no device key yet: the device is not paired"
ustart; started=$?
result=$(systemctl show -p Result --value spacegoat-update.service)
status=$(systemctl show -p ExecMainStatus --value spacegoat-update.service)
ran=$(systemctl show -p ExecMainStartTimestampMonotonic --value spacegoat-update.service)
journalctl -u spacegoat-update.service -b --no-pager | tail -12 > /run/qemu-test/update-unit.log
[ "$started" = 0 ] && [ "$result" = success ] && [ "$status" = 0 ] && [ "${ran:-0}" -gt 0 ] && pass "spacegoat-update.service runs and ends cleanly on an unpaired device" || fail "updater unit unpaired" "start=$started Result=$result ExecMainStatus=$status started-at=$ran: $(tail -4 /run/qemu-test/update-unit.log | tr '\n' ' ')"
# The updater's own first state, or a failure: the step never writes it in the updater's place.
[ "$(cat /data/spacegoat/update/state 2>/dev/null)" = "1 - -" ] && pass "the updater stored its first state (1 - -)" || fail "the updater stored its first state" "state '$(cat /data/spacegoat/update/state 2>&1)'"

# The updater's start timer has no random delay and a one-second accuracy (its run must come within even a 60 s trial
# time); the every-15-minutes runs are another timer's.
t=$(systemctl show -p RandomizedDelayUSec,AccuracyUSec spacegoat-update.timer | tr '\n' ' ')
echo "$t" | grep -q 'RandomizedDelayUSec=0 ' && echo "$t" | grep -q 'AccuracyUSec=1s' && pass "the updater's start timer runs on time ($t)" || fail "updater start timer" "$t"
systemctl is-enabled spacegoat-update-poll.timer >/dev/null && pass "the every-15-minutes timer is enabled" || fail "poll timer" "$(systemctl is-enabled spacegoat-update-poll.timer 2>&1)"
# The trial watchdog's timer does not wait for sysinit.target (and so for the data partition's fsck).
deps=$(systemctl show -p After,Requires spacegoat-trial-watchdog.timer | tr '\n' ' ')
echo "$deps" | grep -q 'sysinit.target' && fail "the trial watchdog timer does not wait for sysinit.target" "$deps" || pass "the trial watchdog timer does not wait for sysinit.target ($deps)"
# A hub address the transport would refuse (a trailing /) is no hub address: said, and nothing is attempted with it.
install -d -m 0755 /data/spacegoat
printf 'hub = https://hub.example/\n' > /data/spacegoat/display.conf; chmod 0644 /data/spacegoat/display.conf
systemctl start etc-spacegoat-display.conf.mount
sleep 1; since=$(date '+%Y-%m-%d %H:%M:%S'); sleep 1
ustart
journalctl -u spacegoat-update.service --since "$since" --no-pager | grep -q 'gives no hub address that may be believed' && pass "a configured hub origin with a trailing / is not taken" || fail "bad configured origin" "$(journalctl -u spacegoat-update.service --since "$since" --no-pager | tail -4 | tr '\n' ' ')"
systemctl stop etc-spacegoat-display.conf.mount; rm -f /data/spacegoat/display.conf

# The same unit once the device is paired: the credential files are there, LoadCredential= hands them over and wins
# over SetCredential='s "-" (the default only when a file cannot be read), so the updater has its identity.
install -m 0600 -o spacegoat-display -g spacegoat-display /dev/null /var/lib/spacegoat-display/seed
head -c 32 /dev/urandom > /var/lib/spacegoat-display/seed
printf '6f1c1f2e-3d4b-4a5c-8d7e-9f0a1b2c3d4e' > /var/lib/spacegoat-display/device_id
chown spacegoat-display:spacegoat-display /var/lib/spacegoat-display/device_id; chmod 0600 /var/lib/spacegoat-display/device_id
sleep 1; since=$(date '+%Y-%m-%d %H:%M:%S'); sleep 1
ustart; started=$?
paired=$(journalctl -u spacegoat-update.service --since "$since" --no-pager)
echo "$paired" >> /run/qemu-test/update-unit.log
if [ "$started" = 0 ] && echo "$paired" | grep -q 'sg-update: done' && ! echo "$paired" | grep -q 'no device identity'; then
  pass "on a paired device the unit hands the updater the real credentials: it has its identity"
else fail "updater unit paired" "start=$started: $(echo "$paired" | tail -5 | tr '\n' ' ')"; fi
rm -f /var/lib/spacegoat-display/seed /var/lib/spacegoat-display/device_id

# The update hint: a directory of the group spacegoat-hint that passes the group on, a file the display writes 0640
# under its unit's umask, read by the updater's unit (its run says a release is hinted) and by no other user.
[ "$(stat -c '%U %G %a' /run/spacegoat-hint)" = "spacegoat-display spacegoat-hint 2750" ] && pass "/run/spacegoat-hint is the display's, setgid spacegoat-hint, 2750" || fail "hint directory" "$(stat -c '%U %G %a' /run/spacegoat-hint 2>&1)"
systemctl show -p SupplementaryGroups --value spacegoat-update.service | grep -qw spacegoat-hint && pass "only the updater's unit is given spacegoat-hint" || fail "updater hint group" "$(systemctl show -p SupplementaryGroups --value spacegoat-update.service)"
systemctl show -p SupplementaryGroups --value spacegoat-display.service | grep -qw spacegoat-hint && fail "the display is not given spacegoat-hint" "it is" || pass "the display's unit is not given spacegoat-hint"
as_user spacegoat-display sh -c 'umask 077; printf "5\n" > /run/spacegoat-hint/counter.new && chmod 0640 /run/spacegoat-hint/counter.new && mv /run/spacegoat-hint/counter.new /run/spacegoat-hint/counter'
[ "$(stat -c '%U %G %a' /run/spacegoat-hint/counter)" = "spacegoat-display spacegoat-hint 640" ] && pass "the hint written as the display is 0640, group spacegoat-hint" || fail "hint file" "$(stat -c '%U %G %a' /run/spacegoat-hint/counter 2>&1)"
as_user nobody cat /run/spacegoat-hint/counter >/dev/null 2>&1 && fail "another user cannot read the hint" "it can" || pass "another user cannot read the hint"
sleep 1; since=$(date '+%Y-%m-%d %H:%M:%S'); sleep 1
ustart
journalctl -u spacegoat-update.service --since "$since" --no-pager | grep -q 'a release is hinted' && pass "the updater's unit reads the hint the display wrote" || fail "updater reads the hint" "$(journalctl -u spacegoat-update.service --since "$since" --no-pager | tail -4 | tr '\n' ' ')"
rm -f /run/spacegoat-hint/counter

# Another user: refused by the bus policy before RAUC opens anything; reading is allowed.
B2=$(place bundle-2.raucb)
out=$(as_user spacegoat-display busctl call de.pengutronix.rauc / de.pengutronix.rauc.Installer InstallBundle 'sa{sv}' /run/qemu-test/bundle-2.raucb 0 2>&1)
echo "$out" | grep -qi 'access denied\|AccessDenied' && pass "another user's InstallBundle is refused by the bus ($out)" || fail "other user InstallBundle" "$out"
out=$(as_user spacegoat-display busctl call de.pengutronix.rauc / de.pengutronix.rauc.Installer Install s /run/qemu-test/bundle-2.raucb 2>&1)
echo "$out" | grep -qi 'access denied\|AccessDenied' && pass "another user's old Install call is refused by the bus" || fail "other user Install" "$out"
out=$(as_user spacegoat-display busctl call de.pengutronix.rauc / de.pengutronix.rauc.Installer Mark ss active other 2>&1)
echo "$out" | grep -qi 'access denied\|AccessDenied' && pass "another user's Mark is refused by the bus" || fail "other user Mark" "$out"
# The CLI with a bundle the other user can read: refused by the bus all the same.
out=$(as_user spacegoat-display rauc install /run/qemu-test/bundle-2.raucb 2>&1)
echo "$out" | grep -qi 'access denied\|AccessDenied\|Rejected send message' && pass "another user's 'rauc install' is refused by the bus" || fail "other user rauc install" "$out"
expect "another user may read the slot status" as_user spacegoat-display busctl call de.pengutronix.rauc / de.pengutronix.rauc.Installer GetSlotStatus
out=$(as_user spacegoat-display busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager Reboot b false 2>&1)
echo "$out" | grep -qi 'interactive authentication required\|access denied\|not authorized' && pass "another user cannot ask logind for a restart (polkit) ($out)" || fail "other user reboot" "$out"
out=$(as_user spacegoat-display busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanReboot 2>&1)
note "CanReboot for another user: $out; for sg-update: $(as_user sg-update busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanReboot 2>&1)"
echo "$out" | grep -q '"no"' && pass "logind answers another user's CanReboot with no (polkit rule: only sg-update)" || fail "other user CanReboot" "$out"
as_user sg-update busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanReboot 2>&1 | grep -q '"yes"' && pass "logind answers sg-update's CanReboot with yes (polkit rule)" || fail "sg-update CanReboot" "$(as_user sg-update busctl call org.freedesktop.login1 /org/freedesktop/login1 org.freedesktop.login1.Manager CanReboot 2>&1)"

# A bundle whose counter is the one the device runs: refused by install-check, through the updater's own call.
B1=$(place bundle-1.raucb)
cur=$(rauc_cursor)
if out=$(probe install "$B1" 1 2>&1); then fail "a bundle with counter 1 (= confirmed) is refused" "it installed: $out"; else
  msg=$(hook_line "$cur")
  echo "$msg" | grep -q 'is not above the confirmed counter 1' && pass "a bundle with counter 1 (= confirmed) is refused by install-check: ${msg#*: }" || fail "lower counter refused by the hook" "not refused as not above confirmed: '$msg' $(journalctl -u rauc.service --after-cursor "$cur" --no-pager | tail -4 | tr '\n' ' ')"
fi
rm -f "$B1"

# The updater's call: the bundle file is sg-update's, 0600, and still open for writing while RAUC reads it.
[ "$(stat -c '%U %a' "$B2")" = "sg-update 600" ] && pass "the bundle handed to RAUC is sg-update's, 0600" || fail "bundle file" "$(stat -c '%U %a' "$B2")"
# A bundle whose own counter is not the one the updater judged: refused by install-check before any slot is written.
cur=$(rauc_cursor)
if out=$(probe install "$B2" 3 2>&1); then fail "a bundle of counter 2 judged as 3 is refused" "it installed: $out"; else
  msg=$(hook_line "$cur")
  echo "$msg" | grep -q "the release the updater judged is '3'" && pass "a bundle of counter 2 judged as release 3 is refused by install-check: ${msg#*: }" || fail "judged counter refused by the hook" "not refused as another judged counter: '$msg' $(journalctl -u rauc.service --after-cursor "$cur" --no-pager | tail -4 | tr '\n' ' ')"
fi
[ ! -e /run/spacegoat-update/installing ] && pass "the judged counter file is gone after the install" || fail "judged file removed" "$(ls -l /run/spacegoat-update)"
if out=$(probe install "$B2" 2 2>&1); then
  slot=$(echo "$out" | head -1)
  [ "$slot" = rootfs.1 ] && pass "sg-update's RAUC call installs bundle-2 and reads back the slot RAUC wrote: $slot" || fail "install read-back" "$out"
else
  fail "sg-update's RAUC call installs bundle-2" "$out $(journalctl -u rauc.service -b --no-pager | tail -6 | tr '\n' ' ')"
fi
rauc status --detailed > /run/qemu-test/rauc-status-after-install.txt 2>&1
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-primary)" = A ] && pass "the install changed no boot target (activate-installed=false)" || fail "boot target unchanged" "$(/usr/lib/spacegoat/qemu-boot-backend get-primary)"
# As sg-update does between the install and the boot-target call: `trying` stored first, the marker after.
as_user sg-update sh -c 'printf "1 2 -\n" > /data/spacegoat/update/state'
expect "sg-update makes rootfs.1 the boot target for one trial" probe active rootfs.1
as_user sg-update sh -c 'printf "switchedTo rootfs.1 2\n" > /data/spacegoat/update/marker' 
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-primary)" = B ] && pass "the boot target is now B" || fail "boot target B" "$(/usr/lib/spacegoat/qemu-boot-backend get-primary)"
echo kept > /data/qemu-test-kept
sync
note "restart-asked: sg-update asks logind for the restart"
complete; diag; sync; probe restart || { fail "sg-update may ask logind for a restart" "refused"; poweroff; }
sleep 600
'''

STEP_TRIAL_UNCONFIRMED = r'''
[ "$(booted)" = rootfs.1 ] && pass "slot B (rootfs.1) starts, on trial" || fail "slot B on trial" "$(booted)"
grep -qx 'counter=2' /etc/spacegoat/image && pass "slot B embeds counter 2" || fail "image counter" "$(cat /etc/spacegoat/image)"
[ "$(cat /data/qemu-test-kept 2>/dev/null)" = kept ] && pass "the data partition kept what slot A wrote" || fail "data kept" "missing"
[ "$(stat -c '%U %a' /data/spacegoat/update)" = "sg-update 700" ] && pass "the updater's state directory is still sg-update's" || fail "state dir" "$(stat -c '%U %a' /data/spacegoat/update)"
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-state B)" = bad ] && pass "slot B is not marked good" || fail "B not good" "$(/usr/lib/spacegoat/qemu-boot-backend get-state B)"
note "nothing confirms; the trial watchdog is due 240 s after the start (1.5 times the 160 s trial)"
complete; diag
'''

STEP_FALLBACK = r'''
[ "$(booted)" = rootfs.0 ] && pass "after the trial ran out, slot A (rootfs.0) starts again" || fail "fallback to A" "$(booted)"
grep -qx 'counter=1' /etc/spacegoat/image && pass "it is the counter 1 image" || fail "image counter" "$(cat /etc/spacegoat/image)"
# The updater's start-up rule, on the image it fell back to: the marker says the switch happened, so counter 2 failed.
ustart
[ "$(cat /data/spacegoat/update/state)" = "1 - 2" ] && pass "sg-update's start-up rule recorded the failed trial: state '1 - 2'" || fail "failed trial recorded" "state '$(cat /data/spacegoat/update/state)'"
B2=$(place bundle-2.raucb)
cur=$(rauc_cursor)
if out=$(probe install "$B2" 2 2>&1); then fail "the failed counter 2 is refused" "it installed: $out"; else
  msg=$(hook_line "$cur")
  echo "$msg" | grep -q 'is not above the counter that failed, 2' && pass "bundle-2, the counter that failed, is refused by install-check: ${msg#*: }" || fail "failed counter refused by the hook" "not refused as the failed counter: '$msg' $(journalctl -u rauc.service --after-cursor "$cur" --no-pager | tail -4 | tr '\n' ' ')"
fi
rm -f "$B2"
B3=$(place bundle-3.raucb)
if out=$(probe install "$B3" 3 2>&1); then
  [ "$(echo "$out" | head -1)" = rootfs.1 ] && pass "bundle-3 installs; RAUC wrote rootfs.1, read back" || fail "install bundle-3" "$out"
else fail "bundle-3 installs" "$out"; fi
as_user sg-update sh -c 'printf "1 3 2\n" > /data/spacegoat/update/state'
expect "sg-update makes rootfs.1 the boot target" probe active rootfs.1
as_user sg-update sh -c 'printf "switchedTo rootfs.1 3\n" > /data/spacegoat/update/marker'
complete; diag; sync; probe restart || { fail "restart" "refused"; poweroff; }
sleep 600
'''

STEP_TRIAL_CONFIRMED = r'''
[ "$(booted)" = rootfs.1 ] && pass "slot B starts on trial again" || fail "slot B" "$(booted)"
grep -qx 'counter=3' /etc/spacegoat/image && pass "slot B now holds counter 3" || fail "image counter" "$(cat /etc/spacegoat/image)"
[ "$(probe is-good | head -1)" = 0 ] && pass "RAUC reads the trial slot's boot-status back as not good" || fail "is-good read back (trial)" "$(probe is-good 2>&1)"
# A run of sg-update stopped right after a status answer: its confirming mark names the counter on trial, and the
# mark-good call was never made. The slot is not good, and its reading good would prove nothing anyway.
as_user sg-update sh -c 'umask 077; printf "confirming 3\n" > /data/spacegoat/update/confirming'
# The next run (no hub: the device is not paired) makes the call again without a status answer, and only its success
# confirms: state '3 - -', marks removed, no restart.
sleep 1; since=$(date '+%Y-%m-%d %H:%M:%S'); sleep 1
ustart
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-state B)" = good ] && pass "sg-update marked slot B good from its confirming mark, with no status answer" || fail "B good" "$(/usr/lib/spacegoat/qemu-boot-backend get-state B) $(journalctl -u spacegoat-update.service --since "$since" --no-pager | tail -4 | tr '\n' ' ')"
[ "$(probe is-good | head -1)" = 1 ] && pass "RAUC reads the running slot's boot-status back as good" || fail "is-good read back" "$(probe is-good 2>&1)"
[ "$(probe primary | head -1)" = rootfs.1 ] && pass "RAUC reads the primary slot back: rootfs.1" || fail "primary read back" "$(probe primary 2>&1)"
[ "$(cat /data/spacegoat/update/state)" = "3 - -" ] && pass "sg-update stored the confirmation after its mark-good call succeeded: state '3 - -'" || fail "confirm from the confirming mark" "state '$(cat /data/spacegoat/update/state)' $(journalctl -u spacegoat-update.service --since "$since" --no-pager | tail -4 | tr '\n' ' ')"
[ ! -e /data/spacegoat/update/marker ] && [ ! -e /data/spacegoat/update/confirming ] && pass "... and removed the switch marker and the confirming mark" || fail "marks removed" "$(ls /data/spacegoat/update)"
journalctl -u spacegoat-update.service --since "$since" --no-pager | grep -q 'lastResult installed' && pass "... with lastResult installed" || fail "lastResult installed" "$(journalctl -u spacegoat-update.service --since "$since" --no-pager | tail -3 | tr '\n' ' ')"
up=$(cut -d. -f1 /proc/uptime)
while [ "$up" -lt 300 ]; do sleep 5; up=$(cut -d. -f1 /proc/uptime); done
line=$(journalctl -u spacegoat-trial-watchdog.service -b --no-pager | grep 'spacegoat-trial-watchdog:' | tail -1)
echo "$line" | grep -q '(B) is good' && pass "the trial watchdog ran and left the good slot alone: ${line#*spacegoat-trial-watchdog: }" || fail "watchdog leaves good slot" "$line"
complete; diag; poweroff
sleep 600
'''

STEP_GOOD_STAYS = r'''
[ "$(booted)" = rootfs.1 ] && pass "the good slot B starts again at the next start" || fail "B stays" "$(booted)"
[ "$(cat /data/qemu-test-kept 2>/dev/null)" = kept ] && pass "the data partition still holds what slot A wrote" || fail "data kept" "missing"
# The updater's own rollback, through its RAUC binding: the slot that is not running good and the boot target.
expect "sg-update's rollback call goes through RAUC" probe rollback
[ "$(probe primary | head -1)" = rootfs.0 ] && pass "after the rollback RAUC names rootfs.0 as the next start" || fail "rollback primary" "$(probe primary 2>&1)"
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-state A)" = good ] && pass "after the rollback slot A is the good one" || fail "rollback A good" "$(/usr/lib/spacegoat/qemu-boot-backend get-state A)"
[ "$(/usr/lib/spacegoat/qemu-boot-backend get-state B)" = bad ] && [ "$(probe is-good | head -1)" = 0 ] && pass "after the rollback the running slot B is bad (Mark bad booted)" || fail "rollback B bad" "$(/usr/lib/spacegoat/qemu-boot-backend get-state B) $(probe is-good 2>&1)"
complete; diag; poweroff
sleep 600
'''

STEP_NOBUS = r'''
grep -q 'rauc.slot=B' /proc/cmdline && pass "slot B starts on trial" || fail "slot B on trial" "$(cat /proc/cmdline)"
systemctl stop dbus.socket dbus.service
busctl status >/dev/null 2>&1 && fail "the system bus is down" "busctl still answers" || pass "the system bus is down: neither RAUC nor logind answers"
note "a trial whose system bus is broken: only the trial watchdog can end it"
complete
'''

STEP_NODATA = r'''
grep -q 'rauc.slot=B' /proc/cmdline && pass "slot B starts on trial" || fail "slot B on trial" "$(cat /proc/cmdline)"
findmnt -n /data >/dev/null && fail "the data partition is not mounted" "it is" || pass "the data partition is not mounted (data.mount masked)"
note "a trial without its data partition: only the trial watchdog can end it"
complete
'''

STEP_NOTHING = r'''
fail "the system started" "a root that dm-verity does not vouch for was used"
poweroff
'''


def main():
    clean = os.path.join(WORK, "disk.img")
    disk = os.path.join(WORK, "run-disk.img")
    pristine = os.path.join(WORK, "verity-disk.img")
    for name in ("bundle-1.raucb", "bundle-2.raucb", "bundle-3.raucb"):
        os.makedirs(SHARE, exist_ok=True)
        shutil.copy(os.path.join(WORK, name), os.path.join(SHARE, name))
    subprocess.run(["cp", "--sparse=always", clean, disk], check=True)
    subprocess.run(["cp", "--sparse=always", clean, pristine], check=True)

    # QT_ONLY=initramfs: only the initramfs cases (start 7), on a fresh copy of the disk.
    if os.environ.get("QT_ONLY") != "initramfs":
        main_starts(disk, pristine)
    initramfs_starts(clean)
    failed = [r for r in RESULTS if not r[2]]
    print("%d/%d checks passed" % (len(RESULTS) - len(failed), len(RESULTS)))
    return 1 if failed else 0


def main_starts(disk, pristine):
    slot, console = start(disk, STEP_FIRST, "1-first")
    guest_results("1-first")
    asked = os.path.exists(os.path.join(SHARE, "result")) and "restart-asked" in open(os.path.join(SHARE, "result")).read()
    check("1-first", "the start ended in the restart sg-update asked for", asked and "reboot: Restarting system" in console, console[-400:])
    st = read_bootstate(disk)
    check("1-first", "the boot path holds B as the trial slot", st["try"] == "B" and st["tried"] == "0", str(st))

    # The trial watchdog alone: the updater's own activation is masked for this start (unpaired, it could not confirm,
    # and its restart at the end of the trial time would come before the watchdog is due).
    slot, console = start(disk, STEP_TRIAL_UNCONFIRMED, "2-trial",
                          extra="systemd.mask=spacegoat-update.timer systemd.mask=spacegoat-update-poll.timer systemd.mask=spacegoat-update.path")
    guest_results("2-trial")
    check("2-trial", "the boot path started B", slot == "B")
    wd = [l for l in console.splitlines() if "spacegoat-trial-watchdog:" in l]
    check("2-trial", "the trial watchdog restarted the device for the previous image",
          any("still on trial" in l for l in wd) and "reboot: Restarting system" in console, "\n".join(wd) or console[-400:])

    slot, console = start(disk, STEP_FALLBACK, "3-fallback")
    check("3-fallback", "the boot path started A (B's one trial was used)", slot == "A")
    guest_results("3-fallback")

    def left_by_watchdog(name, console):
        wd = [l for l in console.splitlines() if "spacegoat-trial-watchdog:" in l]
        check(name, "the trial watchdog restarted the device", any("still on trial" in l for l in wd) and "reboot: Restarting system" in console,
              "\n".join(wd) or console[-400:])
        st = read_bootstate(disk)
        check(name, "the boot path's next start is the previous slot (the trial was used)", st["try"] == "B" and st["tried"] == "1", str(st))

    def arm_trial():
        # What `Mark active` does through the backend: slot B, already written, for one more trial.
        st = read_bootstate(disk)
        st["try"], st["tried"] = "B", "0"
        write_bootstate(disk, st)

    arm_trial()
    slot, console = start(disk, STEP_NOBUS, "4a-nobus", timeout=900)
    guest_results("4a-nobus")
    left_by_watchdog("4a-nobus", console)
    arm_trial()
    slot, console = start(disk, STEP_NODATA, "4b-nodata", timeout=900, extra="systemd.mask=data.mount")
    guest_results("4b-nodata")
    left_by_watchdog("4b-nodata", console)
    arm_trial()

    slot, console = start(disk, STEP_TRIAL_CONFIRMED, "4-confirm")
    check("4-confirm", "the boot path started B", slot == "B")
    guest_results("4-confirm")
    check("4-confirm", "no restart: the start ended in the poweroff", "reboot: Power down" in console, console[-400:])

    slot, console = start(disk, STEP_GOOD_STAYS, "5-good")
    check("5-good", "the boot path started B", slot == "B")
    guest_results("5-good")
    st = read_bootstate(disk)
    check("5-good", "the boot path holds A as the good slot after the rollback", st["good"] == "A" and st["try"] == "-", str(st))

    # A flipped byte in slot A's root, at 1024 (inside the squashfs superblock, the first block the kernel reads).
    root_a, _ = parts(pristine)["root-a"]
    with open(pristine, "r+b") as f:
        f.seek(root_a + 1024)
        b = f.read(1)
        f.seek(root_a + 1024)
        f.write(bytes([b[0] ^ 0x01]))
    slot, console = start(pristine, STEP_NOTHING, "6-verity", timeout=900, slot="A")
    check("6-verity", "dm-verity reports the corrupted block",
          "dm-verity" in console and "corrupted" in console,
          "\n".join(l for l in console.splitlines() if "verity" in l.lower())[-800:] or console[-600:])
    check("6-verity", "the system never started from it (no step ran, the start ended)",
          not os.path.exists(os.path.join(SHARE, "result")) and "SpaceGoat QEMU test step" not in console)



def initramfs_starts(clean):
    # The initramfs of this layer never starts a root without dm-verity: no sg.root=, or a root= that is not the verity
    # device, stops the start.
    m3 = os.path.join(WORK, "m3-disk.img")
    subprocess.run(["cp", "--sparse=always", clean, m3], check=True)
    _, _, verity_arg = slot_files(m3, "A")
    for name, append, said in (
            ("7a-no-sg-root", "console=ttyAMA0 panic=5 ro root=/dev/vda4 rootfstype=squashfs rauc.slot=A",
             "spacegoat: no sg.root= on the command line"),
            ("7b-plain-root", "console=ttyAMA0 panic=5 ro root=/dev/vda4 rootfstype=squashfs sg.root=PARTLABEL=root-a rauc.slot=A " + verity_arg,
             "is not the dm-verity device")):
        slot, console = start(m3, STEP_NOTHING, name, timeout=900, slot="A", append=append)
        check(name, "the initramfs refuses to start a root without dm-verity, and says why",
              said in console and "Rebooting automatically due to panic" in console,
              "\n".join(l for l in console.splitlines() if "spacegoat" in l or "panic" in l.lower())[-600:] or console[-600:])
        check(name, "the system never started (no step ran)",
              not os.path.exists(os.path.join(SHARE, "result")) and "SpaceGoat QEMU test step" not in console)

    failed = [r for r in RESULTS if not r[2]]
    print("%d/%d checks passed" % (len(RESULTS) - len(failed), len(RESULTS)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
