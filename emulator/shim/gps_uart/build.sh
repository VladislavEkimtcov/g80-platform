#!/usr/bin/env bash
# Build out-of-tree Linux 2.6.37.6.10.8.DHAVN.7.65-1.1 GPS UART kernel module (.ko)
# on the macOS host using clang --target=i686-linux-gnu -mregparm=3 (SHIMS.md).
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="${1:?usage: build.sh <out dir>}"
mkdir -p "$OUT"

KCFLAGS=(
  --target=i686-linux-gnu
  -mregparm=3
  -fno-pic -fno-pie -fno-common -fno-stack-protector -ffreestanding -fno-addrsig
  -mno-mmx -mno-sse -mno-sse2
  -Wa,-mrelax-relocations=no
  -O2 -Wall -Wextra -Werror
)

clang "${KCFLAGS[@]}" -c "$HERE/g80emu_gps.c" -o "$OUT/g80emu_gps.ko"
ls -l "$OUT/g80emu_gps.ko"
