#!/usr/bin/env bash
# Compile the EGL/GLES2 stand-in (SHIMS.md R7) to i386 objects on the host.
# The guest's gcc cannot compile (cc1 lacks libgmp) but it can link, so the
# final link runs in the guest:  see `g80emu gl-install`.
#
#   build.sh <out dir>      -> <out>/g80gl_egl.o  <out>/g80gl_gles2.o
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
OUT="${1:?usage: build.sh <out dir>}"
X11INC="${G80_X11_INC:-$(brew --prefix 2>/dev/null)/include}"   # host Xlib headers (brew install libx11)
[ -f "$X11INC/X11/Xlib.h" ] || { echo "Xlib headers not found in $X11INC (brew install libx11)" >&2; exit 1; }
mkdir -p "$OUT"
CC=(clang --target=i686-linux-gnu --sysroot="$FW/rootfs" -idirafter "$X11INC"
    -fPIC -O2 -Wall -Wextra -fno-stack-protector
    -Wa,-mrelax-relocations=no)   # the guest ld (2.20) predates R_386_GOT32X
"${CC[@]}" -c "$HERE/egl.c" -o "$OUT/g80gl_egl.o"
"${CC[@]}" -c "$HERE/gles2.c" -o "$OUT/g80gl_gles2.o"
ls -l "$OUT"/g80gl_*.o
