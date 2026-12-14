#!/usr/bin/env bash
# Parity test: g80card Python CLI vs frozen g80card/make_cartridge.sh (spec 90 section 4).
set -uo pipefail
# about 10 minutes: opt-in (G80_PARITY=1), and only on a machine with the firmware and a build
if [ "${G80_PARITY:-0}" != 1 ]; then echo "SKIP: G80_PARITY=1 runs the parity test (about 10 min)"; exit 0; fi

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
HELPER="$HERE/parity_helper.py"

UPDATE_DIR="${G80_UPDATE_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA}"
FW_DIR="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
ROOTFS="$FW_DIR/rootfs"

if [ ! -f "$REPO/build/shell/AppXMData" ] || [ ! -f "$REPO/build/launcher/g80launcher" ]; then
    echo "SKIP: run ./build.sh first"
    exit 0
fi
if [ ! -f "$UPDATE_DIR/.lge.upgrade.xml" ] || [ ! -f "$UPDATE_DIR/2017_G80_9_2_in_touch_USA.ver" ] || [ ! -f "$ROOTFS/app/bin/AppXMData" ]; then
    echo "SKIP: update folder or unpacked rootfs missing"
    exit 0
fi

export G80_UPDATE_DIR="$UPDATE_DIR"
export G80_FW_DIR="$FW_DIR"
export PYTHONPATH="$REPO/g80card"
export PYTHONDONTWRITEBYTECODE=1
export COPYFILE_DISABLE=1

TMP="$(mktemp -d "${TMPDIR:-/tmp}/g80parity.XXXXXX")"
COPY="$TMP/platform"
PKGS="$TMP/pkgs"
LOGS="$TMP/logs"
mkdir -p "$COPY" "$PKGS" "$LOGS"

pass=0
fail=0

cleanup() {
    if [ "$fail" -eq 0 ]; then
        rm -rf "$TMP"
    else
        echo "kept temp folder for inspection: $TMP"
    fi
}
trap cleanup EXIT

rsync -a --exclude='.git' "$REPO/" "$COPY/"
python3 "$HELPER" make-apps "$COPY"

CORE_PKG="$PKGS/core.g80pkg"
ALPHA_PKG="$PKGS/alpha.g80pkg"
BETA_PKG="$PKGS/beta.g80pkg"

if ! python3 -m g80card pack-core "$COPY" "$CORE_PKG" > "$LOGS/pack_core.log" 2>&1; then
    echo "FAIL pack-core"
    cat "$LOGS/pack_core.log" >&2
    fail=$((fail + 1))
    echo "parity: $pass passed, $fail failed"
    exit 1
fi
if ! python3 -m g80card pack-app "$COPY/build/alpha" "$ALPHA_PKG" > "$LOGS/pack_alpha.log" 2>&1; then
    echo "FAIL pack-app alpha"
    cat "$LOGS/pack_alpha.log" >&2
    fail=$((fail + 1))
    echo "parity: $pass passed, $fail failed"
    exit 1
fi
if ! python3 -m g80card pack-app "$COPY/build/beta" "$BETA_PKG" > "$LOGS/pack_beta.log" 2>&1; then
    echo "FAIL pack-app beta"
    cat "$LOGS/pack_beta.log" >&2
    fail=$((fail + 1))
    echo "parity: $pass passed, $fail failed"
    exit 1
fi

FROZEN="$COPY/g80card/make_cartridge.sh"

run_frozen() {
    local card="$1" action="$2" log="$3"
    local args=("$card" --no-build --no-eject)
    if [ -n "$action" ]; then
        args+=(--arm "$action")
    fi
    bash "$FROZEN" "${args[@]}" > "$log" 2>&1
}

run_py() {
    local card="$1" action="$2" log="$3"
    local args=(install "$card")
    if [ -n "$action" ]; then
        args+=(--core "$CORE_PKG" --arm "$action" --update-dir "$UPDATE_DIR")
    fi
    args+=("$ALPHA_PKG" "$BETA_PKG")
    python3 -m g80card "${args[@]}" > "$log" 2>&1
}

record_pass() {
    echo "PASS $1"
    pass=$((pass + 1))
}

record_fail() {
    echo "FAIL $1: $2"
    fail=$((fail + 1))
}

# Run a 1-step or 2-step parity case.
# Usage: run_case <name> <fixture_flags> <expect_fail:0|1> <action1> [half_disarm:0|1] [action2]
run_case() {
    local name="$1"
    local fixture_mode="$2"
    local expect_fail="$3"
    local action1="$4"
    local half_disarm="${5:-0}"
    local action2="${6:-__NONE__}"

    local cdir="$TMP/cases/$name"
    local orig="$cdir/orig"
    local card_a="$cdir/A"
    local card_b="$cdir/B"
    mkdir -p "$cdir"

    case "$fixture_mode" in
        standard)     python3 "$HELPER" make-fixture "$orig" ;;
        empty)        python3 "$HELPER" make-fixture "$orig" --empty ;;
        magic)        python3 "$HELPER" make-fixture "$orig" --magic ;;
        ours_nostate) python3 "$HELPER" make-fixture "$orig" --ours-no-state "$COPY/core/install/AppUpgrade" ;;
        two_ver)      python3 "$HELPER" make-fixture "$orig" --two-ver ;;
        *) echo "unknown fixture mode $fixture_mode" >&2; exit 2 ;;
    esac

    cp -pR "$orig" "$card_a"
    cp -pR "$orig" "$card_b"

    local rc_a=0 rc_b=0
    run_frozen "$card_a" "$action1" "$cdir/a1.log" || rc_a=$?
    run_py "$card_b" "$action1" "$cdir/b1.log" || rc_b=$?

    if [ "$expect_fail" -eq 1 ]; then
        if [ "$rc_a" -eq 0 ] && [ "$rc_b" -eq 0 ]; then
            record_fail "$name" "expected both to fail, both exited 0"
            return
        fi
        if [ "$rc_a" -eq 0 ] || [ "$rc_b" -eq 0 ]; then
            record_fail "$name" "exit status mismatch (frozen=$rc_a, python=$rc_b)"
            return
        fi
        local diff_out
        if ! diff_out=$(python3 "$HELPER" compare "$card_a" "$card_b" --unchanged "$orig"); then
            record_fail "$name" "$diff_out"
            return
        fi
        record_pass "$name"
        return
    fi

    if [ "$rc_a" -ne 0 ] || [ "$rc_b" -ne 0 ]; then
        record_fail "$name" "step1 failed (frozen=$rc_a, python=$rc_b; logs in $cdir)"
        return
    fi

    if [ "$half_disarm" -eq 1 ]; then
        python3 "$HELPER" prep-half-disarmed "$card_a"
        python3 "$HELPER" prep-half-disarmed "$card_b"
    fi

    if [ "$action2" != "__NONE__" ]; then
        rc_a=0; rc_b=0
        run_frozen "$card_a" "$action2" "$cdir/a2.log" || rc_a=$?
        run_py "$card_b" "$action2" "$cdir/b2.log" || rc_b=$?
        if [ "$rc_a" -ne 0 ] || [ "$rc_b" -ne 0 ]; then
            record_fail "$name" "step2 failed (frozen=$rc_a, python=$rc_b; logs in $cdir)"
            return
        fi
    fi

    local diff_out
    if ! diff_out=$(python3 "$HELPER" compare "$card_a" "$card_b"); then
        record_fail "$name" "$diff_out"
        return
    fi
    record_pass "$name"
}

run_case "first_arm_install"    standard     0 install
run_case "first_arm_restore"    standard     0 restore
run_case "first_arm_stock"      standard     0 stock
run_case "rearm_install"        standard     0 install 0 install
run_case "half_disarmed_rearm"  standard     0 install 1 install
run_case "plain_rebuild_armed"  standard     0 install 0 ""
run_case "empty_root_arm"       empty        0 install
run_case "stock_then_install"   standard     0 stock   0 install
run_case "refuse_magic_card"    magic        1 install
run_case "refuse_ours_no_state" ours_nostate 1 install
run_case "refuse_two_ver"       two_ver      1 install
run_case "no_arm_apps_only"     standard     0 ""

echo "parity: $pass passed, $fail failed"
[ "$fail" -eq 0 ]
