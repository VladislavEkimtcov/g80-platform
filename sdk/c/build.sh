#!/usr/bin/env bash
# build.sh — build libg80app.a (spec 20 §1).
#   sdk/c/build.sh          both flavours + demo
#   sdk/c/build.sh target   build/sdk/libg80app.a + build/sdk/demo (i686, xlink + symcheck)
#   sdk/c/build.sh host     build/host/sdk/libg80app.a + build/host/sdk/demo (ASan/UBSan, headless)
set -euo pipefail
SDK="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SDK/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"

SRCS=(g80_log g80_json g80_keys g80_draw g80_side g80_file g80_jukebox g80_rng g80app)
what="${1:-all}"

build_target() {
    local out="$REPO/build/sdk" objs=() s
    mkdir -p "$out/obj"
    for s in "${SRCS[@]}"; do
        xcc -c "$SDK/$s.c" -I"$SDK" -o "$out/obj/$s.o"
        objs+=("$out/obj/$s.o")
    done
    rm -f "$out/libg80app.a.tmp"
    "$G80_LLVM/llvm-ar" rcs "$out/libg80app.a.tmp" "${objs[@]}"
    mv -f "$out/libg80app.a.tmp" "$out/libg80app.a"
    xcc -c "$SDK/demo/demo.c" -I"$SDK" -o "$out/obj/demo.o"
    xlink "$out/demo" "$out/obj/demo.o" "$out/libg80app.a" -- X11 cairo freetype m rt
    echo "target: $out/libg80app.a $out/demo"
}

build_host() {
    local out="$REPO/build/host/sdk" objs=() s
    mkdir -p "$out/obj"
    for s in "${SRCS[@]}"; do
        hcc -c "$SDK/$s.c" -I"$SDK" -o "$out/obj/$s.o"
        objs+=("$out/obj/$s.o")
    done
    rm -f "$out/libg80app.a.tmp"
    ar rcs "$out/libg80app.a.tmp" "${objs[@]}" 2>/dev/null
    mv -f "$out/libg80app.a.tmp" "$out/libg80app.a"
    # shellcheck disable=SC2046
    hcc -o "$out/demo" "$SDK/demo/demo.c" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)
    echo "host: $out/libg80app.a $out/demo"
}

case "$what" in
    target) build_target ;;
    host) build_host ;;
    all) build_host; build_target ;;
    *) echo "usage: build.sh [all|host|target]" >&2; exit 2 ;;
esac
