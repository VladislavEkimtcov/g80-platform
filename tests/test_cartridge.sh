#!/bin/bash
# Host test of apps/tools/make_cartridge.sh (spec 70 sections 2-4, 6) on a fake OEM card built from the
# REAL OEM card files: AppUpgrade, .lge.upgrade.xml, .lge.upgrade_enc.xml and the card's own .ver, each
# checked against the 684-file SHA-256 list of the OEM card backup (oem_sd_card_backup_20261120). The car
# side of the round trip is apps/install/AppUpgrade run against a fake factory unit (G80_ROOT).
#
#   apps/tools/test_cartridge.sh          exit 0 = all pass (builds the apps once)
#
# Cases: first arm (stash = the OEM files, ours at the root: version + 1, .ver re-stamped, Documents/ and
# the OEM files untouched); re-arm (stash unchanged); a run without --arm (apps replaced, armed payload
# kept); restore round trip (the car's installer disarms: the root is byte-identical to the OEM card
# again); arm again after a disarm; half-disarmed card re-armed (the file already back goes into the stash
# again); stock adds g80cp_off, install removes it; a card with nothing to stash (USB stick);
# refusals (magic card, our AppUpgrade without STATE, the repo itself).
set -u
here=$(cd "$(dirname "$0")" && pwd)
apps=$(cd "$here/.." && pwd)
repo=$(cd "$apps/.." && pwd)
MC=$here/make_cartridge.sh
OEM=${G80_OEM_STOCK:-$HOME/Downloads/NaU/magic_sd/g80mod/oem_stock}
LIST=${G80_OEM_LIST:-$HOME/Downloads/NaU/oem_sd_card_backup_20261120/files_sha256.txt}
FW=${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}/rootfs
VER=2017_G80_9_2_in_touch_USA.ver
PKG="AppUpgrade .lge.upgrade.xml .lge.upgrade_enc.xml $VER"
if command -v sha256sum >/dev/null 2>&1; then sha() { sha256sum "$1" | cut -c1-64; }; else sha() { shasum -a 256 "$1" | cut -c1-64; }; fi
W=$(mktemp -d "${TMPDIR:-/tmp}/g80cart.XXXXXX")
trap 'rm -rf "$W"' EXIT
PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); printf '    PASS %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '    FAIL %s\n' "$1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/         /'; }
t()   { if eval "$1"; then ok "$2"; else bad "$2" "${3:-}"; fi; }

echo "T0 the OEM card files are the real ones (OEM card backup SHA-256 list)"
for f in $PKG; do
    t '[ "$(sha "$OEM/$f")" = "$(grep " \./$f\$" "$LIST" | cut -c1-64)" ]' "$f matches the OEM card backup"
done
[ $FAIL = 0 ] || { echo "OEM files missing or wrong: $OEM"; exit 1; }

# oem_card <dir>: the OEM card's root package files + a map folder + the owner's Documents/
oem_card() {
    rm -rf "${1:?}"; mkdir -p "$1/Data/maps" "$1/Documents/durak"
    for f in $PKG; do cp "$OEM/$f" "$1/$f"; done
    echo "map tile" > "$1/Data/maps/tile.bin"; echo "my save" > "$1/Documents/durak/save.txt"
}
oem_root_ok() { local f; for f in $PKG; do cmp -s "$1/$f" "$OEM/$f" || return 1; done; }
untouched() { [ "$(cat "$1/Data/maps/tile.bin")" = "map tile" ] && [ "$(cat "$1/Documents/durak/save.txt")" = "my save" ] && cmp -s "$1/.lge.upgrade_enc.xml" "$OEM/.lge.upgrade_enc.xml"; }
statesum() { sha "$1/g80apps/.installer/STATE"; }
I() { echo "$1/g80apps/.installer"; }
LOG=$W/mc.log
mc() { bash "$MC" "$@" > "$LOG" 2>&1; }

C=$W/card
echo "T1 first arm (install): stash = the OEM files, ours at the root"
oem_card "$C"
mc "$C" --arm install --no-eject; rc=$?
t '[ $rc = 0 ]' "make_cartridge --arm install succeeds" "$(tail -20 "$LOG")"
t '( for f in AppUpgrade .lge.upgrade.xml $VER; do cmp -s "$(I "$C")/stash/$f" "$OEM/$f" || exit 1; done )' "stash holds the card's own AppUpgrade, .lge.upgrade.xml, .ver"
t '( for f in AppUpgrade .lge.upgrade.xml $VER; do grep -q "^stash $f $(sha "$OEM/$f")\$" "$(I "$C")/STATE" || exit 1; done ) && grep -q "^state armed\$" "$(I "$C")/STATE"' "STATE: armed, stash hashes"
t 'cmp -s "$C/AppUpgrade" "$apps/install/AppUpgrade"' "our installer at the root"
t 'grep -q "10.032" "$C/.lge.upgrade.xml" && ! cmp -s "$C/.lge.upgrade.xml" "$OEM/.lge.upgrade.xml"' "xml: the card's own, version + 1" "$(grep -o '<version>[^<]*' "$C/.lge.upgrade.xml")"
t '! cmp -s "$C/$VER" "$OEM/$VER" && [ "$(diff "$C/$VER" "$OEM/$VER" | grep -c "^<")" = 2 ]' ".ver: the card's own, re-stamped for exactly two entries" "$(diff "$C/$VER" "$OEM/$VER" | head)"
t 'untouched "$C"' "maps, Documents/ and .lge.upgrade_enc.xml untouched"
t '[ -x "$C/g80apps/durak/bin/durak" ] && [ -f "$C/g80apps/durak/app.json" ] && [ ! -e "$C/g80apps/durak/save" ]' "apps on the card (durak), no save/"
t 'grep -q "^VERSION shell " "$(I "$C")/manifest" && grep -q "^VERSION launcher " "$(I "$C")/manifest" && grep -q "^ACTION install\$" "$(I "$C")/manifest"' "manifest: ACTION install + VERSION lines"
t '[ "$(ls "$(I "$C")/guide" | wc -l | tr -d " ")" = 5 ] && [ -f "$(I "$C")/tree/launcher/VERSION" ]' "guide files (5) and the launcher tree with VERSION"
t '! grep -q "TREE /usr_data/g80/apps" "$(I "$C")/manifest"' "no app trees for the DIS"
cp -R "$C" "$W/armed_install"

echo "T2 re-arm: the stash stays as it is"
s0=$(cd "$(I "$C")/stash" && for f in *; do sha "$f"; done; sha .lge.upgrade.xml)
mc "$C" --arm install --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && [ "$s0" = "$(cd "$(I "$C")/stash" && for f in *; do sha "$f"; done; sha .lge.upgrade.xml)" ]' "stash unchanged after a re-arm" "$(tail -5 "$LOG")"
t 'grep -q "re-arm: stash kept" "$LOG" && untouched "$C"' "re-arm reported, card data untouched"

echo "T3 a run without --arm: apps replaced, the armed payload kept"
echo stale > "$C/g80apps/durak/stale.txt"
mc "$C" --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && [ ! -e "$C/g80apps/durak/stale.txt" ] && [ -f "$(I "$C")/manifest" ] && [ -d "$(I "$C")/payload" ]' "g80apps/ replaced as a whole, .installer/ kept" "$(tail -5 "$LOG")"
t 'cmp -s "$C/AppUpgrade" "$apps/install/AppUpgrade" && grep -q "^state armed\$" "$(I "$C")/STATE"' "still armed"

# fake factory unit for the car side (as apps/install/test_installer.sh)
LOC=/app/share/AppHomeMenu/localization; IMG=/app/share/images/AppHome/main
TARGETS="/app/bin/AppXMData $LOC/DHAVN_AppHomeScreen_en.qm $LOC/DHAVN_AppHomeScreen_es-na.qm $LOC/DHAVN_AppHomeScreen_fr-na.qm $IMG/ico_home_180_sxmdata_n.png $IMG/ico_home_180_sxmdata_f.png $IMG/ico_home_180_sxmdata_p.png"
unit() {
    local r=$1 x
    rm -rf "${r:?}"; mkdir -p "$r/etc" "$r/tmp" "$r/log_data/log" "$r/usr_data" "$r/proc/50"
    cp "$FW/etc/version.txt" "$r/etc/version.txt"; echo 2.6.37.6.10.8.DHAVN.7.65-1.1 > "$r/uname_r"
    printf 'rootfs / rootfs rw 0 0\n/dev/root / ext3 ro,relatime 0 0\n/dev/mmcblk1p1 /navi vfat ro,relatime 0 0\n' > "$r/proc_mounts"
    for x in $TARGETS; do mkdir -p "$r$(dirname "$x")"; cp -p "$FW$x" "$r$x"; done
    printf '/usr/bin/UIStateManagerDaemon\0' > "$r/proc/50/cmdline"
}
# car <card dir> [env]: the card goes into the unit's /navi, the installer (a copy, as UISM runs it) runs, the card comes back
car() {
    local c=$1 r=$W/unit
    shift
    rm -rf "${r:?}/navi"; mv "$c" "$r/navi"
    cp "$r/navi/AppUpgrade" "$W/AppUpgrade.run"
    ( env G80_ROOT="$r" G80_TEST_NOSU=1 G80CP_CHILD=1 G80CP_STATUS="$W/status" "$@" bash "$W/AppUpgrade.run" -SD > "$W/stdout" 2>&1 ) 2>/dev/null
    mv "$r/navi" "$c"
    CODE=$(sed -n 's/^code=//p' "$W/status" | tail -1); rm -f "$W/status"
    REP=$(ls -td "$c"/g80probe/*/ 2>/dev/null | head -1)REPORT.txt
}

echo "T4 the armed install card as a check on a factory unit: nothing changes, the card stays armed"
unit "$W/unit"; rm -rf "${C:?}"; cp -R "$W/armed_install" "$C"
car "$C" G80CP_ACTION=check
t '[ "$CODE" = check_ok ]' "check_ok" "$CODE $(grep -E 'FAIL|RESULT' "$REP" 2>/dev/null | head -5)"
t 'cmp -s "$C/AppUpgrade" "$apps/install/AppUpgrade"' "still armed"

echo "T5 restore round trip: armed for restore, the car's installer disarms, the root is the OEM card again"
oem_card "$C"; mc "$C" --arm restore --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && grep -q "^ACTION restore\$" "$(I "$C")/manifest" && ! grep -q "^VERSION" "$(I "$C")/manifest"' "armed for restore" "$(tail -5 "$LOG")"
unit "$W/unit"; car "$C"
t '[ "$CODE" = factory_already ]' "factory unit: factory_already" "$CODE $(grep -E 'FAIL|ERROR|RESULT' "$REP" 2>/dev/null | head -5)"
t 'oem_root_ok "$C" && untouched "$C"' "card root byte-identical to the OEM card again (all four package files)" "$(sed -n '/Disarm/,$p' "$REP")"
t 'grep -q "^state disarmed\$" "$(I "$C")/STATE" && cmp -s "$(I "$C")/armed/AppUpgrade" "$apps/install/AppUpgrade" && [ -z "$(ls "$(I "$C")/stash")" ]' "STATE disarmed, ours in armed/, stash empty"

echo "T6 arm again after a disarm, then a half-disarmed card is re-armed"
mc "$C" --arm install --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && grep -q "first arm" "$LOG" && cmp -s "$(I "$C")/stash/AppUpgrade" "$OEM/AppUpgrade" && [ ! -e "$(I "$C")/armed" ]' "disarmed card armed again (first arm)" "$(tail -5 "$LOG")"
# a power cut after disarm step 1: the OEM xml is back at the root, STATE disarming
mv "$(I "$C")/stash/.lge.upgrade.xml" "$C/.lge.upgrade.xml"; sed -i.bak 's/^state armed$/state disarming/' "$(I "$C")/STATE"; rm -f "$(I "$C")/STATE.bak"
mc "$C" --no-build --no-eject
t 'grep -q "HALF DISARMED" "$LOG" && grep -q "^state disarming\$" "$(I "$C")/STATE"' "a run without --arm warns about the half-disarmed card and leaves it" "$(tail -8 "$LOG")"
mc "$C" --arm install --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && cmp -s "$(I "$C")/stash/.lge.upgrade.xml" "$OEM/.lge.upgrade.xml" && grep -q "10.032" "$C/.lge.upgrade.xml" && grep -q "^state armed\$" "$(I "$C")/STATE"' \
  "re-arm moved the OEM xml back into the stash and armed the card" "$(tail -8 "$LOG")"
unit "$W/unit"; mc "$C" --arm restore --no-build --no-eject; car "$C"
t '[ "$CODE" = factory_already ] && oem_root_ok "$C"' "and it still disarms to the OEM card" "$CODE"

echo "T7 stock adds g80cp_off; arming for install removes it"
mc "$C" --arm stock --no-build --no-eject
t '[ -f "$C/g80cp_off" ] && grep -q "^ACTION stock\$" "$(I "$C")/manifest" && [ ! -e "$(I "$C")/payload" ]' "stock: g80cp_off at the root, no payload"
mc "$C" --no-build --no-eject
t '[ -f "$C/g80cp_off" ]' "a plain rebuild (no --arm) keeps the kill switch (docs/37 H4)"
mc "$C" --arm install --no-build --no-eject
t '[ ! -e "$C/g80cp_off" ]' "install: g80cp_off removed"

echo "T8 a card with nothing to stash (USB stick)"
U=$W/usb; rm -rf "${U:?}"; mkdir -p "$U"
mc "$U" --arm restore --no-build --no-eject; rc=$?
t '[ $rc = 0 ] && [ -f "$U/AppUpgrade" ] && [ -f "$U/.lge.upgrade.xml" ] && [ -f "$U/$VER" ] && ! grep -q "^stash" "$(I "$U")/STATE"' "armed from the factory update folder, empty stash" "$(tail -5 "$LOG")"
unit "$W/unit"; car "$U"
t '[ "$CODE" = factory_already ] && [ ! -e "$U/AppUpgrade" ] && [ ! -e "$U/.lge.upgrade.xml" ] && [ ! -e "$U/$VER" ]' "disarm takes ours away: nothing at the root, Update no longer offered" "$CODE $(ls -a "$U")"

echo "T9 refusals"
oem_card "$C"; touch "$C/AppUpgrade.oem"
mc "$C" --arm install --no-build --no-eject; t '[ $? != 0 ] && grep -q "magic card" "$LOG" && oem_root_ok "$C" && [ ! -e "$C/g80apps" ]' "magic card refused, nothing written"
oem_card "$C"; cp "$apps/install/AppUpgrade" "$C/AppUpgrade"
mc "$C" --arm install --no-build --no-eject; t '[ $? != 0 ] && grep -q "would be stashed" "$LOG" && [ ! -e "$C/g80apps" ]' "our AppUpgrade without STATE refused"
mc "$repo" --no-build --no-eject; t '[ $? != 0 ] && grep -q "refusing" "$LOG"' "the repo is refused as a card root"

echo
echo "test_cartridge $([ $FAIL = 0 ] && echo PASS || echo FAIL) ($PASS passed, $FAIL failed)"
[ $FAIL = 0 ]
