#!/bin/bash
# build_pkgs.sh — the packages the emulator test installs, rebuilt only when something they are made of changed.
#
#   tests/build_pkgs.sh [--rebuild] <out dir> <log dir> <app id>...      (called by tests/emulator_e2e.sh)
#
# Puts core.g80pkg and one .g80pkg per app into <out dir>; prints a line per package ("reused" or "built"). The
# package files are kept in build/e2e_pkgs/<name>-<key>/; the key is a SHA-256 over the CONTENT of everything that
# goes into the package, committed or not (never over dates, versions or commit ids):
#   * all files of the app's repo, of g80-safety and of this platform (without tests/, emulator/, docs/, specs/,
#     examples/, .github/ and *.md, which no build reads), the built libg80safety.a the apps link, the compiler,
#     the linker and python; for the core package also the firmware files it is checked against
#   * so an edit, a revert or another branch gives another key, and going back finds the old package again.
# When anything has to be built, the platform is built first: the apps link its libg80app.a.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
APPS_DIR=${G80_APPS_DIR:-$(cd "$repo/.." && pwd)}
SAFETY=${G80_SAFETY:-$APPS_DIR/g80-safety}
export G80_PLATFORM=$repo G80_SAFETY=$SAFETY
FW=${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}
STORE=$repo/build/e2e_pkgs
REBUILD=0; [ "${1:-}" = --rebuild ] && { REBUILD=1; shift; }
out=$1; log=$2; shift 2
mkdir -p "$out" "$log" "$STORE"
die() { echo "$*" >&2; exit 1; }

tree_sum() {   # <repo dir> [git pathspec...]: one "<sha256> <mode> <path>" line per file, committed or not
    local d=$1; shift
    [ -d "$d" ] || { echo "none $d"; return; }
    ( cd "$d" && git ls-files -z -co --exclude-standard -- "$@" | while IFS= read -r -d '' f; do
        [ -f "$f" ] && printf '%s\0' "$f"; done | xargs -0 shasum -a 256
      git ls-files -z -co --exclude-standard -- "$@" | xargs -0 stat -f '%Lp %N' 2>/dev/null )
}
platform_sum() { tree_sum "$repo" . ':!tests' ':!emulator' ':!docs' ':!specs' ':!examples' ':!.github' ':!*.md'; }
tools_sum() {
    clang --version; python3 --version; "$(command -v ld.lld || echo /opt/homebrew/bin/ld.lld)" --version
    env | grep -E '^(G80_SYSROOT|G80_R|G80_LLD|G80_CARPLAY_SIM|G80X8_REPORT|G80_FW_DIR)=' | sort || true
    ls -ld "$repo/tools/sysroot/build/sysroot/usr/include" 2>/dev/null || true
}
safety_lib() { shasum -a 256 "$SAFETY/build/target/libg80safety.a" 2>/dev/null | cut -c1-64 || true; }
key() { shasum -a 256 | cut -c1-24; }

[ -f "$SAFETY/build/target/libg80safety.a" ] || "$SAFETY/build.sh" target > "$log/build_safety.txt" 2>&1 || die "g80-safety build failed ($log/build_safety.txt)"
base_key() { { platform_sum; tools_sum; } | key; }
base=$(base_key)
core_key() { { echo "$base"; awk '$1 == "FACTORY" || $1 == "PATCHED" {print $2}' "$repo/core/install/known_versions.txt" | sort -u \
    | while read -r f; do shasum -a 256 "$FW/rootfs$f" 2>/dev/null || echo "none $f"; done; } | key; }
app_key() { { echo "$base"; tree_sum "$SAFETY" . ':!*.md'; safety_lib; tree_sum "$APPS_DIR/g80-app-$1" . ':!*.md'; } | key; }

have() { [ $REBUILD = 0 ] && ls "$STORE/$1"/*.g80pkg >/dev/null 2>&1; }
keep() {   # <name-key> <package>: into the store whole or not at all; not when a source changed during the build
    local t now
    base=$(base_key); case "$1" in core-*) now=core-$(core_key) ;; *) now=${1%-*}-$(app_key "${1%-*}") ;; esac
    [ "$now" = "$1" ] || { echo "  (a source of ${1%-*} changed during its build: used, not kept)"; return 0; }
    t=$(mktemp -d "$STORE/.tmp.XXXXXX"); cp "$2" "$t/"; rm -rf "${STORE:?}/$1"; mv "$t" "$STORE/$1"
}
PLATFORM_BUILT=0
platform() {
    [ $PLATFORM_BUILT = 0 ] || return 0
    "$repo/build.sh" > "$log/build_platform.txt" 2>&1 || { tail -20 "$log/build_platform.txt" >&2; die "platform build failed"; }
    PLATFORM_BUILT=1
}

for a in "$@"; do [ -x "$APPS_DIR/g80-app-$a/package.sh" ] || die "no $APPS_DIR/g80-app-$a/package.sh (set G80_APPS_DIR)"; done
c=core-$(core_key); how=reused
if ! have "$c"; then
    how=built; platform
    PYTHONPATH="$repo/g80card" python3 -m g80card pack-core "$repo" "$out/core.g80pkg" > "$log/pack_core.txt" 2>&1 \
        || { tail -20 "$log/pack_core.txt" >&2; die "pack-core failed"; }
    keep "$c" "$out/core.g80pkg"
fi
[ $how = built ] || { cp "$STORE/$c/core.g80pkg" "$out/core.g80pkg"; touch "$STORE/$c"; }
echo "  package core.g80pkg ($how)"

for a in "$@"; do
    d=$APPS_DIR/g80-app-$a; how=reused; k=$a-$(app_key "$a")
    if ! have "$k"; then
        how=built; platform
        "$d/package.sh" > "$log/package_$a.txt" 2>&1 || { tail -20 "$log/package_$a.txt" >&2; die "package $a failed"; }
        f=$(sed -n 's/^path: *//p' "$log/package_$a.txt" | tail -1)
        [ -f "$f" ] || die "package $a: no .g80pkg"
        keep "$k" "$f"
    else
        f=$(ls "$STORE/$k"/*.g80pkg); touch "$STORE/$k"
    fi
    cp "$f" "$out/"
    echo "  package $(basename "$f") ($how) from $(git -C "$d" log -1 --format='%h %s' 2>/dev/null | cut -c1-60)$([ -z "$(git -C "$d" status --porcelain 2>/dev/null)" ] || echo ' (+ uncommitted changes)')"
done
# the 30 packages used last are kept (about 40 MB)
ls -t "$STORE" | tail -n +31 | while read -r old; do rm -rf "${STORE:?}/$old"; done
