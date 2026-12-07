#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# The installed versions of the tools that shape the root's bytes, the packages of build-tools, one `package version`
# per line (build-rootfs.sh writes them to tool-versions.txt next to its output; reproducible_test.sh compares them).
here=$(cd "$(dirname "$0")" && pwd)
dpkg-query -W -f='${Package} ${Version}\n' $(sed -e 's/#.*//' -e '/^ *$/d' "$here/build-tools" | cut -d' ' -f1) 2>/dev/null | sort
