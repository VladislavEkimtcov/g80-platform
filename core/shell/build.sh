#!/bin/bash
# Target build of the AppXMData shell (spec 10 §8): build/shell/AppXMData, i386 ELF.
#   build.sh             build + NEEDED check + sha256
#   build.sh --bitmaps   also regenerate shell_bitmaps.h (host cairo + Noto Sans, third_party/fonts)
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
OUT="$REPO/build/shell"
mkdir -p "$OUT/obj"

if [ "${1:-}" = "--bitmaps" ] || [ ! -f "$HERE/shell_bitmaps.h" ]; then
    env -u CPATH -u C_INCLUDE_PATH -u CPLUS_INCLUDE_PATH \
        clang -O1 -o "$OUT/mkbitmaps" "$HERE/tools/mkbitmaps.c" $(pkg-config --cflags --libs cairo freetype2)
    F="$REPO/third_party/fonts/noto-sans"
    "$OUT/mkbitmaps" "$F/NotoSans-Bold.ttf" "$F/NotoSans-Regular.ttf" > "$OUT/shell_bitmaps.h.new"
    mv "$OUT/shell_bitmaps.h.new" "$HERE/shell_bitmaps.h"
    echo "build: regenerated shell_bitmaps.h"
fi

xcc -c "$HERE/shell_core.c" -o "$OUT/obj/shell_core.o"
xcc -c "$HERE/shell_main.c" -o "$OUT/obj/shell_main.o"
# -z now: every libdbus/libc symbol is bound at exec time, so --selftest proves the whole link.
xlink "$OUT/AppXMData.new" -z now "$OUT/obj/shell_core.o" "$OUT/obj/shell_main.o" -- dbus dl

if ! shell_needed_check "$OUT/AppXMData.new"; then
    rm -f "$OUT/AppXMData.new"
    exit 1
fi
mv "$OUT/AppXMData.new" "$OUT/AppXMData"
file "$OUT/AppXMData"
shasum -a 256 "$OUT/AppXMData"
