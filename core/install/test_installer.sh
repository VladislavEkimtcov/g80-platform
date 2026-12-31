#!/bin/bash
# Host test of apps/install/AppUpgrade against a fake root (spec 70 section 4, spec 60 section 2). No
# emulator, no root, no real process is signalled (the installer simulates /proc, kill, su and mount under
# G80_ROOT). Uses the real factory files from $G80_FW_DIR/rootfs as the "unit" files.
#
#   apps/install/test_installer.sh            exit 0 = all scenarios pass
#
# Every card is an ARMED cartridge (g80apps/.installer/ with STATE and the stashed card-root files; ours
# at the root). Scenarios: check (card stays armed); install with UISM relaunch (3225) + disarm (the
# card's own files back at its root, ours in armed/); already installed -> disarm only; install without
# relaunch (fallback start) and with an app that ignores SIGTERM; self-test fails / hangs; damaged
# payload; unsupported version; unknown target content; tree failure -> rollback; interrupted swaps;
# upgrade v1 -> v2; same version but other files -> installs (hashes decide); unit newer -> refused, card
# stays armed; card not armed / stash damaged -> refused before any write; stash damaged during the run ->
# installed, card left armed; power cut after disarm step 1, 2, 3 and inside each (copy first: before and
# after the rename) -> the next run finishes the disarm;
# restore (+ already factory) and stock (+ not installed), each disarming the card; lock busy / stale /
# unclear; markers removed; path rules; factory backup written atomically.
# The label files are PATCH lines (no .qm on the card): the installer makes them from the unit's factory
# file with the card's tools/qm_patch.py, run by $G80CP_PYTHON (python3 here; T23 also runs Python 2.7, as
# the unit has 2.6). T23: PATCH paths (made from the file in place / from the backup / already patched,
# wrong result, tool missing, Python 2.7, nothing of it left in /tmp).
# G80_CARTRIDGE=<card armed by make_cartridge.sh --arm install> adds T21 (check with the real card).
set -u
sync() { :; }; export -f sync      # this computer's sync waits for every drive it has, also a slow SD card another program is writing
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
FW=${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}/rootfs
INST=$here/AppUpgrade
CARDGEN=$repo/tools/cardgen.py
QM=$repo/tools/qm_patch.py
PYI=${G80CP_PYTHON:-python3}
PY2=${G80_PY2:-$HOME/.pyenv/versions/2.7.18/bin/python2.7}
KV=$here/known_versions.txt
patched_sha() { awk -v t="$1" '$1=="PATCHED" && $2==t {print $3; exit}' "$KV"; }
W=$(mktemp -d "${TMPDIR:-/tmp}/g80inst.XXXXXX")
trap 'rm -rf "$W"' EXIT
FIXTURE_MODE=0
if [ "${G80_FIXTURES:-0}" = 1 ] || [ ! -f "$FW/app/bin/AppXMData" ]; then
    FIXTURE_MODE=1
    echo "using synthetic fixtures (no firmware)"
    python3 "$repo/tests/fixtures/make_fake_rootfs.py" "$W/fixtures" >/dev/null || exit 1
    FW=$W/fixtures/rootfs
    KV=$W/fixtures/known_versions.txt
fi
if command -v sha256sum >/dev/null 2>&1; then sha() { sha256sum "$1" | cut -c1-64; }; else sha() { shasum -a 256 "$1" | cut -c1-64; }; fi

PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); printf '    PASS %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '    FAIL %s\n' "$1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/         /'; }
t()   { if eval "$1"; then ok "$2"; else bad "$2" "${3:-}"; fi; }

LOC=/app/share/AppHomeMenu/localization
IMG=/app/share/images/AppHome/main
TARGETS="/app/bin/AppXMData $LOC/DHAVN_AppHomeScreen_en.qm $LOC/DHAVN_AppHomeScreen_es-na.qm $LOC/DHAVN_AppHomeScreen_fr-na.qm $IMG/ico_home_180_sxmdata_n.png $IMG/ico_home_180_sxmdata_f.png $IMG/ico_home_180_sxmdata_p.png /app/share/AppSettings/qml/DHAVN_AppSettings_Sound_Surround.qml"

# ---------------------------------------------------------------- payloads (built once)
P=$W/payloads; mkdir -p "$P/v1" "$P/v2" "$P/bad"
mkshell() {   # <file> <version> <selftest body>
    printf '#!/bin/bash\n# fake g80 shell %s (hello g80shell/1: the mark AppUpgrade looks for)\nif [ "$1" = --version ]; then echo "g80shell %s"; exit 0; fi\nif [ "$1" = --selftest ]; then %s; fi\nexit 0\n' "$2" "$2" "$3" > "$1"; chmod 755 "$1"
}
mkshell "$P/v1/AppXMData" 1.0 'echo "g80shell 1 selftest ok"; exit 0'
mkshell "$P/v2/AppXMData" 2.0 'echo "g80shell 2 selftest ok"; echo "dlopen libX11.so.6: ok"; exit 0'
mkshell "$P/bad/AppXMData" 1.0 'echo "cannot work"; exit 1'
mkdir -p "$P/hang"; mkshell "$P/hang/AppXMData" 1.0 'sleep 30'
for l in en es-na fr-na; do python3 "$QM" "$FW$LOC/DHAVN_AppHomeScreen_$l.qm" "$P/DHAVN_AppHomeScreen_$l.qm" STR_HOME_XMDATA Apps >/dev/null || exit 1; done
for s in n f p; do printf 'fake png %s\n' "$s" > "$P/ico_home_180_sxmdata_$s.png"; done
cp "$here/../settings/SurroundPane.qml" "$P/DHAVN_AppSettings_Sound_Surround.qml"
mktree() {   # <dir> <launcher version> [variant]: the launcher tree (apps are not installed: they run from the card)
    mkdir -p "$1/launcher/assets"
    printf '#!/bin/sh\necho launcher %s%s\n' "$2" "${3:-}" > "$1/launcher/g80launcher"; chmod 755 "$1/launcher/g80launcher"
    echo "asset $2" > "$1/launcher/assets/bg.png"
    echo "$2" > "$1/launcher/VERSION"
}
mktree "$P/tree1" 1.1.0; mktree "$P/tree2" 1.2.0; mktree "$P/tree1b" 1.1.0 " rebuilt"

# The card's own root files (stand-ins for the OEM card's factory updater ELF, .lge.upgrade.xml, .ver)
VER=2017_G80_9_2_in_touch_USA.ver
mkdir -p "$P/oem"
printf 'factory updater ELF\n' > "$P/oem/AppUpgrade"
printf '<?xml version="1.0"?><upgrade version="10.031" date="20230627"/>\n' > "$P/oem/.lge.upgrade.xml"
printf '+|4074|\nAppUpgrade|1234\n.lge.upgrade.xml|5678\n' > "$P/oem/$VER"

# make_card <card dir> <action> <shell payload dir> <tree dir> [extra manifest lines...]
# An armed cartridge: the payload in g80apps/.installer/, the card's own files in stash/ (STATE records
# their hashes), ours at the root (an apps folder next to it, as make_cartridge.sh leaves it).
make_card() {
    local c=$1 action=$2 sp=$3 tr=$4 t name I f
    shift 4
    I=$c/g80apps/.installer
    rm -rf "${c:?}"; mkdir -p "$I/payload" "$I/tree" "$I/stash" "$I/tools" "$c/g80apps/durak/bin" "$c/Documents/durak"
    cp "$QM" "$I/tools/qm_patch.py"
    echo app > "$c/g80apps/durak/bin/durak"; echo save > "$c/Documents/durak/save.txt"
    cp "$INST" "$c/AppUpgrade"
    printf '<?xml version="1.0"?><upgrade version="10.032" date="20230627"/>\n' > "$c/.lge.upgrade.xml"
    printf '+|4074|\nAppUpgrade|ours\n.lge.upgrade.xml|ours\n' > "$c/$VER"
    {
        echo "state armed"; echo "action $action"
        for f in AppUpgrade .lge.upgrade.xml "$VER"; do
            cp "$P/oem/$f" "$I/stash/$f"
            echo "stash $f $(sha "$I/stash/$f")"
            echo "root $f $(sha "$c/$f")"
        done
    } > "$I/STATE"
    {
        echo "ACTION $action"
        grep -E '^(SUPPORTED|FACTORY) ' "$KV"
        if [ "$action" = install ] || [ "$action" = check ]; then
            echo "VERSION shell $(sed -n 's/^# fake g80 shell //p' "$sp/AppXMData")"
            echo "VERSION launcher $(cat "$tr/launcher/VERSION")"
        fi
        if [ "$action" = install ] || [ "$action" = restore ] || [ "$action" = check ]; then
            for t in $TARGETS; do
                name=$(basename "$t")
                case "$name" in *.qm) echo "PATCH $t $(patched_sha "$t") STR_HOME_XMDATA Apps"; continue ;; esac
                if [ "$name" = AppXMData ]; then cp "$sp/AppXMData" "$I/payload/"; else cp "$P/$name" "$I/payload/"; fi
                echo "FILE $t payload/$name $(sha "$I/payload/$name")"
                [ "$name" = AppXMData ] && echo "SELFTEST /app/bin/AppXMData --selftest"
            done
        fi
        if [ "$action" = install ] || [ "$action" = check ]; then
            echo "MKDIR /usr_data/g80 meego:meego 755"
            echo "MKDIR /usr_data/g80/log meego:meego 755"
            echo "MKDIR /usr_data/g80/state meego:meego 755"
            cp -R "$tr/launcher" "$I/tree/launcher"
            python3 "$CARDGEN" listing "$I/tree/launcher" "$I/launcher.list" || exit 1
            echo "TREE /usr_data/g80/launcher tree/launcher launcher.list"
            for m in disabled disabled.once disabled.auto disabled.auto.last; do echo "UNLINK /usr_data/g80/$m"; done
        fi
        for t in "$@"; do echo "$t"; done
    } > "$I/manifest"
}

# fresh_root <root>: the "unit": factory files, version, mounts, fake /proc with UISM + app 25
fresh_root() {
    local r=$1 t
    rm -rf "$r"; mkdir -p "$r/etc" "$r/tmp" "$r/log_data/log" "$r/usr_data" "$r/navi"
    cp "$FW/etc/version.txt" "$r/etc/version.txt"
    echo 2.6.37.6.10.8.DHAVN.7.65-1.1 > "$r/uname_r"
    printf 'rootfs / rootfs rw 0 0\n/dev/root / ext3 ro,relatime 0 0\n/dev/mmcblk1p1 /navi vfat ro,relatime 0 0\n/dev/sda10 /usr_data ext4 rw 0 0\n' > "$r/proc_mounts"
    for t in $TARGETS; do mkdir -p "$r$(dirname "$t")"; cp -p "$FW$t" "$r$t"; done
    echo "boot 1 Launch XMDATA" > "$r/log_data/log/log.log"
    echo "boot 1 Register XMDATA" >> "$r/log_data/log/log.log"
    mkdir -p "$r/proc/50" "$r/proc/100" "$r/proc/200"
    printf '/usr/bin/UIStateManagerDaemon\0' > "$r/proc/50/cmdline"
    printf 'DISPLAY=:0\0HOME=/home/meego\0PATH=/usr/bin:/bin\0DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/dbus-1\0SECRET=x\0' > "$r/proc/50/environ"
    printf '/app/bin/AppXMData\0bg\0-l:7\0-screen\0:front\0' > "$r/proc/100/cmdline"
    ln -s /app/bin/AppXMData "$r/proc/100/exe"
    printf 'g80launcher\0' > "$r/proc/200/cmdline"
    ln -s /usr_data/g80/launcher/g80launcher "$r/proc/200/exe"
    mkdir -p "$r/proc/300"; printf 'bin/durak\0' > "$r/proc/300/cmdline"
    ln -s /navi/g80apps/durak/bin/durak "$r/proc/300/exe"
}
# run <root> <card dir> [env...]: copy the card to /navi, run the installer as the guide does
run() {
    local r=$1 c=$2
    shift 2
    rm -rf "$r/navi"; mkdir -p "$r/navi"; cp -R "$c/." "$r/navi/"
    rm -f "$r/kill.log" "$W/status"
    cp "$r/navi/AppUpgrade" "$W/AppUpgrade.run"   # UISM runs a copy in /tmp; the disarm replaces the card's file
    ( env G80_ROOT="$r" G80_TEST_NOSU=1 G80CP_CHILD=1 G80CP_STATUS="$W/status" G80CP_PYTHON="$PYI" "$@" bash "$W/AppUpgrade.run" -SD > "$W/stdout" 2>&1 ) 2>/dev/null
    CODE=$(sed -n 's/^code=//p' "$W/status" | tail -1)
    OUTD=$(sed -n 's/^out=//p' "$W/status" | tail -1)
    REP="$OUTD/REPORT.txt"
}
# run_here <root> [env...]: run the installer again on the card as it is now in /navi (after a cut-off run)
run_here() {
    local r=$1
    shift
    rm -f "$r/kill.log" "$W/status"
    ( env G80_ROOT="$r" G80_TEST_NOSU=1 G80CP_CHILD=1 G80CP_STATUS="$W/status" G80CP_PYTHON="$PYI" "$@" bash "$W/AppUpgrade.copy" -SD > "$W/stdout" 2>&1 ) 2>/dev/null
    CODE=$(sed -n 's/^code=//p' "$W/status" | tail -1)
    OUTD=$(sed -n 's/^out=//p' "$W/status" | tail -1)
    REP="$OUTD/REPORT.txt"
}
cp "$INST" "$W/AppUpgrade.copy"   # UISM runs a copy in /tmp, never the file on the card
snap() { (cd "$1" && find app usr_data etc -type f 2>/dev/null | sort | while read -r f; do echo "$(sha "$f") $f"; done); }
# the card in /navi is disarmed: the card's own files back at its root, ours in armed/, STATE disarmed
disarmed() {
    local n=$1/navi f
    for f in AppUpgrade .lge.upgrade.xml "$VER"; do cmp -s "$n/$f" "$P/oem/$f" || return 1; [ ! -e "$n/g80apps/.installer/stash/$f" ] || return 1; done
    [ -z "$(ls -A "$n" | grep '^\._g80w_')" ] || return 1      # no temp file of the copy-first disarm left over
    cmp -s "$n/g80apps/.installer/armed/AppUpgrade" "$INST" && grep -q '^state disarmed$' "$n/g80apps/.installer/STATE"
}
# the card in /navi is still armed exactly as built (ours at the root, the stash intact)
armed() {
    local n=$1/navi f
    cmp -s "$n/AppUpgrade" "$INST" && grep -q '10.032' "$n/.lge.upgrade.xml" || return 1
    for f in AppUpgrade .lge.upgrade.xml "$VER"; do cmp -s "$n/g80apps/.installer/stash/$f" "$P/oem/$f" || return 1; done
    grep -q '^state armed$' "$n/g80apps/.installer/STATE"
}
card_data_kept() { [ "$(cat "$1/navi/Documents/durak/save.txt" 2>/dev/null)" = save ] && [ -f "$1/navi/g80apps/durak/bin/durak" ]; }
factory_ok() { local t; for t in $TARGETS; do [ "$(sha "$1$t")" = "$(sha "$FW$t")" ] || return 1; done; }
code_is() { WANT=$1; t '[ "$CODE" = "$WANT" ]' "result code $1" "got '$CODE': $(grep RESULT: "$REP" 2>/dev/null) $(grep -E 'FAIL|ERROR' "$REP" 2>/dev/null | head -5)"; }
# restart_is yes|no: the guide is (not) asked to restart the unit (status restart=1 + RESTART next to the report)
restart_is() {
    if [ "$1" = yes ]; then t 'grep -q "^restart=1$" "$W/status" && [ -s "$OUTD/RESTART" ] && grep -q "^RESTART: " "$REP"' "restart requested (home screen reloads icons/labels)" "$(cat "$W/status")"
    else t '! grep -q "^restart=" "$W/status" && [ ! -e "$OUTD/RESTART" ]' "no restart requested" "$(cat "$W/status"; cat "$OUTD/RESTART" 2>/dev/null)"; fi
}
why() { grep -E 'FAIL|ERROR|NOTE|RESULT' "$REP" 2>/dev/null | head -8; }
# the lock is a symlink to the owner's pid; -e alone would miss a dangling one
nolock() { [ ! -e "$R/tmp/g80cp.lock" ] && [ ! -L "$R/tmp/g80cp.lock" ] && ! ls "$R"/tmp/g80cp.lock.* >/dev/null 2>&1; }

R=$W/root
C=$W/card

echo "T1 check: all checks pass, nothing changes, the card stays armed"
fresh_root "$R"; make_card "$C" check "$P/v1" "$P/tree1"
before=$(snap "$R"); run "$R" "$C"
code_is check_ok
t '[ "$before" = "$(snap "$R")" ]' "nothing under app/ usr_data/ etc/ changed"
t 'grep -q "payload passes its self-test" "$REP"' "payload self-test tried from /tmp" "$(why)"
t 'grep -q "the card is armed" "$REP" && grep -q "stash: 3 card file(s)" "$REP"' "armed card and stash verified" "$(why)"
t 'armed "$R"' "card still armed"
t 'nolock' "lock released"

echo "T2 install, UISM relaunches app 25 after SIGTERM (3225), then the card is disarmed"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_RELAUNCH=1
code_is installed
t '[ "$(sha "$R/app/bin/AppXMData")" = "$(sha "$P/v1/AppXMData")" ]' "shell installed"
t '[ "$(sha "$R/app/g80cp/backup/_app_bin_AppXMData")" = "$(sha "$FW/app/bin/AppXMData")" ]' "factory backup verified"
t '[ "$(sha "$R$LOC/DHAVN_AppHomeScreen_fr-na.qm")" = "$(sha "$P/DHAVN_AppHomeScreen_fr-na.qm")" ]' "label installed"
t '[ -x "$R/usr_data/g80/launcher/g80launcher" ] && [ "$(cat "$R/usr_data/g80/launcher/VERSION")" = 1.1.0 ]' "launcher tree installed (with VERSION)"
t '[ ! -e "$R/usr_data/g80/apps" ]' "no apps on the DIS"
t '[ -d "$R/usr_data/g80/log" ] && [ -d "$R/usr_data/g80/state" ]' "MKDIRs done"
t 'grep -q "^file /app/bin/AppXMData $(sha "$P/v1/AppXMData")" "$R/app/g80cp/state"' "state file records the shell"
t 'grep -q "^kill -TERM 100$" "$R/kill.log" && ! grep -q "^start" "$R/kill.log"' "SIGTERM to app 25, no own start" "$(cat "$R/kill.log")"
t 'grep -q "Launch XMDATA" "$REP" && grep -q "registered with UISM" "$REP"' "report: relaunch + registration" "$(sed -n '/Live swap/,$p' "$REP")"
t 'grep -q "kill -TERM 200" "$R/kill.log" && grep -q "kill -TERM 300" "$R/kill.log"' "old launcher and the app it ran from the card stopped"
t '[ ! -e "$R/app/bin/AppXMData.g80new" ] && ! ls -d "$R"/usr_data/g80/*.g80* >/dev/null 2>&1' "no temp files left"
t 'grep -q "mount -n -o remount,rw /" "$R/mount.log" && grep -q "mount -n -o remount,ro /" "$R/mount.log"' "/ rw only while writing"
t 'disarmed "$R"' "card disarmed: its own AppUpgrade, .lge.upgrade.xml, .ver back at the root, ours in armed/" "$(sed -n '/Disarm/,$p' "$REP")"
t 'grep -q "step 1  .lge.upgrade.xml" "$REP" && grep -q "step 2  $VER" "$REP" && grep -q "step 3  AppUpgrade" "$REP"' "disarm order: xml, .ver, AppUpgrade last" "$(sed -n '/Disarm/,$p' "$REP")"
t 'card_data_kept "$R"' "g80apps/ and Documents/ untouched"
t 'grep -q "RESULT: INSTALLED.*the card is disarmed" "$REP"' "report says the card is disarmed"
restart_is yes
t 'grep -q "/app/bin/AppXMData" "$OUTD/RESTART" && grep -q "DHAVN_AppHomeScreen_fr-na.qm" "$OUTD/RESTART"' "RESTART names the replaced files" "$(cat "$OUTD/RESTART")"
t '[ "$(sed -n "/^RESTART: /=" "$REP")" -lt "$(sed -n "/^RESULT: /=" "$REP")" ]' "report still ends in RESULT:"
t 'grep -q "^  boot id           : " "$REP" && grep -q "^  uptime (s)        : " "$REP"' "report records boot id and uptime"

echo "T3 the same (re-armed) card again: already installed, disarm only"
run "$R" "$C" G80_TEST_RELAUNCH=1
code_is already
t 'disarmed "$R" && [ ! -e "$R/kill.log" ]' "disarmed, app 25 not touched"
restart_is no

echo "T4 marker present: install removes it and swaps"
echo 1 > "$R/usr_data/g80/disabled"; echo 1 > "$R/usr_data/g80/disabled.auto.last"
fresh_proc() { mkdir -p "$R/proc/100"; printf '/app/bin/AppXMData\0bg\0' > "$R/proc/100/cmdline"; rm -rf "$R/proc/9999"; }
fresh_proc; run "$R" "$C" G80_TEST_RELAUNCH=1
code_is installed
t '[ ! -e "$R/usr_data/g80/disabled" ] && [ ! -e "$R/usr_data/g80/disabled.auto.last" ]' "markers removed"

echo "T5 install, no relaunch: fallback start as meego with UISM's env"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_START="{ : >&9; } 2>/dev/null && touch $R/fd9_leaked; mkdir -p $R/usr_data/g80/log; echo 'shell registered app25' >> $R/usr_data/g80/log/shell.log"
code_is installed
t 'grep -q "^start " "$R/kill.log"' "own start after 15 s" "$(cat "$R/kill.log")"
t '[ ! -e "$R/fd9_leaked" ]' "the app started by the installer does not keep the card open (fd 9)"
S=$(ls "$R"/tmp/g80cp_start_*.sh 2>/dev/null | head -1)
t '[ -n "$S" ] && grep -q "DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/dbus-1" "$S" && ! grep -q SECRET "$S" && grep -q "setsid /app/bin/AppXMData '"'"'bg'"'"' '"'"'-l:7'"'"'" "$S"' \
  "start script: UISM env only, old argv" "$(cat "$S" 2>/dev/null)"

echo "T6 app ignores SIGTERM and nothing relaunches: SIGKILL, then start"
fresh_root "$R"; touch "$R/proc/100/ignore_term"
run "$R" "$C" G80_TEST_START="echo 'registered' >> $R/usr_data/g80/log/shell.log"
code_is installed
t 'grep -q "^kill -KILL 100$" "$R/kill.log" && grep -q "^start" "$R/kill.log"' "SIGKILL then start" "$(cat "$R/kill.log")"

echo "T7 no registration at all: installed, restart the car to finish (the card is disarmed all the same)"
fresh_root "$R"; run "$R" "$C"
code_is installed_restart_failed
restart_is yes
t 'grep -q "restart the car to finish" "$REP" && disarmed "$R"' "report says restart the car; card disarmed" "$(sed -n '/Disarm/,$p' "$REP"; ls -la "$R/navi" "$R/navi/g80apps/.installer")"

echo "T8 an app 25 is alive after the kill but UISM logged nothing: no second copy"
fresh_root "$R"
run "$R" "$C" G80_TEST_RELAUNCH=silent
t 'grep -q "not starting a second copy" "$REP" && ! grep -q "^start" "$R/kill.log"' "never two copies" "$(sed -n '/Live swap/,$p' "$REP")"

echo "T9 self-test fails: no change, the card stays armed"
fresh_root "$R"; make_card "$C" install "$P/bad" "$P/tree1"
run "$R" "$C" G80_TEST_RELAUNCH=1
code_is selftest_failed
t 'factory_ok "$R"' "factory files untouched"
t '[ ! -e "$R/app/bin/AppXMData.g80new" ] && [ ! -e "$R/kill.log" ]' "temp removed, app 25 not touched"
t 'armed "$R"' "card still armed"

echo "T10 self-test hangs: killed after 10 s, no change"
fresh_root "$R"; make_card "$C" install "$P/hang" "$P/tree1"
t0=$(date +%s); run "$R" "$C"; t1=$(date +%s)
code_is selftest_failed
t '[ $((t1 - t0)) -lt 40 ]' "bounded ($((t1 - t0)) s for two 10 s limits)"
t 'factory_ok "$R"' "factory files untouched"

echo "T11 damaged payload / unsupported version / unknown target content / bad paths: no change"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; echo x >> "$C/g80apps/.installer/payload/AppXMData"
before=$(snap "$R"); run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && armed "$R"' "damaged shell payload: nothing changed, card still armed"
make_card "$C" install "$P/v1" "$P/tree1"; echo x >> "$C/g80apps/.installer/tree/launcher/assets/bg.png"
run "$R" "$C"; code_is nochange
t 'grep -q "does not match its listing" "$REP"' "damaged tree payload refused" "$(why)"
make_card "$C" install "$P/v1" "$P/tree1"; echo extra > "$C/g80apps/.installer/tree/launcher/extra.txt"
run "$R" "$C"; code_is nochange
sed -i.bak 's/^2023-07-12/2023-07-13/' "$R/etc/version.txt"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C"; code_is nochange
t 'grep -q "not in the supported list" "$REP"' "unsupported version refused"
fresh_root "$R"; echo tampered >> "$R$LOC/DHAVN_AppHomeScreen_en.qm"
run "$R" "$C"; code_is nochange
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1" "TREE /etc/evil tree/launcher launcher.list" "UNLINK /etc/passwd" "MKDIR /usr_data/other meego:meego 755" "UNLINK /usr_data/g80/../x"
run "$R" "$C"; code_is nochange
t '[ "$(grep -c "FAIL" "$REP")" -ge 4 ]' "four path refusals" "$(why)"
make_card "$C" install "$P/v1" "$P/tree1" "TREE /usr_data/g80/x tree/launcher launcher.list keep=save"
run "$R" "$C"; code_is nochange
t 'grep -q "unknown option" "$REP"' "the old keep= option is refused" "$(why)"

echo "T12 tree fails after the files were replaced: rollback to factory, the card stays armed"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_FAIL_TREE=/usr_data/g80/launcher
code_is rolledback
t 'factory_ok "$R"' "factory files back"
t '[ ! -e "$R/kill.log" ] && armed "$R"' "app 25 not touched, card still armed"

echo "T13 interrupted swaps are finished or undone"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
L=$R/usr_data/g80/launcher
# crash between the two mv: dest missing, .g80old and a complete .g80new
mv "$L" "$L.g80old"; mkdir -p "$L.g80new"; cp -R "$P/tree1/launcher/." "$L.g80new/"
make_card "$C" install "$P/v1" "$P/tree2"; fresh_proc
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t '[ "$(cat "$L/VERSION" 2>/dev/null)" = 1.2.0 ]' "new tree in place" "$(why)"
t '[ ! -e "$L.g80old" ] && [ ! -e "$L.g80new" ]' "no swap leftovers"
t 'grep -q "recover" "$REP"' "report shows the recovery"
# crash during the copy: a partial .g80new
mkdir -p "$L.g80new"; echo partial > "$L.g80new/g80launcher"; echo tampered >> "$L/assets/bg.png"
make_card "$C" install "$P/v1" "$P/tree2"; fresh_proc
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t 'cmp -s "$L/assets/bg.png" "$P/tree2/launcher/assets/bg.png" && [ ! -e "$L.g80new" ]' "partial copy removed, tree replaced" "$(why)"

echo "T14 upgrade v1 -> v2 (earlier replacement known from the state file)"
make_card "$C" install "$P/v2" "$P/tree2"; fresh_proc
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t '[ "$(sha "$R/app/bin/AppXMData")" = "$(sha "$P/v2/AppXMData")" ] && [ "$(cat "$L/VERSION")" = 1.2.0 ]' "shell v2, launcher 1.2.0"

echo "T15 version gate: unit newer -> refused, card stays armed; same version, other files -> installs"
make_card "$C" install "$P/v1" "$P/tree1"; fresh_proc
before=$(snap "$R"); run "$R" "$C" G80_TEST_RELAUNCH=1; code_is unit_newer
t '[ "$before" = "$(snap "$R")" ] && armed "$R" && [ ! -e "$R/kill.log" ]' "nothing changed, card still armed" "$(why)"
t 'grep -q "shell 2.0, launcher 1.2.0" "$REP"' "report names the unit's versions (shell from --version, launcher from VERSION)" "$(why)"
make_card "$C" install "$P/v2" "$P/tree1"; run "$R" "$C" G80CP_ACTION=check; code_is check_ok
t 'grep -q "newer Apps (launcher 1.2.0)" "$REP"' "check reports a newer launcher" "$(why)"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
make_card "$C" install "$P/v1" "$P/tree1b"; fresh_proc; run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t 'grep -q rebuilt "$L/g80launcher" && disarmed "$R"' "same version, other launcher file: installed (hashes decide)"
restart_is no
t '[ ! -e "$R/app/bin/AppXMData.g80new" ] && ! grep -q "run_version\|version_" "$R/kill.log" 2>/dev/null' "no leftovers"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; run "$R" "$C" G80CP_ACTION=check
t 'grep -q "on this unit: shell none, launcher none" "$REP"' "the factory app is never run for --version" "$(why)"
# unsupported software version (no factory hash to compare) with a binary that is not our shell: never run
fresh_root "$R"; sed -i.bak 's/^2023-07-12/2023-07-13/' "$R/etc/version.txt"
printf '#!/bin/bash\ntouch "%s/stranger_ran"\nsleep 30\n' "$W" > "$R/app/bin/AppXMData"; rm -f "$W/stranger_ran"
make_card "$C" install "$P/v1" "$P/tree1"; run "$R" "$C" G80CP_ACTION=check
t '[ ! -e "$W/stranger_ran" ] && grep -q "on this unit: shell none" "$REP"' "unknown version: an unknown app 25 is never run for --version" "$(why)"

echo "T16 the card must be armed with an intact stash: else refused before any write"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; rm -f "$C/g80apps/.installer/STATE"
before=$(snap "$R"); run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && grep -q "not armed by make_cartridge.sh" "$REP"' "no STATE: refused" "$(why)"
make_card "$C" install "$P/v1" "$P/tree1"; echo x >> "$C/g80apps/.installer/stash/AppUpgrade"
run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && grep -q "stash file(s) do not match STATE: AppUpgrade" "$REP"' "damaged stash: refused" "$(why)"
make_card "$C" install "$P/v1" "$P/tree1"; sed -i.bak 's/^state armed$/state disarmed/' "$C/g80apps/.installer/STATE"
run "$R" "$C"; code_is nochange
t 'grep -q "not armed: rebuild" "$REP"' "a disarmed card is not run" "$(why)"
make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_RELAUNCH=1 G80_TEST_DAMAGE_STASH=.lge.upgrade.xml; code_is installed_armed
restart_is no
t '[ "$(sha "$R/app/bin/AppXMData")" = "$(sha "$P/v1/AppXMData")" ] && cmp -s "$R/navi/AppUpgrade" "$INST" && grep -q "^state armed$" "$R/navi/g80apps/.installer/STATE"' \
  "stash damaged during the run: installed, nothing moved on the card" "$(sed -n '/Disarm/,$p' "$REP")"
t 'grep -q "CARD LEFT ARMED" "$REP"' "report: card left armed"

echo "T17 power cut inside the disarm (after step 1, 2, 3): STATE disarming; the next run finishes it"
for step in 1 2 3; do
    fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
    run "$R" "$C" G80_TEST_RELAUNCH=1 G80_TEST_CUT=disarm$step
    t 'grep -q "^state disarming$" "$R/navi/g80apps/.installer/STATE" && [ -z "$CODE" ]' "cut after step $step: STATE disarming, no result"
    case $step in
        1) t 'cmp -s "$R/navi/.lge.upgrade.xml" "$P/oem/.lge.upgrade.xml" && cmp -s "$R/navi/AppUpgrade" "$INST"' "step 1: factory xml back (Update no longer offered), our AppUpgrade still there" ;;
        3) t 'cmp -s "$R/navi/AppUpgrade" "$P/oem/AppUpgrade"' "step 3: all three back" ;;
    esac
    fresh_proc; run_here "$R" G80_TEST_RELAUNCH=1
    code_is already
    t 'disarmed "$R" && card_data_kept "$R"' "after step $step: the next run finished the disarm" "$(sed -n '/Disarm/,$p' "$REP")"
done

echo "T17b power cut inside a copy-first disarm step: the card's own file is copied, never moved"
for step in 1 2 3; do
    for at in copy placed; do
        fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
        run "$R" "$C" G80_TEST_RELAUNCH=1 G80_TEST_CUT=disarm$step$at
        case $step in 1) f=.lge.upgrade.xml ;; 2) f=$VER ;; 3) f=AppUpgrade ;; esac
        if [ $at = copy ]; then
            t 'cmp -s "$R/navi/._g80w_$f" "$P/oem/$f" && cmp -s "$R/navi/g80apps/.installer/stash/$f" "$P/oem/$f"' \
              "cut in step $step before the rename: the copy beside $f, the stash copy kept" "$(ls -la "$R/navi" "$R/navi/g80apps/.installer/stash")"
        else
            t 'cmp -s "$R/navi/$f" "$P/oem/$f" && cmp -s "$R/navi/g80apps/.installer/stash/$f" "$P/oem/$f" && [ ! -e "$R/navi/._g80w_$f" ]' \
              "cut in step $step after the rename: $f back at the root and still in the stash" "$(ls -la "$R/navi" "$R/navi/g80apps/.installer/stash")"
        fi
        fresh_proc; run_here "$R" G80_TEST_RELAUNCH=1
        code_is already
        t 'disarmed "$R" && card_data_kept "$R"' "cut in step $step ($at): the next run finished the disarm" "$(sed -n '/Disarm/,$p' "$REP"; ls -la "$R/navi")"
    done
done

echo "T18 restore and stock disarm the card"
fresh_root "$R"; make_card "$C" install "$P/v2" "$P/tree2"; run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
make_card "$C" restore "$P/v1" "$P/tree1"; fresh_proc
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is restored
restart_is yes
t 'factory_ok "$R"' "factory hashes back"
t '[ ! -e "$R/app/g80cp" ] && [ -d "$R/usr_data/g80/launcher" ]' "/app/g80cp removed, /usr_data/g80 kept"
t 'grep -q "Live swap of app 25 (factory)" "$REP" && grep -q "registered with UISM" "$REP"' "factory app relaunched and registered" "$(sed -n '/Live swap/,$p' "$REP")"
t 'disarmed "$R"' "restore card disarmed"
run "$R" "$C"; code_is factory_already
restart_is no
t 'disarmed "$R"' "already factory: card disarmed"
make_card "$C" stock "$P/v1" "$P/tree1"
before=$(snap "$R" | grep -v usr_data); run "$R" "$C"; code_is apps_off
restart_is no
t '[ -f "$R/usr_data/g80/disabled.once" ] && [ "$before" = "$(snap "$R" | grep -v usr_data)" ]' "disabled.once written, nothing else"
t 'disarmed "$R"' "stock card disarmed"
fresh_root "$R"; run "$R" "$C"; code_is not_installed
t 'disarmed "$R"' "nothing to turn off: card disarmed"
make_card "$C" stock "$P/v1" "$P/tree1" "FILE /app/bin/AppXMData payload/x 0000"
run "$R" "$C"; code_is nochange

echo "T19 lock: a live run blocks a second one; a stale lock is taken over; anything unclear is busy"
fresh_root "$R"; make_card "$C" check "$P/v1" "$P/tree1"
ln -s $$ "$R/tmp/g80cp.lock"
run "$R" "$C"; code_is busy
t '[ "$(readlink "$R/tmp/g80cp.lock")" = "$$" ]' "a busy run leaves the live run's lock in place"
rm -f "$R/tmp/g80cp.lock"; ln -s 999999 "$R/tmp/g80cp.lock"
run "$R" "$C"; code_is check_ok
t 'grep -q "removed a stale lock (pid 999999)" "$REP" && nolock' "stale lock taken over, then released" "$(why)"
ln -s "" "$R/tmp/g80cp.lock" 2>/dev/null || ln -s garbage "$R/tmp/g80cp.lock"
run "$R" "$C"; code_is busy
t '[ -L "$R/tmp/g80cp.lock" ]' "a lock without a pid (a run that just took it) is never removed"
rm -f "$R/tmp/g80cp.lock"; mkdir "$R/tmp/g80cp.lock"
run "$R" "$C"; code_is busy
t '[ -d "$R/tmp/g80cp.lock" ]' "an old-style lock directory is not removed"
rmdir "$R/tmp/g80cp.lock"

echo "T20 factory backup: temp file + verify + rename; a damaged backup is renewed only while the target is factory"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
BAK=$R/app/g80cp/backup/_app_bin_AppXMData
mkdir -p "$(dirname "$BAK")"; head -c 1000 "$FW/app/bin/AppXMData" > "$BAK"; echo junk > "$BAK.g80new"
run "$R" "$C" G80CP_ACTION=check; code_is check_ok
t 'grep -q "old backup does not verify" "$REP"' "check: a truncated backup is reported, not refused" "$(why)"
run "$R" "$C" G80_TEST_RELAUNCH=1 G80CP_ACTION=install; code_is installed
t '[ "$(sha "$BAK")" = "$(sha "$FW/app/bin/AppXMData")" ] && [ ! -e "$BAK.g80new" ]' "truncated backup (power cut mid-copy) renewed, temp file gone" "$(why)"
head -c 1000 "$FW/app/bin/AppXMData" > "$BAK"
make_card "$C" install "$P/v2" "$P/tree2"
before=$(snap "$R"); run "$R" "$C" G80_TEST_RELAUNCH=1; code_is nochange
t '[ "$before" = "$(snap "$R")" ]' "target already replaced + damaged backup: refused, nothing changed" "$(why)"

echo "T22 USB sticks: a label with a space (\\040 in /proc/mounts); a disarmed card in /navi never hides an armed stick"
# run_usb <root> [env...]: the installer as the guide runs it, the card already in place
run_usb() {
    local r=$1; shift
    rm -f "$r/kill.log" "$W/status"
    ( env G80_ROOT="$r" G80_TEST_NOSU=1 G80CP_CHILD=1 G80CP_STATUS="$W/status" G80CP_PYTHON="$PYI" "$@" bash "$W/AppUpgrade.copy" -SD > "$W/stdout" 2>&1 ) 2>/dev/null
    CODE=$(sed -n 's/^code=//p' "$W/status" | tail -1)
    OUTD=$(sed -n 's/^out=//p' "$W/status" | tail -1)
    REP="$OUTD/REPORT.txt"
}
U="$R/rw_data/media/NO NAME"
for navi in empty disarmed; do
    fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
    mkdir -p "$U"; cp -R "$C/." "$U/"
    printf '/dev/sda1 /rw_data/media/NO\\040NAME vfat ro,relatime 0 0\n' >> "$R/proc_mounts"
    if [ $navi = disarmed ]; then
        cp -R "$C/." "$R/navi/"; sed -i.bak 's/^state armed$/state disarmed/' "$R/navi/g80apps/.installer/STATE"
    fi
    run_usb "$R" G80_TEST_RELAUNCH=1; code_is installed
    t '[ "$(sha "$R/app/bin/AppXMData")" = "$(sha "$P/v1/AppXMData")" ]' "/navi $navi: installed from the stick \"NO NAME\"" "$(why)"
    t 'grep -q "^state disarmed$" "$U/g80apps/.installer/STATE" && [ -d "$OUTD" ] && case "$OUTD" in "$U"/*) true ;; *) false ;; esac' \
      "/navi $navi: the stick was disarmed and holds the report" "$OUTD; $(cat "$U/g80apps/.installer/STATE" 2>/dev/null | head -2)"
    t 'grep -q "remount,rw /rw_data/media/NO NAME\$" "$R/mount.log" && grep -q "remount,ro /rw_data/media/NO NAME\$" "$R/mount.log"' \
      "/navi $navi: the stick was remounted rw and back to ro by its full name" "$(cat "$R/mount.log" 2>/dev/null)"
done
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
mkdir -p "$U"; cp -R "$C/." "$U/"; printf '/dev/sda1 /rw_data/media/NO\\040NAME vfat ro,relatime 0 0\n' >> "$R/proc_mounts"
cp -R "$C/." "$R/navi/"
run_usb "$R" G80_TEST_RELAUNCH=1 G80CP_SRC_MP="/rw_data/media/NO NAME"; code_is installed
t 'grep -q "^state disarmed$" "$U/g80apps/.installer/STATE" && grep -q "^state armed$" "$R/navi/g80apps/.installer/STATE"' \
  "two armed cards: the guide's pick (G80CP_SRC_MP) is the one run and disarmed" "$(why)"

echo "T23 PATCH lines: the label files are made on the unit from its own factory files (no .qm on the card)"
labels_patched() { local l; for l in en es-na fr-na; do [ "$(sha "$1$LOC/DHAVN_AppHomeScreen_$l.qm")" = "$(patched_sha "$LOC/DHAVN_AppHomeScreen_$l.qm")" ] || return 1; done; }
no_gen() { ! ls -d "$1"/tmp/g80cp_gen_* >/dev/null 2>&1; }
for l in en es-na fr-na; do
    t '[ "$(patched_sha "$LOC/DHAVN_AppHomeScreen_$l.qm")" = "$(sha "$P/DHAVN_AppHomeScreen_$l.qm")" ]' \
      "known_versions PATCHED $l = what qm_patch.py makes of the factory file"
done
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
t '[ -z "$(find "$C" -name "*.qm")" ] && ! grep -q "^FILE .*\.qm " "$C/g80apps/.installer/manifest"' "the card carries no .qm file"
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t 'labels_patched "$R"' "labels installed = the PATCHED hashes" "$(why)"
t '[ "$(grep -c "PATCH .*made from this unit.s factory file (/app/share" "$REP")" = 3 ]' "made from the factory files in place (3)" "$(grep PATCH "$REP")"
t 'grep -q "DHAVN_AppHomeScreen_en.qm" "$R/app/g80cp/state" && [ "$(sha "$R/app/g80cp/backup/_app_share_AppHomeMenu_localization_DHAVN_AppHomeScreen_en.qm")" = "$(sha "$FW$LOC/DHAVN_AppHomeScreen_en.qm")" ]' \
  "state file lists the labels; the factory backup verifies"
t 'no_gen "$R"' "nothing of the PATCH files left in /tmp"
# the unit already patched and its backup factory: the patched file in place is used as is (re-arm)
make_card "$C" install "$P/v2" "$P/tree2"; fresh_proc
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t '[ "$(grep -c "is already the patched file" "$REP")" = 3 ] && labels_patched "$R"' "already patched: used as is, labels unchanged" "$(why)"
# the file in place unknown but the backup factory: refused (the FILE check stays binding)
echo tampered >> "$R$LOC/DHAVN_AppHomeScreen_fr-na.qm"; before=$(snap "$R")
make_card "$C" install "$P/v1" "$P/tree1"; fresh_proc; run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && armed "$R"' "unknown label in place: nothing changed, card armed" "$(why)"
t 'grep -q "fr-na.qm: made from this unit.s factory file (/app/g80cp/backup" "$REP"' "the patch itself is made from the verified backup" "$(grep PATCH "$REP")"
# a tool that makes the wrong bytes: refused before any write
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
printf 'import sys\nopen(sys.argv[2], "wb").write(open(sys.argv[1], "rb").read() + b"x")\n' > "$C/g80apps/.installer/tools/qm_patch.py"
before=$(snap "$R"); run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && armed "$R"' "wrong result: nothing changed, card armed" "$(why)"
t 'grep -q "did not give the expected result" "$REP" && no_gen "$R"' "report names it; /tmp cleaned" "$(why)"
# the tool missing
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; rm "$C/g80apps/.installer/tools/qm_patch.py"
before=$(snap "$R"); run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ] && grep -q "tools/qm_patch.py is missing" "$REP"' "tool missing: nothing changed" "$(why)"
# a manifest whose expected hash is not what this unit's file gives (another version's patch)
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
sed -i.bak "s|^PATCH $LOC/DHAVN_AppHomeScreen_en.qm [0-9a-f]*|PATCH $LOC/DHAVN_AppHomeScreen_en.qm $(printf '%064d' 0)|" "$C/g80apps/.installer/manifest"; rm -f "$C/g80apps/.installer/manifest.bak"
before=$(snap "$R"); run "$R" "$C"; code_is nochange
t '[ "$before" = "$(snap "$R")" ]' "unexpected PATCH hash: nothing changed" "$(why)"
# check action: the patch is made and checked, nothing written
fresh_root "$R"; make_card "$C" check "$P/v1" "$P/tree1"
before=$(snap "$R"); run "$R" "$C"; code_is check_ok
t '[ "$before" = "$(snap "$R")" ] && [ "$(grep -c "the result is the expected one" "$REP")" = 3 ] && no_gen "$R"' "check: patches made and checked, nothing written" "$(why)"
# Python 2.7 (the unit has 2.6): a whole install, then a restore back to factory
if [ -x "$PY2" ]; then
    fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
    PYI_SAVE=$PYI; PYI=$PY2
    run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
    t 'labels_patched "$R"' "Python 2.7: labels installed = the PATCHED hashes" "$(why)"
    make_card "$C" restore "$P/v1" "$P/tree1"; fresh_proc
    run "$R" "$C" G80_TEST_RELAUNCH=1; code_is restored
    t 'factory_ok "$R"' "Python 2.7: restore puts the factory labels back"
    PYI=$PYI_SAVE
else
    echo "    SKIP Python 2.7 run: no $PY2"
fi

echo "T24 the system font cache: made by the unit's own fc-cache at the end of an install, never a reason to fail"
mkfc() { mkdir -p "$R/usr/bin"; printf '#!/bin/bash\n%s\n' "$1" > "$R/usr/bin/fc-cache"; chmod 755 "$R/usr/bin/fc-cache"; }
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
mkfc "umask > '$W/fc_ran'; echo \$HOME > '$W/fc_home'"; rm -f "$W/fc_ran"; ( umask 077; run "$R" "$C" G80_TEST_RELAUNCH=1; echo "$CODE" > "$W/fc_code"; echo "$REP" > "$W/fc_rep" )
CODE=$(cat "$W/fc_code"); REP=$(cat "$W/fc_rep"); code_is installed
t '[ "$(cat "$W/fc_ran" 2>/dev/null)" = 0022 ] && grep -q "system font cache is up to date" "$REP"' "fc-cache ran, its files readable for the apps (umask 022)" "$(cat "$W/fc_ran" 2>/dev/null; why)"
t '[ "$(cat "$W/fc_home")" = /nonexistent ]' "and not with our HOME: a cache in ~/.fontconfig would keep it from making the system's" "$(cat "$W/fc_home")"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; mkfc 'exit 3'
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t 'grep -q "fc-cache ended with 3" "$REP" && disarmed "$R"' "fc-cache fails: a note, the install is complete" "$(why)"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"; mkfc 'exec sleep 30'
run "$R" "$C" G80_TEST_RELAUNCH=1 G80_TEST_FC_LIMIT=2; code_is installed
t 'grep -q "fc-cache took too long" "$REP" && disarmed "$R"' "fc-cache hangs: stopped, the install is complete" "$(why)"
fresh_root "$R"; make_card "$C" install "$P/v1" "$P/tree1"
run "$R" "$C" G80_TEST_RELAUNCH=1; code_is installed
t 'grep -q "no fc-cache on this unit" "$REP"' "no fc-cache: a note, the install is complete" "$(why)"
fresh_root "$R"; make_card "$C" check "$P/v1" "$P/tree1"; rm -f "$W/fc_ran"; mkfc "touch '$W/fc_ran'"
run "$R" "$C"; code_is check_ok
t '[ ! -e "$W/fc_ran" ]' "a check does not run it"

if [ -n "${G80_CARTRIDGE:-}" ]; then
    if [ "$FIXTURE_MODE" = 1 ]; then
        echo "    SKIP T21 real cartridge check (needs real firmware, running in synthetic fixture mode)"
    else
        echo "T21 the real armed cartridge from make_cartridge.sh ($G80_CARTRIDGE) as a check (the i386 shell cannot run here)"
        fresh_root "$R"
        before=$(snap "$R"); run "$R" "$G80_CARTRIDGE" G80CP_ACTION=check; code_is check_ok
        t '[ "$before" = "$(snap "$R")" ]' "real cartridge as check: nothing changed"
        t 'cmp -s "$R/navi/AppUpgrade" "$G80_CARTRIDGE/AppUpgrade"' "real cartridge stays armed after a check"
    fi
fi

echo
echo "test_installer $([ $FAIL = 0 ] && echo PASS || echo FAIL) ($PASS passed, $FAIL failed)"
[ $FAIL = 0 ]
