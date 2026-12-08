#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The common layer of every SpaceGoat Linux image: a Debian root file system from the pinned snapshot (snapshot),
# with RAUC, its handlers and bus policy, the updater's user and units, the data partition's mounts, the trial
# watchdog, and an initramfs that opens the root through dm-verity. A model's recipe calls it with its name, its boot
# path and its slots, and builds its boot partition and disk around what comes out (images/README.md).
#
#   build-rootfs.sh --out DIR --model NAME --counter N --version X.Y.Z --bootloader B --slots FILE --keyring FILE
#                   [--handlers FILE] [--programs DIR] [--overlay DIR]... [--packages a,b] [--arch arm64]
#                   [--family gosterge] [--trial-seconds 600] [--production] [--check-only]
#
# Out: rootfs.img (squashfs, then its dm-verity hash tree from `hash_offset`), verity.env (ROOT_HASH, HASH_OFFSET,
# DATA_SIZE), vmlinuz and initrd.img (the kernel the image carries), image (the description it embeds),
# packages.txt (every package and version in it) and tool-versions.txt (the build tools that shaped it).
#
# --keyring    the RAUC keyring the image trusts (PEM). --production refuses a file named `test-`, one with no PEM
#              certificate, and one holding any published test key under any name (refuse-test-keys.sh).
# --programs   files put in /usr/local/bin (sg-update, sg-display, ...). --production needs sg-update there, and
#              refuses one that embeds a published release key under any id (refuse-test-keys.sh --sg-update).
# --overlay    a directory copied over the root after the common layer (a model's files; the QEMU test's). A model's
#              overlay gives /usr/lib/spacegoat/boot-trial, the trial watchdog's hook (images/README.md, "The trial").
# --trial-seconds  the updater's trial time; the trial watchdog's first run is due at 1.5 times it (one value for both).
# --check-only check the arguments, the production rules included, and stop: nothing is downloaded or built.
#
# Needs root (mmdebstrap --mode=root), the tools build-env.sh installs from the same snapshot, and the network to
# snapshot.debian.org.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

out= model= counter= version= bootloader= slots= keyring= handlers= programs= packages_extra= arch=arm64
family=gosterge production=0 check_only=0 check_tools=0 overlays= trial_seconds=600
die() { echo "build-rootfs: $1" >&2; exit 1; }
while [ $# -gt 0 ]; do
  case $1 in
    --out) out=$2; shift 2 ;;
    --model) model=$2; shift 2 ;;
    --counter) counter=$2; shift 2 ;;
    --version) version=$2; shift 2 ;;
    --bootloader) bootloader=$2; shift 2 ;;
    --slots) slots=$2; shift 2 ;;
    --handlers) handlers=$2; shift 2 ;;
    --keyring) keyring=$2; shift 2 ;;
    --programs) programs=$2; shift 2 ;;
    --overlay) overlays="$overlays $2"; shift 2 ;;
    --packages) packages_extra=$2; shift 2 ;;
    --arch) arch=$2; shift 2 ;;
    --family) family=$2; shift 2 ;;
    --trial-seconds) trial_seconds=$2; shift 2 ;;
    --production) production=1; shift ;;
    --check-only) check_only=1; shift ;;
    --check-tools) check_tools=1; shift ;;
    *) die "unknown argument: $1" ;;
  esac
done

# The build tools at the versions recorded in build-tools (build-env.sh installs exactly those from the snapshot): a
# build with other tools could give other bytes for the same recipe, so it does not start.
tools_match() {
  sed -e 's/#.*//' -e '/^ *$/d' "$here/build-tools" | sort > "$tmp_tools/recorded"
  [ -s "$tmp_tools/recorded" ] || { echo "build-rootfs: build-tools records nothing" >&2; return 1; }
  dpkg-query -W -f='${Package} ${Version}\n' $(cut -d' ' -f1 "$tmp_tools/recorded") 2>/dev/null | sort > "$tmp_tools/installed"
  if ! cmp -s "$tmp_tools/recorded" "$tmp_tools/installed"; then
    echo "build-rootfs: the installed build tools are not the recorded ones (images/common/build-tools); run build-env.sh:" >&2
    diff "$tmp_tools/recorded" "$tmp_tools/installed" >&2 || true
    return 1
  fi
}
if [ "$check_tools" = 1 ]; then
  tmp_tools=$(mktemp -d)
  trap 'rm -rf "$tmp_tools"' EXIT
  tools_match || die "the build tools differ from build-tools"
  echo "build-rootfs: the build tools are the recorded ones"
  exit 0
fi

printf '%s\n' "$model" | grep -Eqx '[a-z0-9][a-z0-9-]{1,31}' || die "--model must be a model name of spec/update.md section 2"
# At most 2^53 - 1 (spec/update.md section 2): a greater one, even of 16 digits, is one the updater and install-check
# refuse, and the image could never be updated past.
printf '%s\n' "$counter" | grep -Eqx '0|[1-9][0-9]{0,15}' && { [ "${#counter}" -lt 16 ] || [ "$counter" -le 9007199254740991 ]; } ||
  die "--counter must be a counter from 0 to 9007199254740991 (0 for a build that is not a release)"
printf '%s\n' "$version" | grep -Eqx '[0-9]{1,4}\.[0-9]{1,4}\.[0-9]{1,4}' || die "--version must be X.Y.Z"
[ "$family" = gosterge ] || [ "$family" = hub ] || die "--family is gosterge or hub"
printf '%s\n' "$trial_seconds" | grep -Eqx '[1-9][0-9]{1,4}' && [ "$trial_seconds" -ge 60 ] && [ "$trial_seconds" -le 86400 ] ||
  die "--trial-seconds is 60 to 86400 (the updater's own range)"
[ -n "$bootloader" ] || die "--bootloader is the model's (RAUC's bootloader= value)"
[ -n "$slots" ] && [ -r "$slots" ] || die "--slots names the model's [slot.*] sections"
[ -z "$handlers" ] || [ -r "$handlers" ] || die "--handlers cannot be read"
[ -n "$keyring" ] && [ -r "$keyring" ] || die "--keyring names the RAUC keyring (PEM)"
[ -z "$programs" ] || [ -d "$programs" ] || die "--programs is not a directory"
for o in $overlays; do [ -d "$o" ] || die "--overlay $o is not a directory"; done

# ---- the production rules: a production image never carries a test key, by the key and not by its name ----
keyring_name=$(basename "$keyring")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if [ "$production" = 1 ]; then
  case $keyring_name in
    test-*) die "a production image never trusts a keyring named test- ($keyring_name): name the production keyring" ;;
  esac
  # Every certificate in the keyring against the published test keys (refuse-test-keys.sh); a keyring with none is
  # refused too, since nothing in it could be checked.
  sh "$here/refuse-test-keys.sh" --keyring "$keyring" ||
    die "a production image never trusts a published test key, nor a keyring with no certificate: see above"
  [ -n "$programs" ] && [ -f "$programs/sg-update" ] || die "a production image carries the updater: --programs has no sg-update"
  ! grep -aq 'test-release-' "$programs/sg-update" ||
    die "a production image never embeds the published test release keys: sg-update was built with release-keys/test.keys"
  sh "$here/refuse-test-keys.sh" --sg-update "$programs/sg-update" ||
    die "a production image never embeds a published release key, whatever its id: see above"
  # The trial watchdog asks the model's boot-trial hook; without one it only logs, and a trial that never confirms is
  # never left (images/README.md, "The trial").
  # The hook the image ends up with: overlays are copied in order, so the last one that has the file decides, and the
  # copy keeps it executable only when it is (copy_tree's mode X).
  hook=0
  for o in "$here/rootfs" $overlays; do
    if [ -e "$o/usr/lib/spacegoat/boot-trial" ] || [ -L "$o/usr/lib/spacegoat/boot-trial" ]; then
      if [ -f "$o/usr/lib/spacegoat/boot-trial" ] && [ ! -L "$o/usr/lib/spacegoat/boot-trial" ] && [ -x "$o/usr/lib/spacegoat/boot-trial" ]; then hook=1; else hook=0; fi
    fi
  done
  [ "$hook" = 1 ] || die "a production image needs the model's boot-trial hook (usr/lib/spacegoat/boot-trial in an --overlay): without it the trial watchdog cannot end a trial"
else
  echo "build-rootfs: a TEST image (not --production): it may trust the test keyring and the test release keys"
fi
[ "$check_only" = 0 ] || exit 0

# ---- the build ----
[ -n "$out" ] || die "--out names the output directory"
[ "$(id -u)" = 0 ] || die "needs root (mmdebstrap --mode=root)"
tmp_tools=$tmp
tools_match || die "the build tools differ from build-tools"
. "$here/snapshot"
SOURCE_DATE_EPOCH=$(date -u -d "$(echo "$SNAPSHOT" | sed -E 's/^([0-9]{4})([0-9]{2})([0-9]{2})T([0-9]{2})([0-9]{2})([0-9]{2})Z$/\1-\2-\3T\4:\5:\6Z/')" +%s)
export SOURCE_DATE_EPOCH
mkdir -p "$out"
out=$(cd "$out" && pwd)
tree="$tmp/tree"
mkdir -p "$tree"

packages=$(sed -e 's/#.*//' -e '/^ *$/d' "$here/packages" | tr '\n' ',')$packages_extra
packages=${packages%,}

# What goes into the root, owned by root, modes normalised (a checkout's umask does not reach the image), one time.
stage="$tmp/stage"
mkdir -p "$stage/overlay" "$stage/programs" "$stage/units"
copy_tree() { (cd "$1" && tar --sort=name --owner=0 --group=0 --numeric-owner --mode='u+rwX,go+rX,go-w' \
  --mtime="@$SOURCE_DATE_EPOCH" -cf - .) | (cd "$2" && tar -xpf -); }
copy_tree "$here/rootfs" "$stage/overlay"
for o in $overlays; do copy_tree "$o" "$stage/overlay"; done
[ -z "$programs" ] || copy_tree "$programs" "$stage/programs"
for u in spacegoat-update.service spacegoat-update.path spacegoat-update.timer spacegoat-update-poll.timer spacegoat-display.service; do
  cp "$repo/boards/linux/deploy/$u" "$stage/units/$u"
done
cp "$slots" "$stage/slots"
if [ -n "$handlers" ]; then cp "$handlers" "$stage/handlers"; else : > "$stage/handlers"; fi
cp "$keyring" "$stage/$keyring_name"
printf 'family=%s\nmodel=%s\ncounter=%s\nversion=%s\n' "$family" "$model" "$counter" "$version" > "$stage/image"
printf 'MODEL=%s\nBOOTLOADER=%s\nKEYRING=%s\nTRIAL_SECONDS=%s\n' "$model" "$bootloader" "$keyring_name" "$trial_seconds" > "$stage/env"
cp "$here/customize.sh" "$stage/customize.sh"

archive=http://snapshot.debian.org/archive
mmdebstrap --mode=root --variant=minbase --arch="$arch" --include="$packages" \
  --aptopt='Acquire::Check-Valid-Until "false"' --aptopt='APT::Install-Recommends "false"' \
  --customize-hook="mkdir -p \"\$1/tmp/sg\" && cp -a '$stage/.' \"\$1/tmp/sg/\"" \
  --customize-hook='chroot "$1" /bin/sh /tmp/sg/customize.sh' \
  --customize-hook="chroot \"\$1\" dpkg-query -W -f='\${Package} \${Version}\n' > '$out/packages.txt'" \
  --customize-hook='rm -rf "$1/tmp/sg"' \
  "$SUITE" "$tree/" \
  "deb $archive/debian/$SNAPSHOT $SUITE main" \
  "deb $archive/debian/$SNAPSHOT $SUITE-updates main" \
  "deb $archive/debian-security/$SNAPSHOT $SUITE-security main"

# What changes from one build to the next and is not the system: caches, logs, ids made at install time.
rm -rf "$tree/var/lib/apt/lists/"* "$tree/var/cache/apt/"*.bin "$tree/var/cache/ldconfig/aux-cache" \
  "$tree/var/log/"* "$tree/var/lib/dbus/machine-id" "$tree/var/lib/systemd/random-seed" "$tree/etc/ssh/ssh_host_"*
: > "$tree/etc/machine-id"
# The resolver is the device's, never the build machine's (mmdebstrap brings the machine's in): a fixed link to
# /run/resolv.conf, which the model's network service writes (NetworkManager with rc-manager=file follows the link).
# A model overlay that ships its own etc/resolv.conf keeps it.
if [ -e "$stage/overlay/etc/resolv.conf" ] || [ -L "$stage/overlay/etc/resolv.conf" ]; then
  rm -f "$tree/etc/resolv.conf"
  cp -P "$stage/overlay/etc/resolv.conf" "$tree/etc/resolv.conf"
else
  rm -f "$tree/etc/resolv.conf"
  ln -s /run/resolv.conf "$tree/etc/resolv.conf"
fi

cp "$tree/boot/vmlinuz-"* "$out/vmlinuz"
cp "$tree/boot/initrd.img-"* "$out/initrd.img"
cp "$tree/etc/spacegoat/image" "$out/image"

rm -f "$out/rootfs.img"
# SOURCE_DATE_EPOCH sets the file system's time and every file's.
mksquashfs "$tree" "$out/rootfs.img" -noappend -comp zstd -b 131072 -reproducible -no-xattrs -quiet -no-progress
size=$(stat -c %s "$out/rootfs.img")
data_size=$(( (size + 4095) / 4096 * 4096 ))
truncate -s "$data_size" "$out/rootfs.img"
# The salt and the hash tree's id are fixed by the model and the counter: the same recipe gives the same tree.
salt=$(printf 'spacegoat-verity:%s:%s' "$model" "$counter" | sha256sum | cut -c1-64)
uuid=$(printf 'spacegoat-verity-uuid:%s:%s' "$model" "$counter" | sha256sum |
  sed -E 's/^(.{8})(.{4}).(.{3}).(.{3})(.{12}).*/\1-\2-4\3-8\4-\5/')
root_hash=$(veritysetup format "$out/rootfs.img" "$out/rootfs.img" --hash-offset="$data_size" \
  --data-block-size=4096 --hash-block-size=4096 --salt="$salt" --uuid="$uuid" | sed -n 's/^Root hash:[[:space:]]*//p')
printf '%s\n' "$root_hash" | grep -Eqx '[0-9a-f]{64}' || die "veritysetup gave no root hash"
printf 'ROOT_HASH=%s\nHASH_OFFSET=%s\nDATA_SIZE=%s\n' "$root_hash" "$data_size" "$data_size" > "$out/verity.env"
# The tools that shaped these bytes (build-env.sh installs them from the same snapshot).
sh "$here/tool-versions.sh" > "$out/tool-versions.txt"
echo "build-rootfs: $out/rootfs.img, root hash $root_hash"
