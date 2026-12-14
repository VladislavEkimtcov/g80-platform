#!/usr/bin/env bash
# Build the can0 stand-in for the emulated head unit (SHIMS.md R14) on the macOS host:
#   g80emu_can.ko  out-of-tree module for Linux 2.6.37.6.10.8.DHAVN.7.65-1.1, freestanding,
#                  clang --target=i686-linux-gnu -mregparm=3 (same recipe as ../gps_uart/build.sh)
#   cansend_g80    guest test tool (send / candump-like dump), xcc + xlink from apps/tools/toolchain.sh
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
clang "${KCFLAGS[@]}" -c "$HERE/g80emu_can.c" -o "$OUT/g80emu_can.ko"

# shellcheck source=../../../apps/tools/toolchain.sh
source "$HERE/../../../apps/tools/toolchain.sh"
xcc -Werror -c "$HERE/cansend_g80.c" -o "$OUT/cansend_g80.o"
set +u   # toolchain.sh expands an empty libs array (bash 3.2 + nounset)
xlink "$OUT/cansend_g80" "$OUT/cansend_g80.o" --
set -u
rm -f "$OUT/cansend_g80.o"
ls -l "$OUT/g80emu_can.ko" "$OUT/cansend_g80"
