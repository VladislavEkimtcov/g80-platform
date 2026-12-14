#!/usr/bin/env bash
# Compile the iBox MOST stand-in (ibox_most) to an i386 object; the guest links it.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
OUT="${1:?usage: build.sh <out dir>}"
mkdir -p "$OUT"
clang --target=i686-linux-gnu --sysroot="$FW/rootfs" -fPIC -O2 -Wall -Wextra -fno-stack-protector \
  -Wa,-mrelax-relocations=no -c "$HERE/ibox_most.c" -o "$OUT/ibox_most.o"
echo "Compiled $OUT/ibox_most.o"
