#!/usr/bin/env bash
# Compile the iBox virtual V4L2 video interposer (v4l2_ibox) to i386 objects.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
OUT="${1:?usage: build.sh <out dir>}"

mkdir -p "$OUT"
CC=(clang --target=i686-linux-gnu --sysroot="$FW/rootfs"
    -fPIC -O2 -Wall -Wextra -fno-stack-protector
    -Wa,-mrelax-relocations=no)

"${CC[@]}" -c "$HERE/v4l2_ibox.c" -o "$OUT/v4l2_ibox.o"
echo "Compiled $OUT/v4l2_ibox.o"
