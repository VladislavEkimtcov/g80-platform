#!/usr/bin/env bash
# build.sh: g80-sound (spec 30 section 14).   core/sound/build.sh [target|host]   -> build/sound/g80-sound, build/host/sound/g80-sound (ASan, UBSan)
set -euo pipefail
D="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; REPO="$(cd "$D/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
if [ "${1:-target}" = host ]; then
    out="$REPO/build/host/sound"; mkdir -p "$out"
    hcc -Wall -Wextra -o "$out/g80-sound" "$D/g80_sound.c" "$D/upmix.c" -lm -lpthread
    echo "host: $out/g80-sound"; exit 0
fi
out="$REPO/build/sound"; mkdir -p "$out"
for s in g80_sound upmix; do xcc -O2 -mstackrealign -Wall -Wextra -c "$D/$s.c" -o "$out/$s.o"; done     # mstackrealign: threads of an old libc
xlink "$out/g80-sound" "$out/g80_sound.o" "$out/upmix.o" -- m pthread rt dl
symcheck "$out/g80-sound"
echo "target: $out/g80-sound ($(wc -c < "$out/g80-sound") bytes) NEEDED: $(elf_needed "$out/g80-sound" | tr '\n' ' ')"
