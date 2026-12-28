#!/usr/bin/env bash
# build.sh — g80launcher (spec 30 §7).
#   core/launcher/build.sh          target: build/launcher/g80launcher (i686, xlink + symcheck)
#   core/launcher/build.sh host     host:   build/host/launcher/g80launcher (ASan/UBSan, headless only)
#                                           + build/host/launcher/tapp (test app)
set -euo pipefail
L="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$L/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
SDK="$REPO/sdk/c"
SRCS=(launcher shellproto manifest media host appop svc audio keys keydev bt btdev ui switcher popup win_x11 win_headless)
what="${1:-target}"

build_target() {
    local out="$REPO/build/launcher" objs=() s
    [ -f "$REPO/build/sdk/libg80app.a" ] || "$SDK/build.sh" target
    mkdir -p "$out/obj"
    for s in "${SRCS[@]}"; do
        xcc -c "$L/$s.c" $("$SDK/flags.sh" target-cflags) -o "$out/obj/$s.o"
        objs+=("$out/obj/$s.o")
    done
    # shellcheck disable=SC2046
    xlink "$out/g80launcher.tmp" "${objs[@]}" "$("$SDK/flags.sh" target-lib)" -- $("$SDK/flags.sh" target-xlibs) dl
    mv -f "$out/g80launcher.tmp" "$out/g80launcher"
    # the installer's version gate reads /usr_data/g80/launcher/VERSION (spec 70 section 4.2)
    sed -n 's/^#define L_VERSION *"\(.*\)"$/\1/p' "$L/launcher.h" > "$out/VERSION"
    [ -s "$out/VERSION" ] || { echo "build.sh: no L_VERSION in launcher.h" >&2; exit 1; }
    echo "NEEDED: $(elf_needed "$out/g80launcher" | tr '\n' ' ')"
    echo "target: $out/g80launcher ($(wc -c < "$out/g80launcher") bytes, sha256 $(shasum -a 256 "$out/g80launcher" | cut -c1-16)…)"
}

build_host() {
    local out="$REPO/build/host/launcher" srcs=() s
    [ -f "$REPO/build/host/sdk/libg80app.a" ] || "$SDK/build.sh" host
    mkdir -p "$out"
    for s in "${SRCS[@]}"; do srcs+=("$L/$s.c"); done
    # shellcheck disable=SC2046
    hcc -o "$out/g80launcher" "${srcs[@]}" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)
    hcc -o "$out/tapp" "$L/testapps/tapp.c"
    echo "host: $out/g80launcher $out/tapp"
}

case "$what" in
    target) build_target ;;
    host) build_host ;;
    all) build_host; build_target ;;
    *) echo "usage: build.sh [target|host|all]" >&2; exit 2 ;;
esac
