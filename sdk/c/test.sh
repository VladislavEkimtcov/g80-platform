#!/usr/bin/env bash
# test.sh — host tests for libg80app (spec 20 §9). Exit 0 = all pass.
# Builds the host library + demo + test programs, runs the unit tests, the headless-script and fd-3
# protocol tests, test_rng.py, and checks that the target build links (build.sh target: xlink + symcheck).
set -euo pipefail
SDK="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SDK/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
exec 3<&-   # never pass an inherited fd 3 to the apps under test

OUT="$REPO/build/host/sdk"
"$SDK/build.sh" host
# shellcheck disable=SC2046
hcc -o "$OUT/t_unit" "$SDK/tests/t_unit.c" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)
# shellcheck disable=SC2046
hcc -o "$OUT/t_timers" "$SDK/tests/t_timers.c" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)

# shellcheck disable=SC2046
hcc -o "$OUT/t_bt" "$SDK/tests/t_bt.c" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)
# shellcheck disable=SC2046
hcc -o "$OUT/t_jukebox" "$SDK/tests/t_jukebox.c" $("$SDK/flags.sh" host-cflags) $("$SDK/flags.sh" host-libs)

SCR="$(mktemp -d "${TMPDIR:-/tmp}/g80sdk.XXXXXX")"
trap 'rm -rf "$SCR"' EXIT
export G80_FONT_DIR="${G80_FONT_DIR:-$G80_R/usr/share/fonts}"
export G80_LOG_DIR="$SCR/log"

echo "== unit (json, keys, log, files, text)"
mkdir -p "$SCR/unit"
"$OUT/t_unit" "$SCR/unit"
echo "== jukebox storage"
mkdir -p "$SCR/jukebox"
"$OUT/t_jukebox" "$SCR/jukebox"
echo "== rng"
python3 "$SDK/test_rng.py"
echo "== headless + fd 3"
python3 "$SDK/tests/test_sdk.py" "$OUT" "$SCR/apps"
echo "== target build (links against the unit's libraries)"
"$SDK/build.sh" target
echo "test.sh: all passed"
