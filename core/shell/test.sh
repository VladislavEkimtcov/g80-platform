#!/bin/bash
# Host tests of the AppXMData shell: shell_core scenarios (spec 10 §9) under ASan/UBSan, then the target
# build with its NEEDED check. Exit 0 = pass.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
# shellcheck source=../../tools/toolchain.sh
source "$REPO/tools/toolchain.sh"
OUT="$REPO/build/shell"
mkdir -p "$OUT"
hcc -o "$OUT/test_core" "$HERE/test_core.c" "$HERE/shell_core.c"
ASAN_OPTIONS=detect_leaks=0 "$OUT/test_core"
"$HERE/build.sh"
echo "test.sh: PASS"
