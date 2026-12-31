#!/usr/bin/env bash
# build.sh — build the public sysroot (if missing), C SDK, shell, and launcher, then verify symbols.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SYSROOT="$REPO/tools/sysroot/build/sysroot"

if [ ! -d "$SYSROOT/usr/include" ] || [ ! -d "$SYSROOT/usr/lib/gcc/i686-linux-gnu/4.6" ]; then
    "$REPO/tools/sysroot/make_sysroot.sh"
fi

# shellcheck source=tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
dbus_header_check   # the unit's libdbus 1.4.20 headers, never the sysroot's Ubuntu 1.4.18

"$REPO/sdk/c/build.sh"
"$REPO/core/shell/build.sh"
"$REPO/core/launcher/build.sh"
"$REPO/core/sound/build.sh"

symcheck "$REPO/build/shell/AppXMData"
shell_needed_check "$REPO/build/shell/AppXMData"
symcheck "$REPO/build/launcher/g80launcher"
