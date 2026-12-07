#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The build refuses to start when the installed build tools are not the versions recorded in build-tools (the ones
# build-env.sh installs from the image's own snapshot): build-rootfs.sh --check-tools, with a stand-in dpkg-query.
# Runs anywhere with a POSIX sh.
set -u
here=$(cd "$(dirname "$0")" && pwd)
build="$here/../build-rootfs.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/bin"
# dpkg-query -W -f=... <packages>: answers from $work/installed, one `package version` per line.
cat > "$work/bin/dpkg-query" <<'STUB'
#!/bin/sh
shift 2
for p in "$@"; do grep "^$p " "$INSTALLED" || true; done
STUB
chmod 0755 "$work/bin/dpkg-query"
recorded=$(sed -e 's/#.*//' -e '/^ *$/d' "$here/../build-tools")

failed=0
checked=0
run() { # <expect: pass|refuse> <what>
  checked=$((checked + 1))
  PATH="$work/bin:$PATH" INSTALLED="$work/installed" sh "$build" --check-tools > "$work/out" 2>&1
  rc=$?
  if [ "$1" = pass ] && [ "$rc" -eq 0 ]; then return; fi
  if [ "$1" = refuse ] && [ "$rc" -ne 0 ] && grep -q 'build tools' "$work/out"; then return; fi
  failed=$((failed + 1))
  echo "FAIL: $2 (exit $rc, expected $1)"
  sed 's/^/  /' "$work/out"
}

printf '%s\n' "$recorded" > "$work/installed"
run pass 'the recorded versions'
printf '%s\n' "$recorded" | sed '1s/ .*/ 0.0-other/' > "$work/installed"
run refuse 'one tool at another version'
printf '%s\n' "$recorded" | sed '1d' > "$work/installed"
run refuse 'one tool missing'
: > "$work/installed"
run refuse 'no tools at all'
[ -n "$recorded" ] && checked=$((checked + 1)) || { failed=$((failed + 1)); echo "FAIL: build-tools records nothing"; }

echo "$((checked - failed))/$checked checks passed"
[ "$failed" -eq 0 ]
