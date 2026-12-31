#!/usr/bin/env bash
# test.sh: host tests of core/sound (about 10 s)
set -euo pipefail
D="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"; REPO="$(cd "$D/../.." && pwd)"
"$D/build.sh" host
P="${G80_UPMIX:-$HOME/g80/g80-upmix}/rt"; o="$REPO/build/host/sound"
if [ -f "$P/upmix.c" ]; then
    arch=(arm64); [ "$(uname -s)" = Darwin ] && arch=(arm64 x86_64) || arch=("")
    for a in "${arch[@]}"; do
        f=(-std=gnu99 -O2 -ffp-contract=off); [ -z "$a" ] || f+=(-arch "$a")
        clang "${f[@]}" -I"$D" -o "$o/new" "$D/golden.c" "$D/upmix.c" -lm; clang "${f[@]}" -DPROTO -I"$P" -o "$o/old" "$D/golden.c" "$P/upmix.c" "$P/up_net_cpu.c" -lm
        "$o/new" > "$o/new.f32"; "$o/old" > "$o/old.f32"
        cmp "$o/new.f32" "$o/old.f32" && echo "  PASS golden ${a:-host}: the same as the prototype, $(wc -c < "$o/new.f32" | tr -d ' ') bytes"
    done
else echo "  (no g80-upmix beside this repository: not compared)"; fi
exec python3 "$D/test_sound.py"
