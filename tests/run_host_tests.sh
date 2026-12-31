#!/usr/bin/env bash
# run_host_tests.sh — run all host tests in g80-platform, report PASS/FAIL/SKIP per test and total.
set -uo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PY27="${G80_PY27:-$HOME/.pyenv/versions/2.7.18/bin/python2.7}"
TMP="$(mktemp -d "${TMPDIR:-/tmp}/g80host.XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

pass=0
fail=0
skip=0
idx=0

run_test() {
    local name="$1"
    shift
    idx=$((idx + 1))
    local log="$TMP/$idx.log" rc=0
    "$@" > "$log" 2>&1 || rc=$?
    if [ "$rc" -ne 0 ]; then
        fail=$((fail + 1))
        printf 'FAIL  %s (exit %d)\n' "$name" "$rc"
        sed 's/^/      /' "$log"
    elif grep -q '^SKIP:' "$log"; then
        skip=$((skip + 1))
        local reason
        reason="$(grep '^SKIP:' "$log" | head -1)"
        printf 'SKIP  %s (%s)\n' "$name" "$reason"
    else
        pass=$((pass + 1))
        printf 'PASS  %s\n' "$name"
    fi
}

run_test "sdk/c/test.sh" bash "$REPO/sdk/c/test.sh"
run_test "sdk/c/test_rng.py" python3 "$REPO/sdk/c/test_rng.py"
run_test "core/shell/test.sh" bash "$REPO/core/shell/test.sh"
run_test "core/launcher/test.sh" bash "$REPO/core/launcher/test.sh"
run_test "core/sound/test.sh" bash "$REPO/core/sound/test.sh"
run_test "core/install/test_installer.sh" bash "$REPO/core/install/test_installer.sh"
run_test "core/install/test_guide.py" python3 "$REPO/core/install/test_guide.py"
run_test "tests/test_qm_patch.py (python3)" python3 "$REPO/tests/test_qm_patch.py"
if [ -x "$PY27" ]; then
    run_test "tests/test_qm_patch.py (python2.7)" "$PY27" "$REPO/tests/test_qm_patch.py"
else
    idx=$((idx + 1))
    skip=$((skip + 1))
    printf 'SKIP  %s (SKIP: python2.7 not found at %s)\n' "tests/test_qm_patch.py (python2.7)" "$PY27"
fi
run_test "examples/excursion/template/test_xnn.py" python3 "$REPO/examples/excursion/template/test_xnn.py"
run_test "examples/excursion/new_excursion.sh (made card passes its tests)" \
    bash -c '"$1/examples/excursion/new_excursion.sh" 99 "$2/x99" && python3 "$2/x99/test_x99.py"' _ "$REPO" "$TMP"
shopt -s nullglob
guide_py=("$REPO"/sdk/python/g80guide/*.py)
shopt -u nullglob
run_test "sdk/python/g80guide/py26_lint.py" python3 "$REPO/sdk/python/g80guide/py26_lint.py" \
    "${guide_py[@]}" "$REPO/core/install/guide.py" "$REPO/tools/qm_patch.py"
run_test "g80card/tests/test_g80card.py" python3 "$REPO/g80card/tests/test_g80card.py"
run_test "g80card/tests/test_index.py" python3 "$REPO/g80card/tests/test_index.py"
run_test "g80card/tests/parity.sh" bash "$REPO/g80card/tests/parity.sh"
run_test "emulator/test_carpanel.py" python3 "$REPO/emulator/test_carpanel.py"

total=$((pass + fail + skip))
echo
printf 'Total: %d (%d PASS, %d FAIL, %d SKIP)\n' "$total" "$pass" "$fail" "$skip"
[ "$fail" -eq 0 ]
