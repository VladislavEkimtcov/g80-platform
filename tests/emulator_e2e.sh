#!/bin/bash
# End-to-end test of the Apps cartridge in the emulator (spec 70 section 8; spec 60 section 7 for the
# installer parts). Unattended; never touches instance 3.
#
#   tests/emulator_e2e.sh [--fast] [--keep] [--rebuild] [--revert <snapshot>] [E1 ... E12]
#
# The parity gate of the repo split (T1.6): every program and card here is built only from the new
# repos: this platform (./build.sh, g80card pack-core) and the app repos beside it ($G80_APPS_DIR,
# default the folder holding g80-platform: g80-app-carplay, -durak, -q20, -broadsheet, each package.sh).
# The cards are armed by g80card install, not by the frozen make_cartridge.sh. The OEM files (the card's
# root package, the firmware) come from the developer's own backups, as before.
#
# The card is the OEM navigation card in miniature: its REAL root package files (AppUpgrade,
# .lge.upgrade.xml, .lge.upgrade_enc.xml and the card's own .ver, checked against the OEM card backup's
# SHA-256 list) plus a stand-in map file (no Bin/Lib: AppNavi without maps crash-loops at boot), armed on the Mac by
# g80card and turned into a FAT image. Images (not folders) go into the slot, so what the car
# writes (the disarm, Documents/) survives an eject and a re-insert, and is read back on the Mac (mtools).
#
#   E0 (always)  preflight: overlay gopro boots with the armed card in the slot, the 8 targets are factory
#   E1  check (G80CP_ACTION=check): CHECK ONLY, nothing changes, the card stays armed
#   E2  start screen, nobody taps: "Canceled - nothing was changed", installer never ran, card armed
#   E3  install the owner's way: UISM popup OK -> start screen -> tap "Install Apps launcher" ->
#       closing line -> "Restarting" -> the factory reset (MICOM 0164, SHIMS M7) -> the unit boots again ->
#       INSTALLED, live swap, card DISARMED (its own files back at the root byte for byte, ours in armed/),
#       guide ends by itself; D7: re-insert -> no update popup (factory version); tile -> grid lists
#       CarPlay, 20 Questions, Durak (apps are found by their tile name, never by grid position)
#   E4  20 Questions and CarPlay open from their tiles and close; Durak from the card: /navi rw while it runs, Documents/durak/ written, ro again after it closed;
#       open again, `sd eject` mid-game -> Durak killed, launcher alive, "Apps card removed", Settings
#       reachable; `sd insert` -> Durak back, its save still on the card
#   E5  USB stick with g80apps/: its app listed, Documents/ on the stick; mount options recorded
#   E11 the car's own pop-ups with Apps in front (system 1.9.2): an armed card goes in while the grid shows ->
#       BACK (the car closes it), again -> Cancel answered as the factory apps do, again with a game open (from
#       a stick) -> the game is hidden, then back, again -> OK: the car runs the card (canceled on its start screen)
#   E12 the car's Surround Sound screen (spec 30 section 14): the wheel changes the entry, the car's switch follows, the installed g80-sound changes
#       what it plays while it plays; the entry is there again when the screen is opened again
#   E7  kill the launcher 3 times -> disabled.auto, the shell still answers FG; after the next reboot (E6's):
#       disabled.auto kept as .last only, launcher back
#   E8  stock (card armed for stock): apps_off, card disarmed, g80cp_off stays; reboot with the card ->
#       factory app from the backup path, disabled.once consumed; after the next reboot with a card without
#       g80cp_off (E6's): shell + launcher again
#   E6  reboot with the disarmed card: no update popup, Register XMDATA, launcher up, Durak listed; then
#       the checks E7 and E8 left for this reboot (one boot instead of three)
#   E9  restore (card armed for restore): RESTORED + disarmed, factory hashes; reboot -> factory app
#   E10 refused installs (unit factory again): damaged payload -> NO CHANGE, selftest fails ->
#       selftest_failed; the card stays armed in both
#
#   --fast     G80CP_TIME_SCALE=0.25 for the guide (E3 always runs at real time)
#   --keep     leave the VM running at the end, with the card in its slot (build/e2e/kept_card.img)
#   --rebuild  build every package again. Without it a package is reused when nothing it is made of has changed
#              (tests/build_pkgs.sh: by file content, so uncommitted edits count)
#   G80_E2E_PKGS=D (environment)  use the .g80pkg files in folder D as they are (one g80.core-*, one per app), for
#              example the files a release serves, instead of building them
#   --revert T revert overlay gopro to snapshot T before booting (default: snapshot "pre-apps")
#   --card-dir D  the install card is folder D (for example a card the desktop installer prepared: the
#              installer dry run, T3.4) instead of the one g80card arms here; D is copied, never changed.
#              Use it with E3 E4 (the other scenarios build their own cards).
#
# Scenarios depend on each other (E3 installs what E4-E8 use); run them in the default order
# E1 E2 E3 E4 E5 E11 E12 E7 E8 E6 E9 E10. Boots: E0, E3's own restart, E8's stock boot, E6, E9 (5; was 7). Checks
# left pending without an E6 get a reboot of their own before the next other scenario or at the end.
# A boot that hits the emulator boot flake is rebooted within seconds (boot_state); perf.txt ends with the
# boot count and the total time.
# Waits end when the thing has happened (until_guest and its users); the seconds given are only limits.
# Evidence: build/e2e/<run stamp>/ (reports, guide.txt, logs, screenshots, mounts).
set -u
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/.." && pwd)
emu="$repo/emulator/g80emu"
export G80_INSTANCE=${G80_INSTANCE:-1}
[ "$G80_INSTANCE" = 3 ] && { echo "instance 3 belongs to another agent" >&2; exit 2; }
OVL=gopro
FAST=""; REBUILD=""; KEEP=0; REVERT=""; SCEN=""; CARD_DIR=""
while [ $# -gt 0 ]; do
    case "$1" in
        --fast) FAST=1 ;; --keep) KEEP=1 ;; --rebuild) REBUILD=--rebuild ;;
        --revert) REVERT=$2; shift ;;
        --card-dir) CARD_DIR=$2; shift ;;
        E[0-9]|E10|E11|E12) SCEN="$SCEN $1" ;;
        *) echo "unknown $1" >&2; exit 2 ;;
    esac
    shift
done
[ -n "$SCEN" ] || SCEN="E1 E2 E3 E4 E5 E11 E12 E7 E8 E6 E9 E10"   # E7, E8 before E6: one reboot serves all three
WEB_PORT=$((8080 + G80_INSTANCE - 1))
W="http://127.0.0.1:$WEB_PORT"
RUNDIR=${G80_EMU_DIR:-$HOME/Downloads/NaU/g80_emu}/run; [ "$G80_INSTANCE" -gt 1 ] && RUNDIR=${RUNDIR}_$G80_INSTANCE
MICOM_LOG=$RUNDIR/micom.log
EV="$repo/build/e2e/$(date +%Y%m%d_%H%M%S)"
mkdir -p "$EV"
SCALE=1; [ -n "$FAST" ] && SCALE=0.25
OEM=${G80_OEM_STOCK:-$HOME/Downloads/NaU/magic_sd/g80mod/oem_stock}
LIST=${G80_OEM_LIST:-$HOME/Downloads/NaU/oem_sd_card_backup_20261120/files_sha256.txt}
NAVI=${G80_NAVI_APPS_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked/navi_apps}
# the package's own .ver, named after the car it is for (2017_G80_..., 2016_Genesis_...): the only one in $OEM
VER=$(cd "$OEM" 2>/dev/null && ls -- *.ver 2>/dev/null)
case "$VER" in
    '') echo "no .ver file in $OEM (G80_OEM_STOCK: the factory update's root files)" >&2; exit 1 ;;
    *[[:space:]]*) echo "more than one .ver in $OEM (or a space in its name): $VER" >&2; exit 1 ;;
esac
PKG="AppUpgrade .lge.upgrade.xml .lge.upgrade_enc.xml $VER"

PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); printf '  PASS %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/       /'; return 0; }
gx()  { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
now() { date +%s; }
# ---- waiting. Every wait ends as soon as the thing has happened; its number of seconds is only the limit (then the
# check after it fails as it would have after a fixed pause). A fixed sleep stays only where the test shows that
# nothing happens, where the unit needs time with an empty slot, or where a person's reading time is played.
until_guest() {   # <limit s> <guest shell condition>: polled inside the guest (0.3 s), in calls of at most 4 s so that
    # a unit that restarts in between costs one short call; 0 = it became true
    local end=$(( $(now) + $1 )) polls=$(( $1 < 4 ? $1 * 3 + 1 : 12 ))
    while :; do
        gx "n=0; while [ \$n -lt $polls ]; do if { $2; } >/dev/null 2>&1; then echo GOT; break; fi; sleep 0.3; n=\$((n + 1)); done" 12 | grep -q '^GOT' && return 0
        [ "$(now)" -lt "$end" ] || return 1
    done
}
LLOG=/usr_data/g80/log/launcher.log; SLOG=/usr_data/g80/log/shell.log; CLOG=/navi/Documents/carplay/carplay.log
line_after() { until_guest "${4:-15}" "tail -n +$(($2 + 1)) $1 2>/dev/null | grep -a -q '$3'"; }   # <file> <line base> <grep pattern> [limit s]
llog_wait() { line_after $LLOG "$@"; }
slog_wait() { line_after $SLOG "$@"; }
clog_wait() { line_after $CLOG "$@"; }
gone() { until_guest "${2:-5}" "! pidof $1"; }                 # <program> [limit s]
pid_gone() { until_guest "${2:-5}" "! kill -0 $1"; }           # <pid> [limit s]
tap() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"down\"}" >/dev/null; perl -e 'select(undef,undef,undef,0.12)'
        curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"up\"}" >/dev/null; }
car_popup() {   # 0 = one of the car's own pop-ups is open (UISM's log, this boot): it covers the home screen and takes every tap
    # by number: 26 closing while 41 has already replaced it leaves 41 open
    gx "awk '/UIStateManager.log START/ {split(\"\", o)} /ShowPopupWithButtons/ {o[\$NF] = 1} /OnHandlePopupResponse/ {split(\$0, f, /[][]+/); for (i in f) if (f[i] ~ /HandlePopupResponse/) delete o[f[i + 3]]} END {n = 0; for (i in o) n++; print (n > 0)}' /log_data/log/log.log" | grep -q '^1'
}
close_car_popup() {   # HOME closes any of them unanswered (OK on the update pop-up would run the card)
    local i
    for i in 1 2 3; do car_popup || return 0; key ccp_home; sleep 1; done
    ! car_popup
}
tile_tap() {   # tap the Apps tile; the emulator sometimes takes the first tap as focus only: two more tries, each noted.
    # Logs the tap -> "FG response sent" latency to perf.txt; no FG three times = check UISM (a hung UISM drops taps)
    local s0 t0 try
    for try in 1 2 3; do
        # "Navigation is currently unavailable" comes some seconds after a card went in, on a busy Mac after our HOME
        car_popup && { echo "       (one of the car's pop-ups is over the home screen: HOME closes it)"; close_car_popup; sleep 1; }
        s0=$(shell_lines); t0=$(perl -MTime::HiRes=time -e 'printf "%d", time * 1000')
        tap $TILE_X $TILE_Y
        if slog_wait "$s0" 'FG response sent' 6; then
            echo "tile->FG $(( $(perl -MTime::HiRes=time -e 'printf "%d", time * 1000') - t0 )) ms (tap $try, incl. ~0.3 s polling)" >> "$PERF"
            return 0
        fi
        [ $try = 3 ] || echo "       NOTE no FG after tap $try: tapping again"
    done
    uism_check tile_tap
    return 1
}
key() { curl -s -XPOST "$W/api/key" -d "{\"id\":\"$1\",\"action\":\"tap\"}" >/dev/null; }
key_in() {   # <key>: press it and wait until the shell has had both of its events (press, release), with Apps in front
    local s0; s0=$(shell_lines); key "$1"
    until_guest 5 "[ \$(tail -n +$((s0 + 1)) $SLOG | grep -c 'rx event 8[0-9] ') -ge 2 ]"
}
jog_send() { curl -s -XPOST "$W/api/jog" -d "{\"dial\":\"ccp\",\"steps\":$1}" >/dev/null; }   # CCP jog spin, +N = clockwise
JOG_BAD=0; JOG_WHY=""
jog() {   # <steps>: spin, and wait until every step has reached the shell (one "rx event 104" each). 1 = some did not
    # (JOG_WHY): then the focus is not where the test thinks it is, and a push would open the wrong thing. In some
    # boots of 2026-12-22 no step ever arrived: the encoder came after UISM had looked for it (fixed, SHIMS R5). What
    # the unit looked like is kept in jog_dead_*.txt
    local s0 got n=${1#-}
    s0=$(shell_lines); jog_send "$1"
    until_guest 8 "[ \$(tail -n +$((s0 + 1)) $SLOG | grep -c 'rx event 104 ') -ge $n ]" && return 0
    got=$(shell_since "$s0" | grep -c 'rx event 104 ')
    JOG_BAD=$((JOG_BAD + 1)); JOG_WHY="the jog dial: only $got of $n steps reached Apps"
    echo "       NOTE $JOG_WHY (evidence $EV/jog_dead_$JOG_BAD.txt)"
    gx "date; uptime; cat /proc/bus/input/devices; ps -eo pid,lstart,args | grep -E 'jogd|UIStateManagerDaemon|AppXMData|g80launcher' | grep -v grep
        for p in \$(pidof UIStateManagerDaemon) \$(pidof g80-jogd); do echo pid \$p; ls -l /proc/\$p/fd | grep -E 'input|usb|hid'; done
        tail -40 $SLOG; tail -20 $LLOG" 40 > "$EV/jog_dead_$JOG_BAD.txt"
    return 1
}
shot() { sleep 0.5; "$emu" shot "$EV/$1.png" >/dev/null 2>&1 && echo "       screenshot $EV/$1.png"; }
# ---- UISM health and performance (lesson of 2026-12-01, SHIMS M8): UISM can deadlock inside its Qt4 D-Bus stack
# (main thread vs its CPUWDTThreadSPI thread); then taps on the Apps tile do nothing, which looks like a slow or
# memory-starved unit but is not. UISM kicks the MICOM watchdog (019a) every 5 s: the kick cadence in the host-side
# micom.log is a free, exact liveness and responsiveness signal. micom_sim resets the VM after 90 s without a kick,
# as the car's MICOM would; we detect the hang sooner, keep the evidence, and wait for that reset.
PERF=$EV/perf.txt; HANGS=0; BOOTS=0; FLAKES=0; RUN_T0=$(date +%s)
hms_s() { awk -F: '{printf "%d", $1 * 3600 + $2 * 60 + $3}'; }
kick_age() {   # s since UISM's last watchdog kick (999 = none in the recent log)
    local l n; l=$(tail -n 4000 "$MICOM_LOG" 2>/dev/null | grep -- '-> 019a' | tail -1 | cut -c1-8)
    [ -n "$l" ] || { echo 999; return; }
    n=$(( $(date +%T | hms_s) - $(printf '%s' "$l" | hms_s) )); [ $n -lt 0 ] && n=$((n + 86400)); echo $n
}
kick_maxgap() {   # <micom.log line>: the longest gap between kicks since then (s), and the kick count
    tail -n +$(($1 + 1)) "$MICOM_LOG" 2>/dev/null | grep -E -- '-> 019a|micom_sim start|CPU watchdog' | awk '
        /micom_sim start|CPU watchdog/ {p = ""; next}
        {split($1, a, ":"); t = a[1] * 3600 + a[2] * 60 + a[3]; if (p != "") {d = t - p; if (d < 0) d += 86400; if (d > m) m = d}; p = t; n++}
        END {printf "%.1f s over %d kicks", m, n}'
}
uism_hung() {   # 0 when UISM looks hung: running, but no watchdog kick for 40 s (checked twice)
    gx 'pidof UIStateManagerDaemon' | grep -q '[0-9]' || return 1
    [ "$(kick_age)" -ge 40 ] || return 1
    sleep 10; [ "$(kick_age)" -ge 40 ]
}
uism_evidence() {   # <file>: what UISM's threads wait on, and the watchdog thread's stack
    gx 'u=$(pidof UIStateManagerDaemon); for t in /proc/$u/task/*; do echo "$(basename $t) $(cat $t/comm) wchan=$(cat $t/wchan) syscall=$(cat $t/syscall)"; done
        w=$(grep -l CPUWDTThreadSPI /proc/$u/task/*/comm | head -1 | cut -d/ -f5)
        [ -n "$w" ] && command -v gdb >/dev/null && gdb -p $w -batch -ex "bt 25" 2>&1 | grep "^#"' 120 > "$1"
}
uism_check() {   # <label>: report a UISM hang (OEM bug, not a test failure) and ride out the watchdog reset
    local b f=$EV/${1}_uism_hang.txt
    uism_hung || return 0
    HANGS=$((HANGS + 1))
    printf '  UISM HANG during %s: no watchdog kick for %s s (OEM Qt4 D-Bus deadlock, SHIMS M8; the car would reset)\n' "$1" "$(kick_age)"
    uism_evidence "$f"; echo "       evidence $f"; shot "${1}_uism_hang"
    echo "UISM HANG $1 kick_age=$(kick_age)" >> "$PERF"
    b=$(boot_id); new_boot "$b" && echo "       MICOM watchdog reset the unit; it booted again" || echo "       no watchdog reset seen (is micom_sim new enough?)"
    return 1
}
perf_begin() { PS_T=$(now); PS_M=$(wc -l < "$MICOM_LOG" 2>/dev/null | tr -dc 0-9); PS_M=${PS_M:-0}; }
perf_end() {   # <label>: one line per scenario: wall time, UISM kick cadence, guest memory and load
    local mem ld
    mem=$(gx "free | awk '/buffers\\/cache/ {printf \"%d MB used, %d MB free\", \$3 / 1024, \$4 / 1024}'")
    ld=$(gx 'cut -d" " -f1-3 /proc/loadavg')
    printf '%-4s %4d s | max kick gap %s | guest %s | load %s\n' "$1" $(( $(now) - PS_T )) "$(kick_maxgap "$PS_M")" "$mem" "$ld" | tee -a "$PERF" | sed 's/^/  perf /'
}
TILE_X=365; TILE_Y=240        # SiriusXM Data / Apps tile on the home screen (scratch/gopro/m0_boot.png)
# The launcher grid is driven with the CCP keys (push opens the focused tile, jog moves the focus): emulator
# taps on the grid sometimes deliver the release only with the next input (seen 2026-11-30).
# Apps are found by the name on their tile, never by position: the grid order follows pinned, "order",
# name, and changes whenever an app is added or pinned.
tile_id() {   # <tile name>: the app id whose app.json "name" is that, on any medium (card or stick); the id is
              # the folder name (the launcher requires it): app.json may hold other "id"s (menu_item, launcher 1.5.0)
    gx "for f in /navi/g80apps/*/app.json /rw_data/media/*/g80apps/*/app.json /rw_data/media/*/*/g80apps/*/app.json; do [ -f \"\$f\" ] || continue; tr -d '\\n' < \"\$f\" | grep -q '\"name\" *: *\"$1\"' && { d=\${f%/app.json}; echo \${d##*/}; }; done" | head -1
}
tile_index() {   # <app id>: its tile index in the launcher's last scan (the grid order), or nothing
    gx 'grep "scan:" /usr_data/g80/log/launcher.log | tail -1' | sed 's/.*apps (\(.*\) ).*/\1/' \
        | tr ' ' '\n' | grep -v '^$' | grep -n -x -- "$1" | cut -d: -f1 | awk '{print $1 - 1}'
}
in_front() { gx "grep -E 'FG response sent|BG request' $SLOG | tail -1" | grep -q 'FG response'; }   # Apps has the screen
# open_tile <tile name> [wait s]: on the grid, move the focus to that tile and push; sets OPEN_ID and
# OPEN_PID. 1 (with the reason in OPEN_WHY) when the name is not on the grid or the launcher did not open it.
popup_ok() {   # a card without maps makes the car say "Navigation is currently unavailable." (26); since system 1.9.2 it
    # shows over Apps too and takes the keys: press its OK
    # (the last pop-up line of any kind: 41 takes the place of 26 without a "closed" line for 26)
    gx "grep -a ' popup [0-9]' /usr_data/g80/log/launcher.log | tail -1" | grep -q 'popup 26 shown' || return 1
    local l0; l0=$(llog_lines); key_in ccp_push; llog_wait "$l0" 'popup 26 closed' 5
}
# app_action <app id> <rows down> <result pattern>: MENU on its tile, that row, and for a dialog its left button
app_action() {
    local idx l0; idx=$(tile_index "$1"); [ -n "$idx" ] || return 1
    focus_tile "$idx" && key_in ccp_menu && jog "$2" && key_in ccp_push || return 1
    [ -n "${3:-}" ] || return 0
    shot "${S}_$1_dialog"
    l0=$(llog_lines); jog -1 && key_in ccp_push || return 1
    llog_wait "$l0" "$3" 30; llog_since "$l0" | grep -q "$3"
}
focus_tile() { jog "-${2:-12}" && { [ "$1" -eq 0 ] || jog "$1"; }; }   # <tile index> [steps back first]: from the first tile
open_tile() {
    local id idx l0 n
    OPEN_ID=""; OPEN_PID=""; OPEN_WHY=""
    if ! in_front; then   # keys would go to the car's own apps, and one lost tap would fail everything after it (2026-12-22)
        echo "       NOTE Apps is not in front: HOME and its tile again before opening $1"
        key ccp_home; sleep 3; tile_tap || { OPEN_WHY="Apps does not come to the front"; return 1; }
        sleep 1
    fi
    popup_ok
    id=$(tile_id "$1"); [ -n "$id" ] || { OPEN_WHY="no app.json names '$1'"; return 1; }
    idx=$(tile_index "$id"); [ -n "$idx" ] || { OPEN_WHY="'$1' ($id) is not in the launcher's last scan"; return 1; }
    OPEN_ID=$id
    l0=$(llog_lines)
    # the focus stops at the first tile: sweep back by the grid size plus a margin, not a 40-detent flood (every
    # detent is a key event through UISM's D-Bus; floods widen its deadlock window, SHIMS M8)
    n=$(gx 'grep "scan:" /usr_data/g80/log/launcher.log | tail -1' | sed 's/.* \([0-9]*\) apps.*/\1/'); n=${n:-8}
    focus_tile "$idx" $((n + 4 > 20 ? 20 : n + 4)) || { OPEN_WHY=$JOG_WHY; return 1; }
    key ccp_push
    llog_wait "$l0" "open $id from .* pid [0-9]" "${2:-10}"
    OPEN_PID=$(llog_since "$l0" | sed -n "s/.*open $id from .* pid \([0-9]*\).*/\1/p" | tail -1)
    [ -n "$OPEN_PID" ] || { OPEN_WHY="launcher did not open $id (tile $idx): $(llog_since "$l0" | tail -5)"; uism_check "open_$id"; return 1; }
    llog_wait "$l0" "ready $id after" 15   # q20 takes ~4 s
    llog_since "$l0" | grep -o "ready $id after [0-9]* ms" | tail -1 | sed 's/^/open->/' >> "$PERF"
}

# ---------------------------------------------------------------- cards (images)
work=$(mktemp -d "${TMPDIR:-/tmp}/apps_e2e.XXXXXX")
[ -n "$work" ] && [ -d "$work" ] || { echo "no work folder"; exit 1; }
oem=$work/oem
mkdir -p "$oem"
# No navigation program folders (Bin, Lib): without the real map data UISM's AppNavi from the card crash-loops
# at boot and the load sequence never reaches app 25 / Settings (seen 2026-11-30). A stand-in map file shows
# that the builder and the disarm leave the OEM files alone; the maps themselves: real-image run (spec 70 §8).
mkdir -p "$oem/Data"; echo "stand-in map data" > "$oem/Data/map_standin.bin"
for f in $PKG; do
    [ "$(shasum -a 256 "$OEM/$f" | cut -c1-64)" = "$(grep " \./$f\$" "$LIST" | cut -c1-64)" ] || { echo "$OEM/$f is not the OEM card's file"; exit 1; }
    cp "$OEM/$f" "$oem/$f"
done
OEMSHA=$(cd "$oem" && shasum -a 256 AppUpgrade .lge.upgrade.xml "$VER")
# ---- packages, built only from the new repos (the parity gate)
APPS=${G80_E2E_APPS:-"carplay durak q20 broadsheet"}
G80CARD() { PYTHONPATH="$repo/g80card" python3 -m g80card "$@"; }
pk=$work/pkgs; mkdir -p "$pk"
if [ -n "${G80_E2E_PKGS:-}" ]; then             # ready-made files (what a release or g80-source serves), not built here
    cp "$G80_E2E_PKGS"/g80.core-*.g80pkg "$pk/core.g80pkg" || { echo "need exactly one g80.core-*.g80pkg in $G80_E2E_PKGS"; exit 1; }
    for a in $APPS; do cp "$G80_E2E_PKGS/$a-"*.g80pkg "$pk/" || exit 1; done
    (cd "$G80_E2E_PKGS" && shasum -a 256 ./*.g80pkg) | sed 's/^/  ready-made /' > "$EV/sources.txt"
else
    "$here/build_pkgs.sh" $REBUILD "$pk" "$EV" $APPS > "$EV/sources.txt" || { cat "$EV/sources.txt"; echo "packages failed"; exit 1; }
fi
cat "$EV/sources.txt"
APKG=""
for a in $APPS; do APKG="$APKG $(ls "$pk/$a-"*.g80pkg)" || exit 1; done
echo "  platform $(git -C "$repo" log -1 --format='%h %s' | cut -c1-60)$(git -C "$repo" diff --quiet HEAD -- . || echo ' (+ uncommitted changes)')" | tee -a "$EV/sources.txt"
# mkcard <name> <action>: a copy of the OEM card armed by g80card (then mkimg <name>)
mkcard() {
    rm -rf "${work:?}/${1:?}"; cp -R "$oem" "$work/$1"
    G80CARD install "$work/$1" --core "$pk/core.g80pkg" --arm "$2" $APKG > "$EV/g80card_$1.txt" 2>&1 \
        || { echo "g80card install $1 failed"; tail -20 "$EV/g80card_$1.txt"; exit 1; }
}
mkimg() { G80_FAT_LABEL=OEMNAVI "$emu" fatimg "$work/$1" "$work/$1.img" 256 >/dev/null 2>&1 || { echo "fatimg $1 failed"; exit 1; }; }
mkcard install install; mkimg install
mkcard stock stock; mkimg stock
mkcard restore restore; mkimg restore
# E10: a damaged payload, and a broken shell whose hash is re-stamped (passes the card check, fails
# --selftest on the unit)
mkcard e10a install; printf 'x' >> "$work/e10a/g80apps/.installer/payload/AppXMData"; mkimg e10a
mkcard e10b install
head -c 4096 "$work/install/g80apps/.installer/payload/AppXMData" > "$work/e10b/g80apps/.installer/payload/AppXMData"
nsha=$(shasum -a 256 "$work/e10b/g80apps/.installer/payload/AppXMData" | cut -c1-64)
sed -i.bak "s|^\(FILE /app/bin/AppXMData payload/AppXMData\) .*|\1 $nsha|" "$work/e10b/g80apps/.installer/manifest"; rm -f "$work/e10b/g80apps/.installer/manifest.bak"
mkimg e10b
# the USB stick: one app (a copy of Durak under its own id)
mkdir -p "$work/usb/g80apps"; cp -R "$work/install/g80apps/durak" "$work/usb/g80apps/durakusb"
python3 - "$work/usb/g80apps/durakusb/app.json" <<'PY'
import json, sys
p = sys.argv[1]; j = json.load(open(p)); j['id'] = 'durakusb'; j['name'] = 'Durak USB'; json.dump(j, open(p, 'w'))
PY
G80_FAT_LABEL=APPSUSB "$emu" fatimg "$work/usb" "$work/usb.img" 256 >/dev/null 2>&1 || { echo "fatimg usb failed"; exit 1; }
if [ -n "$CARD_DIR" ]; then   # the install card from elsewhere (the desktop installer): a copy, as an image
    [ -f "$CARD_DIR/g80apps/.installer/STATE" ] || { echo "--card-dir $CARD_DIR: not an armed Apps card"; exit 1; }
    rm -rf "$work/install" "$work/install.img"; cp -R "$CARD_DIR" "$work/install"; mkimg install
    echo "  install card: $CARD_DIR ($(awk '$1=="state" || $1=="action" {printf "%s %s; ", $1, $2}' "$CARD_DIR/g80apps/.installer/STATE"))" | tee -a "$EV/sources.txt"
fi
CARD=$work/install.img
cp -c "$CARD" "$work/armed.img" 2>/dev/null || cp "$CARD" "$work/armed.img"   # stays armed: E11 needs the update offer after E3 used $CARD
FACT=$(awk '$1=="FACTORY" {print $3 "  " $2}' "$repo/core/install/known_versions.txt")
TARGETS=$(awk '$1=="FACTORY" {print $2}' "$repo/core/install/known_versions.txt" | tr '\n' ' ')
# img_sha <img>: sha256 of the three package files at the image's root, read on the Mac (mtools)
img_sha() {
    local f d=$work/peek
    mkdir -p "$d"
    for f in AppUpgrade .lge.upgrade.xml "$VER"; do rm -f "$d/$f"; mcopy -n -i "$1@@1M" "::/$f" "$d/$f" 2>/dev/null; done
    (cd "$d" && shasum -a 256 AppUpgrade .lge.upgrade.xml "$VER" 2>/dev/null)
}

WEBPID=""
cleanup() {
    [ -n "$WEBPID" ] && kill $WEBPID 2>/dev/null
    if [ "$KEEP" = 0 ]; then "$emu" stop >/dev/null 2>&1 || true; else echo "  kept VM (instance $G80_INSTANCE)"; fi
    rm -rf "${work:?}"
}
trap cleanup EXIT

LOGBASE=0
log_lines() { local n; n=$(gx 'wc -l < /log_data/log/log.log' 15 | tr -dc 0-9); echo "${n:-0}"; }
# boot_state <log.log line base, 0 = unknown>: "up" (AppSettings runs: it is launched only after app 25
# registered), "flake" or "wait". The emulator boot flake (apps/STATUS.md 07:50): about every other boot
# uxlaunch restarts the X session ~20 s in, a second UISM starts, logs "Can't create the shared memory ->
# error code : 4" and launches nothing. That line comes within seconds, so a flaked boot is rebooted at once
# instead of after the whole AppSettings wait. Flake = that error after the base, after the last
# "Launch MOSTMANAGER" and after the last UISM start (a healthy boot never logs it; the base is unknown right after a snapshot revert, the
# VM being down), or, with a known base, UISM started twice since it.
boot_state() {
    local r
    r=$(gx "pidof AppSettings >/dev/null && echo up; awk -v b=$1 'NR > b && /Launch MOSTMANAGER/ {m = NR} NR > b && /UIStateManager.log START/ {s++; t = NR} NR > b && /Can.t create the shared memory/ {e = NR} END {print (e > m && e > t) ? 1 : 0, s + 0}' /log_data/log/log.log" 15 | tr '\n' ' ')
    case "$r" in *up*) echo up; return ;; esac
    set -- $r
    if [ "${1:-0}" = 1 ] || { [ "${base_known:-}" = 1 ] && [ "${2:-0}" -ge 2 ]; }; then echo flake; else echo wait; fi
}
boot() {   # [sd dir]: (re)boot overlay gopro, optionally with a card in the SD slot; up to 3 tries (boot_state).
    # LOGBASE = log.log lines before this boot (boot_log). BOOTS counts boots for the summary.
    local i try st base
    LOGBASE=$(log_lines); base=$LOGBASE
    for try in 1 2 3; do
        "$emu" stop >/dev/null 2>&1
        if [ -n "${1:-}" ]; then "$emu" run "$OVL" --sd "$1" >/dev/null || return 1
        else "$emu" run "$OVL" >/dev/null || return 1; fi
        BOOTS=$((BOOTS + 1))
        "$emu" wait 600 >/dev/null 2>&1; "$emu" micom >/dev/null 2>&1
        # the VM was down: an overlay's log.log may hold older boots (and their pop-ups); this one starts about here
        [ "$LOGBASE" -gt 0 ] || LOGBASE=$(log_lines)
        st=wait
        for i in $(seq 1 120); do st=$(base_known=$([ "$base" -gt 0 ] && echo 1) boot_state "$base"); [ "$st" = wait ] || break; sleep 2; done
        [ "$st" = up ] && break
        if [ "$st" = flake ]; then echo "  boot try $try: emulator boot flake (UISM started twice), rebooting at once"; FLAKES=$((FLAKES + 1))
        else echo "  boot try $try: AppSettings never started in 6 min, rebooting"; fi
        base=$(log_lines)
    done
    [ "$st" = up ] || { echo "  boot: AppSettings never started in 3 tries"; return 1; }
    until_guest 80 "tail -n +$((LOGBASE + 1)) /log_data/log/log.log | grep -a -q 'Launch SETTING'"
    if [ -n "${1:-}" ]; then   # a card with a newer version in the slot at boot: UISM asks; answer Cancel
        answer_popup cancel "$LOGBASE" 25 && echo "       (UISM's update popup at boot answered: Cancel)"
    fi
    if [ -z "$WEBPID" ] || ! kill -0 "$WEBPID" 2>/dev/null; then
        curl -s -o /dev/null -m 2 "$W/" && { echo "port $WEB_PORT is taken by another web panel: stop it first"; exit 2; }
        "$emu" web --port "$WEB_PORT" > "$EV/web.txt" 2>&1 & WEBPID=$!
        for i in $(seq 1 50); do curl -s -o /dev/null "$W/" && break; sleep 0.2; done
    fi
}
boot_log() {   # this boot's lines of log.log: after LOGBASE, from the last "Launch MOSTMANAGER"
    # (syslogd sometimes misses the start of a boot, SHIMS 5.3: then everything after LOGBASE)
    gx "awk -v b=$LOGBASE 'NR>b {l[NR]=\$0; if (/Launch MOSTMANAGER/) n=NR} END{if(!n) n=b+1; for(i=n;i<=NR;i++) if (i in l) print l[i]}' /log_data/log/log.log | grep -a -E '(Launch|Register) [A-Z_-]+ |OnXMDataAppFinished|AbnormalTermination|Forcibly' | grep -v MOSTDriver" 40
}
factory_same() {   # all eight targets are the factory files
    local got
    got=$(gx "sha256sum $TARGETS" 40)
    [ "$(printf '%s\n' "$got" | sort)" = "$(printf '%s\n' "$FACT" | sort)" ]
}
# UISM shows its own "If you press 'OK', the update will start" popup when a card with a newer version is
# inserted (or present at boot): OK runs the card the factory way (UISM: OnHandleUpgrade, Launch UPGRADE).
POPUP_OK_X=1038; POPUP_OK_Y=290; POPUP_CANCEL_X=1038; POPUP_CANCEL_Y=424
popup_wait() {   # <log.log line base> [limit s]: 0 = UISM showed an update popup since then. 1 = it did not: ends 4 s after UISM
    # compared the card's version with the unit's (VERDICT=1: it looked at the card and offers nothing), else at the limit
    local new="tail -n +$(($1 + 1)) /log_data/log/log.log"
    VERDICT=0
    until_guest "${2:-15}" "$new | grep -a -q -E 'ShowPopupWithButtons 1 41|Upgrade Version Compare Result'"
    until_guest 1 "$new | grep -a -q 'Upgrade Version Compare Result'" && VERDICT=1
    until_guest $((VERDICT * 4)) "$new | grep -a -q 'ShowPopupWithButtons 1 41'"
}
answer_popup() {   # <ok|cancel> <log.log line base> [limit s]: wait for an update popup after that line, then tap OK or
    # Cancel; 1 if none appeared (never tap blindly: Cancel's spot is near the Settings tile)
    local l0 i
    popup_wait "$2" "${3:-15}" || return 1
    for i in 1 2 3; do     # a tap that comes while the pop-up still opens is lost (2026-12-22): only UISM's answer counts
        sleep 1; l0=$(log_lines)     # drawn
        if [ "$1" = ok ]; then tap $POPUP_OK_X $POPUP_OK_Y; else tap $POPUP_CANCEL_X $POPUP_CANCEL_Y; fi
        until_guest 6 "tail -n +$((l0 + 1)) /log_data/log/log.log | grep -a -q 'OnHandlePopupResponse \[[0-9]*\]\[[0-9]*\]\[41\]'" && return 0
        car_popup || return 0        # closed all the same: never tap what is behind it
        echo "       NOTE the update pop-up did not take the tap ($i): again"
    done
    return 1
}
insert() {   # <dir> [ok]: insert the card; answer UISM's popup with Cancel (default) or OK (run it via UISM)
    local u0
    "$emu" sd eject >/dev/null 2>&1; u0=$(log_lines); sleep 3; "$emu" sd insert "$1" >/dev/null 2>&1   # 3 s: media.py SD_SWAP_GAP
    # OK: ends as soon as the popup is there; a busy host makes log.log lag by minutes (2026-12-22)
    if [ "${2:-}" = ok ]; then answer_popup ok "$u0" 120 || { echo "       no update popup after the insert"; return 1; }
    else answer_popup cancel "$u0" 15 || true; fi
    until_guest 10 '[ -d /navi/g80apps ]'
}
R=""
launch() {   # <env...>: run the card as UISM does (root, /tmp copy), wait for the guide to end
    # Its own copy, not /tmp/AppUpgrade: UISM copies that one again about 0.5 s after each insert
    # (NOWAIT=1: return at once; call launch_wait later. One g80emu exec at a time: it is serial)
    gx "rm -f /tmp/g80cp_e2e.out /tmp/g80cp_e2e.end; cp /navi/AppUpgrade /tmp/g80cp_e2e_run; chmod 755 /tmp/g80cp_e2e_run
        export DISPLAY=:0 XAUTHORITY=/home/meego/.Xauthority G80CP_TIME_SCALE=$SCALE $*
        nohup sh -c '/tmp/g80cp_e2e_run -SD > /tmp/g80cp_e2e.out 2>&1; : > /tmp/g80cp_e2e.end' >/dev/null 2>&1 &
        echo started" >/dev/null
    T0=$(now)
    [ "${NOWAIT:-}" = 1 ] || launch_wait '[ -f /tmp/g80cp_e2e.end ] && '
}
launch_wait() {   # [condition &&]: until the card's run is over; launch() adds that AppUpgrade itself has returned
    # the guide removes its pid file last, the installer its lock (pgrep -f would match this exec)
    until_guest "${LAUNCH_LIMIT:-420}" "${1:-}[ ! -f /tmp/g80cp_guide.pid ] && [ ! -L /tmp/g80cp.lock ]"
    T_RUN=$(( $(now) - T0 ))
    R=$(gx 'ls -dt /navi/g80probe/*_* /log_data/g80probe/*_* /tmp/g80probe/*_* 2>/dev/null | head -1')
}
code() { gx "cat $R/RESULT_CODE 2>/dev/null"; }
boot_id() { gx 'cat /proc/sys/kernel/random/boot_id' 10 | grep -E '^[0-9a-f-]{36}$'; }
new_boot() {   # <old boot id> [log.log line base]: wait (up to 300 s) for a boot id other than <old>; 0 = with
    # AppSettings running, 2 = new boot but AppSettings never started (or, with a base, the emulator boot flake
    # seen: returned at once, see boot_state), 1 = no new boot
    local b s=1 st
    local end=$(( $(now) + 300 ))
    while [ "$(now)" -lt $end ]; do
        b=$(boot_id)
        if [ -n "$b" ] && [ "$b" != "$1" ]; then
            [ $s = 1 ] && { BOOTS=$((BOOTS + 1)); "$emu" logfix >/dev/null 2>&1; }   # "g80emu wait" does it in boot()
            s=2; st=$(base_known=${2:+1} boot_state "${2:-0}")
            [ "$st" = up ] && return 0
            [ "$st" = flake ] && [ -n "${2:-}" ] && { FLAKES=$((FLAKES + 1)); return 2; }
        fi
        sleep 2
    done
    return $s
}
pull_report() {   # <name>
    mkdir -p "$EV/$1"
    for f in REPORT.txt RESULT RESULT_CODE guide.txt selftest_AppXMData.g80new.txt; do "$emu" pull "$R/$f" "$EV/$1/$f" >/dev/null 2>&1; done
    "$emu" pull /usr_data/g80/log/shell.log "$EV/$1/shell.log" >/dev/null 2>&1
    "$emu" pull /usr_data/g80/log/launcher.log "$EV/$1/launcher.log" >/dev/null 2>&1
    gx '/bin/ps -eo pid,ppid,user,args 2>/dev/null || ps' > "$EV/$1/ps.txt"
    boot_log > "$EV/$1/boot_log.txt"
}
app25_exe() { gx 'for p in $(pgrep -f AppXMData); do echo "$p $(readlink /proc/$p/exe)"; done'; }
shell_lines() { local n; n=$(gx "cat /usr_data/g80/log/shell.log 2>/dev/null | wc -l" | tr -dc 0-9); echo "${n:-0}"; }
shell_since() { gx "tail -n +$(($1 + 1)) /usr_data/g80/log/shell.log 2>/dev/null"; }

# start_tap <answer index>: wait for the install card's start screen (x15_ask prints where each button
# landed) and tap button 0 (Install Apps launcher) or 1 (Cancel)
start_tap() {
    local line x y w h
    until_guest 100 "grep -q '^button $1 ' /tmp/g80cp_guide_*/ask_out.txt"
    line=$(gx "grep -h '^button $1 ' /tmp/g80cp_guide_*/ask_out.txt 2>/dev/null | tail -1" 10)
    [ -n "$line" ] || return 1
    set -- $line; x=$4; y=$5; w=$6; h=$7
    sleep 1; shot start_screen
    tap $((x + w / 2)) $((y + h / 2)); echo "       tapped '$3' at $((x + w / 2)),$((y + h / 2))"
    return 0
}
# card_state: what the card in the slot says about itself (STATE + the root package files' hashes)
card_state() { gx 'awk "\$1==\"state\"" /navi/g80apps/.installer/STATE; cd /navi && sha256sum AppUpgrade .lge.upgrade.xml '"$VER"' 2>/dev/null'; }
# the card's own files at its root, byte for byte, and no temp file of the copy-first disarm left over
oem_at_root() { [ "$(gx "cd /navi && sha256sum AppUpgrade .lge.upgrade.xml $VER 2>/dev/null; ls -a | grep '^\._g80w_'")" = "$OEMSHA" ]; }
armed_in_slot() { gx 'head -c 300 /navi/AppUpgrade | grep -c "G80 Apps: checked installer"; awk "\$1==\"state\" {print \$2}" /navi/g80apps/.installer/STATE' | tr '\n' ' ' | grep -q '^1 armed'; }
navi_opts() { gx "awk '\$2==\"/navi\" {print \$4}' /proc/mounts | tail -1"; }
llog_since() { gx "tail -n +$(($1 + 1)) /usr_data/g80/log/launcher.log 2>/dev/null"; }
llog_lines() { local n; n=$(gx "cat /usr_data/g80/log/launcher.log 2>/dev/null | wc -l" | tr -dc 0-9); echo "${n:-0}"; }

# ---------------------------------------------------------------- E0 preflight
echo "== E0 preflight (instance $G80_INSTANCE, overlay $OVL)"
perf_begin
"$emu" stop >/dev/null 2>&1
if [ -n "$REVERT" ]; then
    "$emu" snap "$OVL" --revert "$REVERT" >/dev/null || { echo "revert $REVERT failed"; exit 1; }
elif "$emu" snap "$OVL" --list 2>/dev/null | grep -q 'pre-apps'; then
    "$emu" snap "$OVL" --revert pre-apps >/dev/null || { echo "revert pre-apps failed"; exit 1; }
else
    "$emu" snap "$OVL" pre-apps >/dev/null && echo "  snapshot pre-apps taken"
fi
boot "$CARD" || { echo "boot failed"; exit 1; }
gx 'grep -c g80-jogd-wait /etc/inittab' | grep -q '^[1-9]' || { echo "overlay $OVL has the old jog stand-in (the dial is dead in some boots): revert it to its snapshot, boot it, g80emu fixup, stop, take the snapshot again"; exit 1; }
gx 'pidof UIStateManagerDaemon' | grep -q '[0-9]' && ok "UISM running" || { bad "UISM never started"; exit 1; }
# on a busy host log.log runs minutes behind (2026-12-22: written 4 min after the event): look for up to 5 min
for _ in $(seq 150); do boot_log | grep -q 'Register XMDATA' && break; sleep 2; done
boot_log | grep -q 'Register XMDATA' && ok "factory app 25 registered at boot" || bad "no Register XMDATA this boot" "$(boot_log)"
factory_same && ok "the eight target files are factory" || { bad "targets are not factory (revert the overlay)" "$(gx "sha256sum $TARGETS")"; exit 1; }
# an unpatched DIS: the snapshot may hold /usr_data/g80 from an older run (the old restore card leaves it in
# place); a factory unit has none
if gx '[ -e /usr_data/g80 ] && echo Y' | grep -q Y; then
    gx 'rm -rf /usr_data/g80; if [ -e /app/g80cp ]; then mount -n -o remount,rw /; rm -rf /app/g80cp; sync; mount -n -o remount,ro /; fi; sync' 30 >/dev/null
    echo "       removed a stale /usr_data/g80 (and /app/g80cp) left in the snapshot by an older run"
fi
# a new unit has no font cache; a snapshot taken after any GTK program ran as root has one, and hides an install that does
# not make it (that is how the slow first text stayed unseen until 2026-12-28)
gx 'rm -rf /var/cache/fontconfig; sync' 30 >/dev/null
gx '[ -e /usr_data/g80 ] || [ -e /app/g80cp ] || echo Y' | grep -q Y && ok "unpatched DIS: no /usr_data/g80, no /app/g80cp" || bad "stale Apps state on the unit"
armed_in_slot && ok "the armed cartridge is in the SD slot" || { bad "card not armed at /navi" "$(card_state)"; exit 1; }
gx 'cat /proc/mounts' > "$EV/E0_mounts.txt"; echo "       /navi options: $(navi_opts)"
shot E0_home

perf_end E0
# ---- one reboot for several scenarios. E7 (launcher deaths) and E8 (stock card) leave their after-a-reboot
# checks in PENDING instead of booting for them: E6's reboot with the disarmed card runs them all. Each boot
# costs ~100 s and is where the emulator boot flake strikes, so the default order puts E7 and E8 before E6.
# The kill switch at that boot (apps/shell kill_switch_decide): disabled.auto is renamed to .last at every
# boot, disabled.once is consumed by the first one (E8's stock boot), and the install card has no g80cp_off.
PENDING=""
defer() { PENDING="$PENDING $1"; echo "       (its after-a-reboot checks wait for the next reboot with the disarmed card)"; }
after_boot_E7() {
    gx '[ -f /usr_data/g80/disabled.auto.last ] && [ ! -f /usr_data/g80/disabled.auto ] && echo Y' | grep -q Y && ok "E7 after the reboot: disabled.auto kept as .last only" || bad "E7: marker after reboot" "$(gx 'ls -la /usr_data/g80')"
    gx 'pidof g80launcher' | grep -q '[0-9]' && ok "E7 after the reboot: launcher back" || bad "E7: launcher not back"
}
after_boot_E8() {
    app25_exe | grep -q '/app/bin/AppXMData$' && gx 'pidof g80launcher' | grep -q '[0-9]' \
        && ok "E8 after the next boot (a card without g80cp_off): the shell and launcher again" || bad "E8: after the stock boot" "$(app25_exe; gx 'ls -la /usr_data/g80')"
}
reboot_checks() {   # [E6]: reboot with the disarmed card; E6's own checks (with E6), then the pending ones
    local bl c
    boot "$CARD" || bad "reboot with the disarmed card"
    if [ "${1:-}" = E6 ]; then
        bl=$(boot_log); printf '%s\n' "$bl" > "$EV/E6_boot_log.txt"
        printf '%s\n' "$bl" | grep -q 'Register XMDATA' && ok "Register XMDATA after reboot" || bad "no Register XMDATA" "$bl"
        printf '%s\n' "$bl" | awk '/Register XMDATA/{r=1} /Launch SETTING/{if (r) s=1} END{exit !s}' && ok "Settings launched after the shell registered" || bad "Settings not launched after XMDATA" "$bl"
        gx 'pidof g80launcher' | grep -q '[0-9]' && ok "launcher up" || bad "launcher not up"
        [ -n "$(tile_index "$(tile_id Durak)")" ] && ok "Durak listed from the disarmed card" || bad "Durak not listed"
        popup_wait "$LOGBASE" 25 && bad "update popup at boot" || ok "D7: no update popup at boot with the disarmed card$([ $VERDICT = 1 ] && echo ' (UISM compared the versions)')"
    fi
    for c in $PENDING; do $c; done
    PENDING=""
}

for S in $SCEN; do
    # checks still waiting for a reboot, and this scenario is not one that can share it: reboot for them now
    # (E7 needs a running launcher, so it never follows E8's stock boot without that reboot)
    case "$S:$PENDING" in
        E6:*|E8:*) ;;
        E7:*after_boot_E8*) echo "== reboot for the pending checks ($PENDING)"; perf_begin; reboot_checks; perf_end reboot ;;
        E7:*) ;;
        *:?*) echo "== reboot for the pending checks ($PENDING)"; perf_begin; reboot_checks; perf_end reboot ;;
    esac
    echo "== $S"
    perf_begin
    case $S in
    E1)
        insert "$CARD" || bad "insert the card"
        before=$(gx "sha256sum $TARGETS; ls -la /usr_data/g80 2>&1" 40)
        launch G80CP_ACTION=check G80CP_NOGUIDE=1; pull_report E1
        [ "$(code)" = check_ok ] && ok "check: CHECK ONLY ($T_RUN s)" || bad "check result '$(code)'" "$(gx "tail -20 $R/REPORT.txt")"
        [ "$before" = "$(gx "sha256sum $TARGETS; ls -la /usr_data/g80 2>&1" 40)" ] && ok "nothing changed" || bad "something changed"
        armed_in_slot && ok "card still armed" || bad "card not armed after a check" "$(card_state)" ;;
    E2)
        insert "$CARD" || bad "insert the card"
        before=$(gx "sha256sum $TARGETS; ls -la /usr_data/g80 2>&1" 40)
        launch      # the guide; nobody taps the start screen
        G2=$(gx 'ls -dt /navi/g80probe/cancel_* 2>/dev/null | head -1')
        [ -n "$G2" ] && ok "cancelled run left its guide.txt on the card ($G2)" || bad "no cancel_* report folder" "$(gx 'ls /navi/g80probe')"
        "$emu" pull "$G2/guide.txt" "$EV/E2_guide.txt" >/dev/null 2>&1
        grep -q "'code': 'cancelled'" "$EV/E2_guide.txt" 2>/dev/null && grep -q '^i_cancelled timeout' "$EV/E2_guide.txt" \
            && ok "start screen unanswered -> Canceled - nothing was changed, ended by itself ($T_RUN s)" || bad "guide.txt" "$(head -14 "$EV/E2_guide.txt" 2>/dev/null)"
        gx 'ls -d /navi/g80probe/install_* 2>/dev/null' | grep -q . && bad "the installer ran" || ok "the installer never ran"
        [ "$before" = "$(gx "sha256sum $TARGETS; ls -la /usr_data/g80 2>&1" 40)" ] && ok "nothing changed" || bad "something changed"
        armed_in_slot && ok "card still armed (Update is offered again)" || bad "card not armed" "$(card_state)" ;;
    E3)
        n0=$(gx 'wc -l < /log_data/log/log.log' | tr -d ' ')
        B0=$(boot_id); m0=$(wc -l < "$MICOM_LOG" 2>/dev/null || echo 0)
        # the owner's way: insert, UISM asks, OK -> UISM runs the card -> start screen -> Install
        insert "$CARD" ok || bad "insert + OK on UISM's popup"
        T0=$(now)
        start_tap 0 && ok "start screen shown, tapped Install Apps launcher" || bad "no start screen" "$(gx 'cat /tmp/g80cp_guide_*/ask_out.txt')"
        sleep 2; shot E3_progress
        LAUNCH_LIMIT=600 launch_wait
        # the guide restarts the unit after its closing line (spec 70 section 4.4): wait for the new boot
        new_boot "$B0" "$n0"; nb=$?
        case $nb in
            0) ok "unit restarted (new boot id, AppSettings up) $(( $(now) - T0 )) s after the tap" ;;
            2) ok "unit restarted (new boot id)"
               echo "       AppSettings did not start after the reset (emulator boot flake, apps/STATUS.md): rebooting as boot() does"
               boot "$CARD" ;;
            *) bad "no restart" "$(tail -n +$((m0 + 1)) "$MICOM_LOG" | grep -E '0164|Reset')" ;;
        esac
        tail -n +$((m0 + 1)) "$MICOM_LOG" | grep -q 'HW Peripheral Reset: VM reset' \
            && ok "reset asked the factory way: MICOM 0164 (LgeDBus_ResetHWPeripheral)" || bad "no 0164 in the MICOM log"
        until_guest 30 'pidof g80launcher'; sleep 2; shot E3_home_after_restart
        R=$(gx 'ls -dt /navi/g80probe/install_* 2>/dev/null | head -1')
        pull_report E3; "$emu" pull "$R/restart.txt" "$EV/E3/restart.txt" >/dev/null 2>&1
        gx "tail -n +$((n0 + 1)) /log_data/log/log.log | grep -a -c 'Launch UPGRADE'" | grep -q '^[1-9]' \
            && ok "UISM ran the card (OK on its popup -> Launch UPGRADE)" || bad "no Launch UPGRADE"
        fin=$(gx "tail -n +$((n0 + 1)) /log_data/log/log.log | grep -a 'OnUpgradeAppFinished' | tail -1")
        { [ -z "$fin" ] || printf '%s' "$fin" | grep -q 'exitCode=0'; } \
            && ok "UISM: upgrade app ran until the reset (${fin:+exitCode=0}${fin:-no OnUpgradeAppFinished})" || bad "upgrade app exit" "$fin"
        grep -q 'system font cache is up to date' "$EV/E3/REPORT.txt" 2>/dev/null && ok "the installer ran fc-cache" || bad "no font cache line in the report" "$(grep -i font "$EV/E3/REPORT.txt" 2>/dev/null)"
        gx 'printf "import time, cairo\nc = cairo.Context(cairo.ImageSurface(0, 9, 9)); t = time.time()\nc.select_font_face(\"Sans\"); c.text_extents(\"x\")\nprint(int((time.time() - t) * 1000))\n" > /tmp/first_text.py' >/dev/null
        ft=$(gx "su meego -c 'HOME=/nonexistent python /tmp/first_text.py'" 60 | tr -dc 0-9)
        [ -n "$ft" ] && [ "$ft" -lt 3000 ] && ok "an app's first text takes $ft ms (without the font cache: 18 s and more)" || bad "first text of an app: '${ft:-no answer}' ms"
        [ "$(code)" = installed ] && ok "install: INSTALLED, ended by itself after $T_RUN s" || bad "install result '$(code)'" "$(gx "tail -40 $R/REPORT.txt")"
        gx "tail -n +$((n0 + 1)) /log_data/log/log.log | grep -a -c 'Launch XMDATA'" | grep -q '^[1-9]' \
            && ok "UISM relaunched app 25 itself" || bad "no relaunch by UISM" "$(gx "sed -n '/Live swap/,\$p' $R/REPORT.txt")"
        gx "grep -q 'registered with UISM' $R/REPORT.txt && echo Y" | grep -q Y && ok "shell registered without a restart" || bad "no registration"
        app25_exe | grep -q '/app/bin/AppXMData$' && ok "app 25 runs /app/bin/AppXMData" || bad "app 25 process" "$(app25_exe)"
        gx 'pidof g80launcher' | grep -q '[0-9]' && ok "launcher running" || bad "launcher not running" "$(gx 'tail -20 /usr_data/g80/log/shell.log')"
        gx '[ -d /usr_data/g80/apps ] && echo Y' | grep -q Y && bad "apps on the DIS" || ok "no apps on the DIS (/usr_data/g80/apps absent)"
        oem_at_root && ok "card DISARMED: AppUpgrade, .lge.upgrade.xml, .ver at its root are the OEM card's own, byte for byte" || bad "card root after the disarm" "$(card_state)"
        gx "grep -q '^state disarmed' /navi/g80apps/.installer/STATE && head -c 300 /navi/g80apps/.installer/armed/AppUpgrade | grep -q 'G80 Apps: checked installer' && echo Y" | grep -q Y \
            && ok "STATE disarmed, our installer kept in armed/" || bad "STATE / armed" "$(gx 'cat /navi/g80apps/.installer/STATE; ls -la /navi/g80apps/.installer/armed')"
        gx "[ -s $R/RESTART ] && grep -q '^final timeout' $R/restart.txt && grep -q '^restart requested' $R/restart.txt && echo Y" | grep -q Y \
            && ok "guide: closing line shown, then restart.txt written before the reset" || bad "restart.txt" "$(gx "ls $R; head -14 $R/restart.txt")"
        gx "[ -e $R/guide.txt ] && echo Y" | grep -q Y && bad "guide.txt written: the guide outlived the reset" "$(gx "cat $R/guide.txt | head -5")" \
            || ok "no guide.txt: the guide did not outlive the reset"
        # D7: the disarmed card offers no update (factory version); UISM's lines after the insert are kept
        "$emu" sd eject >/dev/null 2>&1; u0=$(log_lines); sleep 3; "$emu" sd insert "$CARD" >/dev/null 2>&1
        popup_wait "$u0" 20 && bad "D7: UISM still offers an update" || ok "D7: re-inserted disarmed card: no update popup$([ $VERDICT = 1 ] && echo ' (UISM compared the versions)')"
        gx "tail -n +$((u0 + 1)) /log_data/log/log.log | grep -a -i -E 'upgrade|version|\\.ver|checksum' | head -60" > "$EV/E3_D7_uism.txt"
        echo "       UISM lines after the re-insert: $EV/E3_D7_uism.txt ($(wc -l < "$EV/E3_D7_uism.txt" | tr -d ' ') lines)"
        # the tile -> launcher grid with Durak from the card
        s0=$(shell_lines)
        until_guest 15 "grep 'scan:' $LLOG | tail -1 | grep -q durak"
        key ccp_home; sleep 3; tile_tap; sleep 1
        shell_since "$s0" | grep -q 'FG response sent' && ok "tile tap -> Apps in front" || bad "no FG" "$(shell_since "$s0")"
        for n in "CarPlay" "20 Questions" "Durak"; do
            i=$(tile_index "$(tile_id "$n")")
            [ -n "$i" ] && ok "launcher lists $n from the card (tile $i)" || bad "$n not listed" "$(gx 'tail -20 /usr_data/g80/log/launcher.log')"
        done
        shot E3_grid ;;
    E4)
        # the other apps on the card open by their tile name and close again (before Durak: /navi must be
        # read-only again once the last app closed)
        for n in "20 Questions"; do
            open_tile "$n" && gx "kill -0 $OPEN_PID 2>/dev/null && echo Y" | grep -q Y \
                && ok "$n opens from its tile ($OPEN_ID, pid $OPEN_PID)" || bad "$n did not open" "$OPEN_WHY"
            shot "E4_$OPEN_ID"
            [ -n "$OPEN_PID" ] || continue
            key ccp_back; pid_gone "$OPEN_PID" 5   # 20 Questions: BACK on its title = back-unhandled; CarPlay: BACK parks it
            for i in 1 2 3; do pid_gone "$OPEN_PID" 0 && break; gx "kill $OPEN_PID" >/dev/null; pid_gone "$OPEN_PID" 4; done
            gx "kill -0 $OPEN_PID 2>/dev/null && echo Y" | grep -q Y && bad "$n still running" || ok "$n closed"
        done
        # CarPlay (spec 30 section 5.2, launcher 1.4.0/1.5.0): fullscreen; the CCP MENU key opens the launcher's menu
        # over it (Minimize / Clear navi arrow / 3 toggles / Stop CarPlay), all through UISM's real key path
        if open_tile CarPlay; then
            ok "CarPlay opens from its tile ($OPEN_ID, pid $OPEN_PID)"
            cpid=$OPEN_PID; clog_wait 0 'engine start' 15
            es=$(gx 'grep "engine start" /navi/Documents/carplay/carplay.log | tail -1')
            echo "$es" | grep -q ' 1280x720,' && ok "CarPlay got the whole screen (window 1280x720)" || bad "CarPlay window size" "$es"
            shot E4_carplay
            l0=$(llog_lines); key ccp_menu; llog_wait "$l0" "menu carplay: open"
            llog_since "$l0" | grep -q "menu carplay: open" && ok "MENU opens the launcher's menu over CarPlay" \
                || bad "MENU did not open the menu" "$(llog_since "$l0" | tail -5)"
            shot E4_carplay_menu
            key ccp_menu; llog_wait "$l0" "menu carplay: back (menu)"
            llog_since "$l0" | grep -q "menu carplay: back (menu)" && ok "MENU again: back to CarPlay" \
                || bad "MENU again" "$(llog_since "$l0" | tail -5)"
            shot E4_carplay_back
            l0=$(llog_lines); key ccp_menu; llog_wait "$l0" "menu carplay: open"; key ccp_push; llog_wait "$l0" "park carplay: menu"
            llog_since "$l0" | grep -q "park carplay: menu" && ok "Minimize parks CarPlay (the grid shows)" \
                || bad "Minimize" "$(llog_since "$l0" | tail -5)"
            shot E4_carplay_minimized
            l0=$(llog_lines); idx=$(tile_index carplay)
            focus_tile "${idx:-0}" && key ccp_push; llog_wait "$l0" "unpark carplay: tile"
            llog_since "$l0" | grep -q "unpark carplay: tile" && ok "the tile brings CarPlay back" \
                || bad "unpark" "$(llog_since "$l0" | tail -5)"
            # CarPlay 1.3.1 (JOG=knob): BACK goes to the iPhone only while its picture is up; on the plug-in
            # screen (no phone here) BACK hides CarPlay, never a dead key. Then the tile brings it back.
            l0=$(llog_lines); key ccp_back; llog_wait "$l0" "park carplay: app asked"
            llog_since "$l0" | grep -q "park carplay: app asked" && ok "BACK without a picture parks CarPlay (the grid shows)" \
                || bad "BACK on the plug-in screen" "$(llog_since "$l0" | tail -5)"
            shot E4_carplay_back_parked
            l0=$(llog_lines); focus_tile "${idx:-0}" && key ccp_push; llog_wait "$l0" "unpark carplay: tile"
            llog_since "$l0" | grep -q "unpark carplay: tile" && ok "the tile brings CarPlay back after BACK" \
                || bad "unpark after BACK" "$(llog_since "$l0" | tail -5)"
            # launcher 1.5.0: CarPlay's own item "Clear navi arrow" (app.json menu_item) -> "menu hud-clear" to the
            # app -> engine (docs/43 section 4.1k); then back to CarPlay. No phone here: the engine logs the ask.
            l0=$(llog_lines); c0=$(gx 'wc -l < /navi/Documents/carplay/carplay.log'); key ccp_menu; llog_wait "$l0" "menu carplay: open"; jog 1
            shot E4_carplay_menu_clear; key ccp_push; llog_wait "$l0" "menu carplay: back (item)"; clog_wait "${c0:-0}" "hud clear asked"
            llog_since "$l0" | grep -q "menu carplay: item hud-clear" && llog_since "$l0" | grep -q "menu carplay: back (item)" \
                && ok "Clear navi arrow: the item reaches CarPlay and the menu goes back to it" || bad "Clear navi arrow" "$(llog_since "$l0" | tail -5)"
            gx "tail -n +$((${c0:-0} + 1)) /navi/Documents/carplay/carplay.log" | grep -q "hud clear asked" \
                && ok "Clear navi arrow reached the engine (carplay.log)" || bad "engine did not log the clear" "$(gx 'tail -5 /navi/Documents/carplay/carplay.log')"
            # launcher 1.7.0 + CarPlay 1.2.0: three toggles (app.json menu_items, "stay": true) under Clear navi arrow:
            # Bad cable guard is row 2 (Minimize = 0); Stop CarPlay is always the last row (the focus stops there, however many
            # items CarPlay adds; the menu scrolls since launcher 1.9.0). A toggle keeps the menu open, flips the setting (saved to Documents/carplay/config.txt) and relabels its row.
            l0=$(llog_lines); c0=$(gx 'wc -l < /navi/Documents/carplay/carplay.log'); key ccp_menu; llog_wait "$l0" "menu carplay: open"; jog 2
            key ccp_push; clog_wait "${c0:-0}" "setting: RIDE_OUT=0"; until_guest 5 "grep -q '^RIDE_OUT=0' /navi/Documents/carplay/config.txt"
            sleep 1; shot E4_carplay_menu_toggle    # 1 s: the menu must still be open then
            llog_since "$l0" | grep -q "menu carplay: item ride-out" && ! llog_since "$l0" | grep -q "menu carplay: back (item)" \
                && ok "Bad cable guard: the toggle reaches CarPlay and the menu stays open" || bad "toggle" "$(llog_since "$l0" | tail -5)"
            # the engine logs the new value in carplay.log ("setting: RIDE_OUT=0"); the adapter saves it to config.txt
            gx "tail -n +$((${c0:-0} + 1)) /navi/Documents/carplay/carplay.log" | grep -q "setting: RIDE_OUT=0" \
                && ok "the engine took RIDE_OUT=0" || bad "engine did not take the toggle" "$(gx 'tail -5 /navi/Documents/carplay/carplay.log')"
            gx "grep -q '^RIDE_OUT=0' /navi/Documents/carplay/config.txt && echo Y" | grep -q Y \
                && ok "the toggle saved RIDE_OUT=0 to Documents/carplay/config.txt" || bad "toggle not saved" "$(gx 'cat /navi/Documents/carplay/config.txt')"
            # CarPlay 1.8.0: a change that needs a restart says so in a pop-up (launcher 1.10.0's notice); OK closes it, the menu stays
            llog_since "$l0" | grep -q "notice: Restart the car" && ok "the restart pop-up shows" || bad "no restart pop-up" "$(llog_since "$l0" | tail -5)"
            key ccp_push; llog_wait "$l0" "popup 0 closed (picked)"
            llog_since "$l0" | grep -q "popup 0 closed (picked)" && ! llog_since "$l0" | grep -q "menu carplay: back (item)" \
                && ok "OK closes the pop-up, the menu is still there" || bad "OK on the restart pop-up" "$(llog_since "$l0" | tail -5)"
            c0=$(gx 'wc -l < /navi/Documents/carplay/carplay.log'); key ccp_push; clog_wait "${c0:-0}" "setting: RIDE_OUT=1"; until_guest 5 "grep -q '^RIDE_OUT=1' /navi/Documents/carplay/config.txt"
            gx "tail -n +$((${c0:-0} + 1)) /navi/Documents/carplay/carplay.log" | grep -q "setting: RIDE_OUT=1" \
                && gx "grep -q '^RIDE_OUT=1' /navi/Documents/carplay/config.txt && echo Y" | grep -q Y \
                && ok "pushed again: RIDE_OUT=1, saved (back as it was)" || bad "second toggle" "$(gx 'tail -5 /navi/Documents/carplay/carplay.log; cat /navi/Documents/carplay/config.txt')"
            l0=$(llog_lines); sleep 1; key ccp_push; llog_wait "$l0" "popup 0 closed (picked)"    # its restart pop-up
            l0=$(llog_lines); key ccp_menu; llog_wait "$l0" "menu carplay: back (menu)"
            l0=$(llog_lines); key ccp_menu; llog_wait "$l0" "menu carplay: open"
            # launcher 1.12.0 + CarPlay 1.10.0: Directions volume (row 9) opens the adjuster: knob, then - and the bar by finger
            c0=$(gx 'wc -l < /navi/Documents/carplay/carplay.log'); jog 9; key ccp_push; llog_wait "$l0" "menu carplay: adjust navi-level"
            jog 2; clog_wait "${c0:-0}" "setting: NAVI_LEVEL=4"; shot E4_carplay_volume
            tap 235 380; clog_wait "${c0:-0}" "setting: NAVI_LEVEL=2"; tap 350 380; clog_wait "${c0:-0}" "setting: NAVI_LEVEL=-12"
            jog 3; clog_wait "${c0:-0}" "setting: NAVI_LEVEL=-6"; key ccp_push; llog_wait "$l0" "navi-level set to -6 (push)"
            llog_since "$l0" | grep -q "navi-level set to -6 (push)" && ok "Directions volume: knob, - and the bar set it" || bad "Directions volume" "$(llog_since "$l0" | tail -5; gx 'tail -8 /navi/Documents/carplay/carplay.log')"
            until_guest 5 "grep -q '^NAVI_LEVEL=-6' /navi/Documents/carplay/config.txt"
            gx "grep -q '^NAVI_LEVEL=-6' /navi/Documents/carplay/config.txt && echo Y" | grep -q Y && ok "the volume is saved" || bad "volume not saved" "$(gx 'cat /navi/Documents/carplay/config.txt')"
            jog 14; shot E4_carplay_menu_stop; key ccp_push; llog_wait "$l0" "menu carplay: close"
            llog_since "$l0" | grep -q "menu carplay: close" && ok "Stop CarPlay closes it" \
                || bad "Stop CarPlay" "$(llog_since "$l0" | tail -5)"
            pid_gone "$cpid" 15
            gx "kill -0 $cpid 2>/dev/null && echo Y" | grep -q Y && bad "CarPlay still running after Stop CarPlay" || ok "CarPlay closed"
        else
            bad "CarPlay did not open" "$OPEN_WHY"
        fi
        sleep 1
        l0=$(llog_lines)
        open_tile Durak || bad "Durak tile" "$OPEN_WHY"
        llog_since "$l0" | grep -q 'mount remount,rw /navi: ok' && ok "launcher remounted /navi rw (sudo mount as meego) before Durak" || bad "remount rw" "$(llog_since "$l0")"
        [ "$(navi_opts | cut -d, -f1)" = rw ] && ok "/navi rw while Durak runs" || bad "/navi options $(navi_opts)"
        dp=$(gx 'pidof durak'); [ -n "$dp" ] && ok "Durak running (pid $dp)" || bad "Durak not running" "$(llog_since "$l0")"
        gx "readlink /proc/$dp/cwd; tr '\\0' '\\n' < /proc/$dp/environ | grep -E '^(G80_DATA_DIR|HOME|TMPDIR)='" > "$EV/E4_durak_env.txt"
        grep -q '^/navi/g80apps/durak$' "$EV/E4_durak_env.txt" && grep -q '^G80_DATA_DIR=/navi/Documents/durak$' "$EV/E4_durak_env.txt" \
            && ok "Durak runs from /navi/g80apps/durak, data in /navi/Documents/durak" || bad "Durak env" "$(cat "$EV/E4_durak_env.txt")"
        shot E4_durak
        # BACK until Durak is gone, never one more: Durak 1.1.0 opens on its Park safety warning ("BACK exits";
        # the emulator is not in P), so one BACK may close it, and a spare BACK would leave Apps for the home screen
        for i in 1 2 3; do key ccp_back; gone durak 4 && break; done; until_guest 10 "grep -q ' /navi [^ ]* ro' /proc/mounts"
        gx 'pidof durak' | grep -q '[0-9]' && bad "Durak still running after BACK x3" || ok "Durak closed ($i BACK)"
        [ "$(navi_opts | cut -d, -f1)" = ro ] && ok "/navi read-only again after the last app closed" || bad "/navi options $(navi_opts)" "$(llog_since "$l0")"
        gx 'ls /navi/Documents/durak/' > "$EV/E4_documents.txt"
        grep -q 'game.txt\|save.txt' "$EV/E4_documents.txt" && ok "Durak saved to the card: $(tr '\n' ' ' < "$EV/E4_documents.txt")" || bad "no save on the card" "$(cat "$EV/E4_documents.txt")"
        gx 'ls /usr_data/g80/log/app-durak* /usr_data/g80/apps 2>/dev/null' | grep -q . && bad "app files on the DIS" || ok "nothing of Durak on the DIS"
        # pulled mid-game
        l0=$(llog_lines)
        open_tile Durak || bad "Durak tile" "$OPEN_WHY"
        gx 'pidof durak' | grep -q '[0-9]' || bad "Durak did not open again"
        "$emu" sd eject >/dev/null 2>&1; llog_wait "$l0" 'medium /navi is gone'; gone durak 5; until_guest 10 "! grep -q ' /navi ' /proc/mounts"
        gx 'cat /proc/mounts' > "$EV/E4_mounts_pulled.txt"
        # udev's umount is often too early (Durak still holds the card); the launcher then does it (1.9.3, docs/37 H2)
        grep -q ' /navi ' "$EV/E4_mounts_pulled.txt" && bad "a dead /navi stays mounted after the pull" "$(llog_since "$l0")" \
            || ok "no dead /navi left ($(llog_since "$l0" | grep -q 'umount /dev/.*: ok' && echo "the launcher unmounted it" || echo "udev unmounted it"))"
        gx 'pidof durak' | grep -q '[0-9]' && bad "Durak still running after the card was pulled" "$(llog_since "$l0")" || ok "card pulled: Durak gone"
        llog_since "$l0" | grep -q 'medium /navi is gone' && ok "launcher saw the card leave" || bad "launcher did not notice" "$(llog_since "$l0")"
        gx 'pidof g80launcher' | grep -q '[0-9]' && ok "launcher alive" || bad "launcher died"
        shot E4_pulled
        popup_ok; key_in ccp_push; sleep 1; shot E4_settings_nocard
        key_in ccp_back; sleep 1
        l0=$(llog_lines)
        "$emu" sd insert "$CARD" >/dev/null 2>&1; llog_wait "$l0" 'scan:.*durak' 20; sleep 1
        llog_since "$l0" | grep -q 'scan:.*durak' && ok "card back: Durak listed again" || bad "not listed after re-insert" "$(llog_since "$l0")"
        open_tile Durak || bad "Durak tile" "$OPEN_WHY"
        gx 'pidof durak' | grep -q '[0-9]' && ok "Durak opens again from the re-inserted card" || bad "Durak did not open" "$(llog_since "$l0")"
        gx 'ls /navi/Documents/durak/' | grep -q 'game.txt\|save.txt' && ok "its save is still on the card" || bad "save gone"
        shot E4_resumed
        for i in 1 2 3; do key ccp_back; gone durak 4 && break; done    # to the grid, not past it
        # launcher 1.10.0 (spec 30 section 5.4): App info and Wipe data, on CarPlay because it has a service
        gx '[ -e /navi/Documents/carplay/config.txt ] && echo Y' | grep -q Y || bad "CarPlay has no data to wipe"
        app_action carplay 1; sleep 1; shot E4_info; key_in ccp_back
        l0=$(llog_lines)
        app_action carplay 2 'wipe carplay: ok' && ok "Wipe data: CarPlay's data wiped (its service stopped first)" || bad "Wipe data" "$(llog_since "$l0" | tail -12)"
        until_guest 15 "grep -q ' /navi [^ ]* ro' /proc/mounts"
        gx '[ ! -e /navi/Documents/carplay/config.txt ] && [ -s /navi/g80apps/carplay/app.json ] && ls /navi/Documents/durak && echo Y' | grep -q '^Y' \
            && ok "only CarPlay's data went: the app and Durak's save are there" || bad "after the wipe" "$(gx 'ls -laR /navi/Documents | head -40')"
        gx 'ls -a /navi/Documents /navi/g80apps' | grep -q trash && bad "trash left on the card" || ok "no trash left"
        [ "$(navi_opts | cut -d, -f1)" = ro ] && ok "/navi read-only again after the wipe" || bad "/navi options $(navi_opts)" "$(llog_since "$l0" | tail -8)" ;;
    E5)
        # start from the grid: a resumed Durak game answers BACK with its menu (and BACK again resumes play),
        # so end whatever app is still open; the launcher reaps it and shows the grid
        for i in 1 2 3; do gone durak 0 && break; gx 'pkill -x durak' >/dev/null; gone durak 4; done
        l0=$(llog_lines); cp "$work/usb.img" "$work/usb_e5.img"    # its own copy: the app is uninstalled from it, E11 needs it
        "$emu" usb plug "$work/usb_e5.img" >/dev/null 2>&1; llog_wait "$l0" 'scan:.*durakusb' 25
        gx 'cat /proc/mounts' > "$EV/E5_mounts_usb.txt"
        um=$(gx "awk '\$2 ~ /^\\/rw_data\\/media\\// {print \$2, \$4}' /proc/mounts | tail -1")
        echo "       USB stick mounted: ${um:-?} (spec 70 section 3)"
        [ -n "$um" ] && ok "stick mounted under /rw_data/media" || { bad "stick not mounted" "$(cat "$EV/E5_mounts_usb.txt")"
            gx 'dmesg | tail -150; grep -a -E "automounter|usb|sd[b-z]" /log_data/log/messages | tail -60; cat /proc/interrupts; ls /sys/block' > "$EV/E5_usb_dead.txt"; }   # seen once, 2026-12-22, cause unknown
        llog_since "$l0" | grep -q 'scan:.*durakusb' && ok "launcher lists the stick's app" || bad "stick app not listed" "$(llog_since "$l0")"
        open_tile "Durak USB" || bad "Durak USB tile" "$OPEN_WHY"
        llog_since "$l0" | grep -q 'open durakusb from /rw_data/media/' && gx 'pidof durak' | grep -q '[0-9]' \
            && ok "the stick's own app (durakusb) runs from the stick" || bad "stick app did not start" "$(llog_since "$l0")"
        gx "ls -d ${um%% *}/Documents/durakusb 2>/dev/null" | grep -q durakusb && ok "its Documents/ is on the stick" || bad "no Documents on the stick"
        shot E5_usb_app
        for i in 1 2 3; do key ccp_back; gone durak 4 && break; done    # to the grid
        l0=$(llog_lines); um=${um%% *}
        app_action durakusb 3 'uninstall durakusb: ok' && ok "Uninstall removes the stick's app" || bad "Uninstall" "$(llog_since "$l0" | tail -12)"
        gx "[ ! -e $um/g80apps/durakusb ] && [ -d $um/Documents/durakusb ] && [ -s /navi/g80apps/durak/app.json ] && echo Y" | grep -q Y \
            && ok "its data stays on the stick, the card's Durak is untouched" || bad "after the uninstall" "$(gx "ls -la $um/g80apps $um/Documents")"
        [ -z "$(tile_index durakusb)" ] && ok "its tile is gone" || bad "durakusb still listed"
        shot E5_uninstalled
        l0=$(llog_lines); "$emu" usb unplug >/dev/null 2>&1; llog_wait "$l0" 'medium /rw_data/media/.* is gone' ;;
    E11)
        # pop_in: the armed card goes in; wait for the "update?" pop-up (41) on the launcher's screen, not in log.log.
        # UISM may take the card in but never read its version file (no "ParseUpgradeXml" in log.log), and so offer
        # nothing: then the card goes in once more. An offer UISM did make and that did not show is a failure at once.
        # Measured 2026-12-22: with a dead /navi mount under it UISM read 19 of 24 inserts, without one 12 of 12;
        # since system 1.9.3 the launcher removes that mount (E4 checks it).
        pop_in() {
            local t u0
            for t in 1 2; do
                "$emu" sd eject >/dev/null 2>&1; sleep 3; l0=$(llog_lines); s0=$(shell_lines); u0=$(log_lines)
                "$emu" sd insert "$work/armed.img" >/dev/null 2>&1
                llog_wait "$l0" 'popup [0-9]* shown' 40     # 26 (no maps) first; 41 follows 0.1 s later, if at all
                llog_wait "$l0" 'popup 41 shown' 8 && { llog_wait "$l0" 'scan:.*durak' 5; sleep 1; return 0; }
                gx "tail -n +$((u0 + 1)) /log_data/log/log.log | grep -a -c ParseUpgradeXml" | grep -q '^0' || return 1
                echo "       NOTE UISM did not look at the card (no ParseUpgradeXml): inserting it again"
                popup_ok
            done
            return 1
        }
        for i in 1 2 3; do gone durak 0 && break; gx 'pkill -x durak' >/dev/null; gone durak 4; done
        s0=$(shell_lines); key ccp_home; sleep 3; tile_tap; sleep 1
        shell_since "$s0" | grep -q 'FG response sent' || bad "Apps not in front" "$(shell_since "$s0")"
        pop_in && ok "card in with Apps in front: the car's \"update?\" pop-up shows over the grid" || bad "no pop-up over Apps" "$(shell_since "$s0" | tail -8)"
        shot E11_grid
        key ccp_back; llog_wait "$l0" 'popup 41 closed'
        shell_since "$s0" | grep -q 'popup closed by the car' && llog_since "$l0" | grep -q 'popup 41 closed (the car)' && ! shell_since "$s0" | grep -q 'popup 41: answer' \
            && ok "BACK: the car closes it" || bad "BACK on the pop-up" "$(shell_since "$s0" | tail -8)"
        pop_in && ok "offered again after BACK" || bad "not offered again (UISM: SAME POPUP)" "$(shell_since "$s0" | tail -8)"
        tap $POPUP_CANCEL_X $POPUP_CANCEL_Y; llog_wait "$l0" 'popup 41 closed'
        shell_since "$s0" | grep -q 'popup 41: answer 3' && llog_since "$l0" | grep -q 'popup 41 closed (picked)' && ok "Cancel answered (button 3)" || bad "Cancel" "$(shell_since "$s0" | tail -8)"
        l0=$(llog_lines); "$emu" usb plug "$work/usb.img" >/dev/null 2>&1; llog_wait "$l0" 'scan:.*durakusb' 25
        l0=$(llog_lines); "$emu" sd eject >/dev/null 2>&1; llog_wait "$l0" 'medium /navi is gone'; sleep 1
        open_tile "Durak USB" || bad "Durak USB tile" "$OPEN_WHY"
        dp=$OPEN_PID
        pop_in && ok "the pop-up shows over a game" || bad "no pop-up over the game" "$(shell_since "$s0" | tail -8)"
        shot E11_game
        [ -n "$dp" ] && gx "cut -d' ' -f3 /proc/$dp/stat" | grep -q T && ok "the game is stopped behind it" || bad "game not stopped" "$(gx "cat /proc/$dp/stat")"
        jog 1 && key ccp_push; slog_wait "$s0" 'popup 41: answer'; until_guest 5 "cut -d' ' -f3 /proc/$dp/stat | grep -q '[SRD]'"; shot E11_game_back
        shell_since "$s0" | grep -q 'popup 41: answer 3' && ok "Cancel with the jog" || bad "jog Cancel" "$(shell_since "$s0" | tail -8)"
        gx "cut -d' ' -f3 /proc/$dp/stat" | grep -q '[SRD]' && [ "$(gx 'pidof durak')" = "$dp" ] && ok "the same game goes on" || bad "game not back" "$(llog_since "$l0" | tail -8)"
        # an install card, not a restore card: only that one has a start screen to cancel on (a restore card runs at once)
        pop_in && tap $POPUP_OK_X $POPUP_OK_Y || bad "no pop-up for OK" "$(shell_since "$s0" | tail -8)"
        T0=$(now); start_tap 1 && ok "OK: the car runs the card (its start screen is up; tapped Cancel)" || bad "OK did not run the card" "$(shell_since "$s0" | tail -8)"
        launch_wait
        armed_in_slot && gx 'pidof g80launcher' | grep -q '[0-9]' && ok "canceled there: card still armed, launcher alive" || bad "after the cancel" "$(card_state)"
        "$emu" usb unplug >/dev/null 2>&1; sleep 3; gx 'pkill -x durak' >/dev/null
        "$emu" sd eject >/dev/null 2>&1; sleep 3; l0=$(llog_lines); "$emu" sd insert "$CARD" >/dev/null 2>&1; llog_wait "$l0" 'scan:.*durak' 20 ;;
    E12)
        Q=/app/share/AppSettings/qml/DHAVN_AppSettings_Sound_Surround.qml; CD=/home/meego/.local/share/data/QML/OfflineStorage/Databases/949b41ea9f3e470936a9b1c0051cf2b0.sqlite
        [ "$(gx "sha256sum $Q | cut -c1-64")" = "$(shasum -a 256 "$repo/core/settings/SurroundPane.qml" | cut -c1-64)" ] && ok "the Surround Sound screen is ours" || bad "the Surround Sound screen is not ours"
        kept() { gx "echo \"select v from c;\" | sqlite3 $CD 2>/dev/null"; }
        turn() { jog_send "$1"; until_guest 6 "echo 'select v from c;' | sqlite3 $CD | grep -qx $2" && ok "the wheel: $2 is kept" || bad "the wheel: $2 expected" "$(kept)"; }     # <steps> <entry>
        micom_sent() { until_guest 5 "grep -a 'MW to Micom(6) : 01 14 00 02 07' /log_data/log/log.log | tail -1 | grep -q '07 $1'"; }
        foc() { gx "grep -a -c 'quantumLogic onFocus_visibleChanged focus_visible = true' /log_data/log/log.log"; }
        sound_menu() {   # HOME, Settings > Sound > Premium Sound > Surround Sound, whose push also moves to our side; a lost key: from the start again
            local n f; for n in 1 2 3; do
                f=$(foc); key ccp_home; sleep 2; key ccp_settings; sleep 4; key ccp_push; sleep 3; key ccp_right; sleep 1.5; key ccp_push
                until_guest 6 "[ \$(grep -a -c 'quantumLogic onFocus_visibleChanged focus_visible = true' /log_data/log/log.log) -gt ${f:-0} ]" && { sleep 1; return 0; }
                echo "       NOTE the Surround Sound screen did not open ($n)"
            done; bad "the Surround Sound screen does not open"; }
        "$emu" push "$here/sound_e2e_guest.py" /tmp/sound_e2e.py >/dev/null
        key ccp_home; close_car_popup; sound_menu; shot E12_open
        # wherever the screen starts: to All Speakers
        for i in 1 2 3 4 5; do [ "$(kept)" = all ] && break; jog_send 1; sleep 1.5; done
        [ "$(kept)" = all ] && ok "the wheel changes the entry and it is kept" || bad "All Speakers not reached" "$(kept)"
        gx "python /tmp/sound_e2e.py feed 90 </dev/null >/dev/null 2>&1 & sleep 4"
        turn 1 front; sleep 4; shot E12_front; turn 1 dry; sleep 3; turn 1 house; sleep 3
        jog_send 1; micom_sent 01 && ok "Car Surround: the car's switch goes on" || bad "MICOM did not get 0x0114 07 01"; sleep 3; shot E12_car
        turn -1 house; micom_sent 00 && ok "back to ours: the car's switch goes off" || bad "MICOM did not get 0x0114 07 00"; sleep 4
        gx "touch /log_data/g80sound_e2e/stop"; until_guest 10 "test -s /log_data/g80sound_e2e/end"
        r=$(gx "python /tmp/sound_e2e.py report"); case "$r" in "stereo five stereo five rc 0"*) ok "g80-sound followed while it played: $r" ;; *) bad "g80-sound: $r" "$(gx "grep g80-sound /log_data/g80sound_e2e/err")" ;; esac
        gone g80-sound && ok "nothing of it is left" || bad "g80-sound still runs"
        key ccp_home; sleep 2; gx 'kill $(pidof AppSettings)'; sleep 1; until_guest 20 "pidof AppSettings"; sleep 8     # a new Settings app reads what was kept
        sound_menu; shot E12_again
        [ "$(kept)" = house ] && micom_sent 00 && ok "opened again: the entry is still house, the switch still off" || bad "opening the screen changed something" "$(kept)"
        key ccp_push; micom_sent 01 && ok "a push: Car Surround" || bad "a push did not switch to the car's"; sleep 1; shot E12_push_car
        key ccp_push; micom_sent 00 && [ "$(kept)" = house ] && ok "a push: back to house" || bad "a push did not switch back" "$(kept)"; sleep 1; shot E12_push_ours
        gx "rm -rf /log_data/g80sound_e2e"; key ccp_home; sleep 1 ;;
    E6)
        reboot_checks E6 ;;
    E7)
        gx 'rm -f /usr_data/g80/disabled.auto'
        for k in 1 2 3; do
            p=""
            until_guest 45 'pidof g80launcher'; p=$(gx 'pidof g80launcher')
            [ -n "$p" ] && gx "kill -9 $p" >/dev/null && echo "       killed launcher $p ($k)"
        done
        until_guest 10 '[ -s /usr_data/g80/disabled.auto ]'
        gx '[ -f /usr_data/g80/disabled.auto ] && cat /usr_data/g80/disabled.auto' | grep -q '[0-9]' && ok "3 deaths -> disabled.auto written" || bad "no disabled.auto" "$(gx 'tail -20 /usr_data/g80/log/shell.log')"
        sleep 35    # the restart back-off is 1, 5, 30 s: a 4th start would have come by now
        gx 'pidof g80launcher' | grep -q '[0-9]' && bad "a 4th launcher was started" || ok "no 4th launcher start"
        s0=$(shell_lines); key ccp_home; sleep 3; tile_tap
        shell_since "$s0" | grep -q 'FG response sent' && ok "shell still answers FG" || bad "no FG response" "$(shell_since "$s0")"
        shot E7_unavailable
        key ccp_back; sleep 2
        defer after_boot_E7 ;;
    E8)
        insert "$work/stock.img" || bad "insert the card armed for stock"
        launch G80CP_NOGUIDE=1; pull_report E8
        [ "$(code)" = apps_off ] && ok "stock: apps_off" || bad "stock result '$(code)'" "$(gx "tail -20 $R/REPORT.txt")"
        gx '[ -f /usr_data/g80/disabled.once ] && echo Y' | grep -q Y && ok "disabled.once written" || bad "no disabled.once"
        oem_at_root && gx '[ -f /navi/g80cp_off ] && echo Y' | grep -q Y && ok "card disarmed, g80cp_off stays" || bad "card after stock" "$(card_state)"
        boot "$work/stock.img" || bad "reboot with the stock card"
        app25_exe | grep -q '/app/g80cp/backup/_app_bin_AppXMData' && ok "factory app runs from the backup path" || bad "app 25 exe" "$(app25_exe)"
        boot_log | grep -q 'Register XMDATA' && ok "Register XMDATA (factory binary)" || bad "no Register XMDATA" "$(boot_log)"
        gx '[ -e /usr_data/g80/disabled.once ] && echo Y' | grep -q Y && bad "disabled.once still there after the boot" || ok "disabled.once consumed by the boot"
        shot E8_factory_home
        defer after_boot_E8 ;;
    E9)
        insert "$work/restore.img" || bad "insert the card armed for restore"
        n0=$(gx 'wc -l < /log_data/log/log.log' | tr -d ' ')
        launch G80CP_NOGUIDE=1; pull_report E9
        [ "$(code)" = restored ] && ok "restore: RESTORED (live swap)" || bad "restore result '$(code)'" "$(gx "tail -40 $R/REPORT.txt")"
        factory_same && ok "factory hashes back" || bad "targets not factory" "$(gx "sha256sum $TARGETS")"
        oem_at_root && ok "restore card disarmed: the OEM card's own files at its root" || bad "card after restore" "$(card_state)"
        gx "tail -n +$((n0 + 1)) /log_data/log/log.log | grep -a -c 'Register XMDATA'" | grep -q '^[1-9]' && ok "factory app registered after the swap" || bad "no Register XMDATA after restore"
        gx 'pidof g80launcher' | grep -q '[0-9]' && bad "launcher still running after restore" || ok "launcher gone"
        boot || bad "reboot"
        boot_log | grep -q 'Register XMDATA' && ok "after reboot: Register XMDATA" || bad "no Register XMDATA" "$(boot_log)"
        app25_exe | grep -q '/app/bin/AppXMData$' && ok "factory /app/bin/AppXMData running" || bad "app 25" "$(app25_exe)"
        shot E9_factory ;;
    E10)
        factory_same || bad "E10 needs a factory unit (run E9 first)"
        n7=$(gx 'wc -l < /log_data/log/log.log' | tr -dc 0-9)
        insert "$work/e10a.img" || bad "insert e10a"
        launch G80CP_NOGUIDE=1; pull_report E10a
        [ "$(code)" = nochange ] && ok "damaged payload refused: NO CHANGE" || bad "E10a result '$(code)'"
        armed_in_slot && ok "refused card stays armed" || bad "card state" "$(card_state)"
        insert "$work/e10b.img" || bad "insert e10b"
        launch G80CP_NOGUIDE=1; pull_report E10b
        [ "$(code)" = selftest_failed ] && ok "broken shell refused by its self-test" || bad "E10b result '$(code)'" "$(gx "tail -30 $R/REPORT.txt")"
        armed_in_slot && ok "refused card stays armed" || bad "card state" "$(card_state)"
        factory_same && ok "factory files kept" || bad "targets changed"
        gx 'ls /app/bin/AppXMData.g80new 2>/dev/null; pgrep -f AppXMData.g80new' | grep -q . && bad "self-test leftovers" || ok "no temp file or self-test process left"
        gx "tail -n +$((${n7:-0} + 1)) /log_data/log/log.log | grep -a -c 'Launch XMDATA'" | grep -q '^[1-9]' && bad "app 25 was touched" || ok "app 25 not touched" ;;
    esac
    uism_check "$S"
    perf_end "$S"
done

if [ -n "$PENDING" ]; then echo "== reboot for the pending checks ($PENDING)"; perf_begin; reboot_checks; perf_end reboot; fi

# the Mac's view of the main card image after everything (what the owner would bring back)
"$emu" sd eject >/dev/null 2>&1 || true
case " $SCEN " in *" E3 "*)
    [ "$(img_sha "$CARD")" = "$OEMSHA" ] && ok "Mac reads the main card image: OEM package files at its root, byte for byte" || bad "card image root on the Mac" "$(img_sha "$CARD")" ;;
esac
if [ "$KEEP" = 1 ]; then    # what comes after us (g80-app-carplay service_emulator_e2e.sh) wants the card in the slot
    kept=$repo/build/e2e/kept_card.img
    mv -f "$CARD" "$kept" && sleep 3 && "$emu" sd insert "$kept" >/dev/null 2>&1 && until_guest 20 "grep -q ' /navi ' /proc/mounts" \
        && echo "  kept card in the slot: $kept" || echo "  the kept card did not go in: $kept"
fi

echo
echo "performance ($PERF):"; sed 's/^/  /' "$PERF"
[ $HANGS = 0 ] || echo "UISM hangs: $HANGS (OEM deadlock, the MICOM watchdog reset the unit; evidence *_uism_hang.txt)"
echo "boots: $BOOTS ($FLAKES emulator boot flakes caught and rebooted); total $(( $(now) - RUN_T0 )) s" | tee -a "$PERF"
echo "apps emulator_e2e $([ $FAIL = 0 ] && echo PASS || echo FAIL) ($PASS passed, $FAIL failed, $HANGS UISM hangs); evidence in $EV"
[ $FAIL = 0 ]
