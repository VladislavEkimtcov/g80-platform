#!/usr/bin/env bash
# test.sh — g80launcher host tests (spec 30 §8): headless launcher + real child processes (testapps/tapp.c,
# raw g80app/1 so it can misbehave; plus the SDK demo app when it is built). Exit 0 = all pass.
#   apps/launcher/test.sh            build (host + target) and run every case
#   apps/launcher/test.sh <case>     run cases whose name contains <case> (host build only)
#   G80_NO_BUILD=1                   use the host build as it is (several filtered runs at the same time)
set -uo pipefail
L="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$L/../.." && pwd)"
B="$REPO/build/host/launcher"
FW="${G80_FW_DIR:-$HOME/Downloads/NaU/2017_G80_9_2_in_touch_USA_unpacked}"
export G80_FONT_DIR="$FW/rootfs/usr/share/fonts"
export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0"
FILTER="${1:-}"

[ -n "${G80_NO_BUILD:-}" ] || "$L/build.sh" host >/dev/null || { echo "FAIL: host build"; exit 1; }
if [ -z "$FILTER" ]; then "$L/build.sh" target >/dev/null || { echo "FAIL: target build / symcheck"; exit 1; }; fi

W="$(mktemp -d "${TMPDIR:-/tmp}/g80launcher-test.XXXXXX")"
[ -n "${KEEP:-}" ] && echo "keeping $W" || trap 'rm -rf "$W"' EXIT
pass=0; fail=0; failed=()

# Media (spec 70): each test root has the "SD card" at $ROOT/sd and USB sticks at $ROOT/usb1, $ROOT/usb2
# (G80_MEDIA_ROOTS), a fake /proc/mounts at $ROOT/mounts (default: the SD card mounted ro, as /navi is) and
# a fake mount command ($W/mount.sh) that flips ro/rw in that file and logs to $ROOT/mount.log.
# Knobs: $ROOT/<medium>.fail_rw / .fail_ro make that remount fail (exit 32, like EBUSY).

# mkapp <root> <id> <name> <order> [extra json members] [medium]  — a tapp-based app folder
mkapp() {
    local root="$1" id="$2" name="$3" order="$4" extra="${5:-}" med="${6:-sd}"
    mkdir -p "$root/$med/g80apps/$id/bin"
    cp "$B/tapp" "$root/$med/g80apps/$id/bin/tapp"
    printf '{"id":"%s","name":"%s","version":1,"exec":"bin/tapp","protocol":"g80app/1","order":%s%s}\n' \
        "$id" "$name" "$order" "$extra" > "$root/$med/g80apps/$id/app.json"
}
# mnt <root> <medium> <opts>: add (or replace) the medium's line in the fake mounts
mnt() {
    local f="$1/mounts"
    touch "$f"
    grep -v " $1/$2 " "$f" > "$f.tmp" || true
    echo "/dev/fake_$2 $1/$2 vfat $3 0 0" >> "$f.tmp"
    mv "$f.tmp" "$f"
}
# unmnt <root> <medium>: the medium leaves the mounts (card pulled)
unmnt() { grep -v " $1/$2 " "$1/mounts" > "$1/mounts.tmp" || true; mv "$1/mounts.tmp" "$1/mounts"; }

# run_case <name> <expected exit> <script>   (uses $ROOT prepared by the caller; output in $W/<name>)
run_case() {
    local name="$1" want="$2" script="$3" out="$W/$1" rc
    if [ -n "$FILTER" ] && [[ "$name" != *"$FILTER"* ]]; then return; fi
    rm -rf "$out"; mkdir -p "$out"
    printf '%s\n' "$script" > "$out.script"
    [ -f "$ROOT/mounts" ] || mnt "$ROOT" sd ro,relatime,fmask=0000
    ( cd "$out" && G80_ROOT="$ROOT" G80_LOG_DIR="$ROOT/log" G80_HEADLESS="$out" G80_SCRIPT="$out.script" \
        G80_MOUNTS="$ROOT/mounts" G80_MEDIA_ROOTS="$ROOT/sd:$ROOT/usb1:$ROOT/usb2" G80_MOUNT_CMD="$W/mount.sh" \
        G80_SYS_BLOCK="$ROOT/sysblock" \
        G80_MEMINFO="${MEMINFO:-$W/mem_ok}" perl -e 'alarm 120; exec @ARGV' "$B/g80launcher" ) > "$out.stderr" 2>&1
    rc=$?
    if [ "$rc" = "$want" ]; then
        pass=$((pass + 1)); echo "ok   $name"
    else
        fail=$((fail + 1)); failed+=("$name"); echo "FAIL $name (exit $rc, want $want)"
        sed 's/^/     | /' "$out.stderr" | tail -5
        tail -15 "$out/trace.txt" 2>/dev/null | sed 's/^/     trace| /'
    fi
}

# check_ok <name> <description> <command...>   extra assertions after a case
check_ok() {
    local name="$1" what="$2"; shift 2
    if [ -n "$FILTER" ] && [[ "$name" != *"$FILTER"* ]]; then return; fi
    if "$@"; then pass=$((pass + 1)); echo "ok   $name: $what"
    else fail=$((fail + 1)); failed+=("$name: $what"); echo "FAIL $name: $what"; fi
}
png_ok() { [ -s "$1" ] && [ "$(wc -c < "$1")" -gt 4000 ]; }          # exists and is not a blank frame
differ() { png_ok "$1" && png_ok "$2" && ! cmp -s "$1" "$2"; }
same() { cmp -s "$1" "$2"; }

cat > "$W/mount.sh" <<'EOS'
#!/bin/sh
# fake "mount -n -o remount,rw|ro <mp>": flips the option in <root>/mounts (root = the mp's parent)
# fake "umount -n -l <device>": drops the device's line, but refuses when another mount lies over it (util-linux 2.20.1)
if [ "$1" = umount ]; then
    root=$(dirname "$G80_MOUNTS")
    echo "umount $2" >> "$root/mount.log"
    [ -f "$root/sd.fail_umount" ] && exit 1
    mp=$(awk -v d="$2" '$1 == d { m = $2 } END { print m }' "$G80_MOUNTS"); [ -n "$mp" ] || exit 1
    [ "$(awk -v m="$mp" '$2 == m { d = $1 } END { print d }' "$G80_MOUNTS")" = "$2" ] || exit 32
    grep -v "^$2 " "$G80_MOUNTS" > "$root/mounts.tmp.$$"; mv "$root/mounts.tmp.$$" "$G80_MOUNTS"; exit 0
fi
mode=$1 mp=$2 root=$(dirname "$2") name=$(basename "$2")
echo "$mode $name" >> "$root/mount.log"
want=${mode#remount,}
[ -f "$root/$name.fail_$want" ] && exit 32
[ -f "$root/$name.slow_$want" ] && sleep 0.7
grep -q " $mp " "$root/mounts" || exit 32
awk -v mp="$mp" -v w="$want" '$2 == mp { sub(/^(ro|rw)/, w, $4) } { print }' "$root/mounts" > "$root/mounts.tmp.$$" &&
    mv "$root/mounts.tmp.$$" "$root/mounts"
EOS
chmod 755 "$W/mount.sh"

printf 'MemTotal: 1000000 kB\nMemFree: 40000 kB\nBuffers: 10240 kB\nCached: 20480 kB\n' > "$W/mem_ok"     # 69 MB
printf 'MemTotal: 1000000 kB\nMemFree: 8000 kB\nBuffers: 1024 kB\nCached: 2048 kB\n' > "$W/mem_low"       # 10 MB

# A beat check: the test app rewrites <dir>/beat every 20 ms of real time unless it is stopped
# (run by the launcher's "check" command, which inherits G80_HEADLESS).
cat > "$W/beat.sh" <<'EOS'
f="$G80_HEADLESS/app-aa/beat"; a=$(cat "$f"); sleep 0.3; b=$(cat "$f")
if [ "$1" = still ]; then [ "$a" = "$b" ]; else [ "$a" != "$b" ]; fi
EOS
BEAT_STILL="sh $W/beat.sh still"
BEAT_MOVING="sh $W/beat.sh moving"

# ------------------------------------------------------------------ grid: 0, 3, 9 apps
ROOT="$W/r0"; mkdir -p "$ROOT"
run_case grid0 0 "expect-sent ready
expect-state apps=0
expect-state focus=settings
shot grid
key jog press 5
expect-state focus=settings
key back press
expect-sent back"

ROOT="$W/r3"; mkapp "$ROOT" aa Alpha 10; mkapp "$ROOT" bb Bravo 20; mkapp "$ROOT" cc Charlie 5
run_case grid3 0 "expect-state apps=3
expect-state order=aa,bb,cc
expect-state customorder=0
expect-state focus=aa
shot grid
key jog press 1
expect-state focus=bb
key jog press 2
expect-state focus=settings
key jog press -10
expect-state focus=aa
key down press
expect-state focus=aa
key right press
expect-state page=0
shot grid_focus0"
check_ok grid0 "png exists, not blank" png_ok "$W/grid0/grid.png"
check_ok grid3 "3-app grid differs from 0-app grid" differ "$W/grid0/grid.png" "$W/grid3/grid.png"
check_ok grid3 "same state draws the same picture" same "$W/grid3/grid.png" "$W/grid3/grid_focus0.png"

ROOT="$W/r9"; for i in 1 2 3 4 5 6 7 8 9; do mkapp "$ROOT" "a$i" "App $i" "$i"; done
run_case grid9 0 "expect-state apps=9
expect-state focus=a1
shot p1
key jog press 3
expect-state focus=a4
key down press
expect-state focus=a8
key up press
expect-state focus=a4
key right press
expect-state page=1
expect-state focus=settings
shot p2
key left press
expect-state focus=a2
key jog press 6
expect-state focus=a8
expect-state page=0
key jog press 1
expect-state page=1
expect-state focus=a9
key jog press 100
expect-state focus=settings
key jog press -100
expect-state focus=a1
key ur press
expect-state focus=a1
key jog release 1
expect-state focus=a1"
check_ok grid9 "page 2 differs from page 1" differ "$W/grid9/p1.png" "$W/grid9/p2.png"

# ------------------------------------------------------------------ open, BACK, touch, title, lang
ROOT="$W/ropen"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_TITLE":"Round 3"}'
run_case open 0 "key push press
expect-trace spawn aa
expect-trace A> aa hello g80app/1 en 1280 627
expect-state screen=app
await ready
expect-trace A< aa ready
expect-trace map aa
expect-state mapped=1
shot app
lang ru
expect-trace A> aa lang ru
key jog press 2
expect-trace A> aa key jog press 2
key back press
await trace A< aa back-handled
wait 300
expect-state open=aa
tap 50 40
expect-trace A> aa key back press
wait 300
expect-state open=aa
tap 640 400
expect-trace ptr->app 640 400"
check_ok open "app screen differs from the grid" differ "$W/grid3/grid.png" "$W/open/app.png"
ROOT="$W/rnoready"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"noready"}'
run_case starting 0 "key push press
expect-state ready=0
expect-state mapped=0
shot starting
wait 2990
expect-not map aa
wait 20
expect-trace map aa
expect-state ready=0
shot mapped_not_ready
wait 2100
shot overlay_gone
key back press
await app back-handled
expect-state open=aa"
check_ok starting "starting overlay drawn" differ "$W/starting/starting.png" "$W/starting/overlay_gone.png"

ROOT="$W/ropen"
run_case title_tile 0 "key push press
await ready
await app title
expect-state open=aa
mark
shell bg
shell fg
expect-trace A> aa fg
shot with_title"

ROOT="$W/rtc"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_TITLE":"Round 3","TAPP_MODE":"unhandled"}'
run_case title_cleared_on_close 0 "key push press
await ready
await app title
expect-state title:aa=Round 3
key back press
await trace close aa back-unhandled
expect-state title:aa="

ROOT="$W/runh"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled"}'
run_case back_unhandled 0 "key push press
await ready
key back press
await trace A< aa back-unhandled
expect-trace close aa back-unhandled
expect-trace A> aa quit
expect-state screen=grid
expect-state open=none
await exit
expect-trace reap aa exit=0
expect-not signal aa TERM
shot after"
run_case back_button_touch 0 "tap 160 230
expect-trace spawn aa
await ready
down 50 40
up 50 40
expect-trace A> aa key back press
await trace close aa back-unhandled
await exit
expect-state screen=grid"

ROOT="$W/rnob"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"noback"}'
run_case back_noanswer 0 "key push press
await ready
key back press
wait 140
expect-state open=aa
wait 20
expect-trace back-timeout aa
expect-state open=none
expect-state screen=grid
await exit"

ROOT="$W/rnone"; mkdir -p "$ROOT/sd/g80apps/pp/bin"; cp "$B/tapp" "$ROOT/sd/g80apps/pp/bin/tapp"
printf '{"id":"pp","name":"Plain","exec":"bin/tapp","protocol":"none"}\n' > "$ROOT/sd/g80apps/pp/app.json"
run_case protocol_none 0 "key push press
expect-trace spawn pp
expect-not A> pp hello
wait 3000
expect-trace map pp
key back press
expect-trace close pp back (protocol none)
wait 2000
expect-trace signal pp TERM
await exit"

# ------------------------------------------------------------------ crash, ignore quit, hang
ROOT="$W/rcrash"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"crashmenu"}'
run_case crash 0 "key push press
await ready
key menu press
key menu release
await exit
expect-trace reap aa signal=6
expect-state screen=grid
expect-state toast=Alpha stopped
shot crash_toast"

ROOT="$W/rign"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled,ignorequit"}'
run_case ignore_quit 0 "key push press
await ready
key back press
await trace A> aa quit
expect-state screen=grid
wait 1990
expect-not signal aa TERM
wait 20
expect-trace signal aa TERM
wait 1960
expect-not signal aa KILL
wait 40
expect-trace signal aa KILL
await exit
expect-trace reap aa signal=9"

ROOT="$W/rping"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"noping"}'
run_case app_hang 0 "key push press
await ready
wait 10000
expect-trace A> aa ping 1
wait 20000
expect-state open=aa
wait 10000
expect-trace signal aa KILL
expect-state toast=Alpha is not responding
await exit
expect-trace reap aa signal=9"
ROOT="$W/ropen"
run_case app_ping_ok 0 "key push press
await ready
wait 10000
await app pong 1
wait 30000
expect-state open=aa
expect-trace A< aa pong 3"

# ------------------------------------------------------------------ bg / fg (SIGSTOP / SIGCONT)
ROOT="$W/ropen"
run_case bg_fg 0 "key push press
await ready
check $BEAT_MOVING
shell bg
expect-trace A> aa bg
wait 90
expect-state stopped=0
wait 20
expect-trace signal aa STOP
expect-state stopped=1
check $BEAT_STILL
wait 60000
expect-not A> aa ping
shell fg
expect-trace signal aa CONT
expect-trace A> aa fg
expect-sent drawn
check $BEAT_MOVING
wait 10000
await app pong
expect-state stopped=0
key back press
await app back-handled"

ROOT="$W/rres"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"wantfg"}'
run_case resident_wantfg 0 "key push press
await ready
shell bg
await app want-fg
expect-sent want-fg
wait 500
expect-not signal aa STOP
check $BEAT_MOVING
shell fg
expect-not signal aa CONT
expect-trace A> aa fg"

# ------------------------------------------------------------------ memory guard
ROOT="$W/rmem"; mkapp "$ROOT" aa Alpha 1 ',"min_free_mb":20'
MEMINFO="$W/mem_low" run_case memory_low 0 "key push press
expect-trace refuse aa mem 10 < 20
expect-not spawn
expect-state screen=grid
expect-state toast=Not enough memory for Alpha
shot mem_toast
wait 3100
expect-state toast="
# (the second open reads $G80_MEMINFO again; mem_low stays low, so it uses a switchable file)
printf 'MemFree: 8000 kB\nBuffers: 1024 kB\nCached: 2048 kB\n' > "$W/mem_switch"
MEMINFO="$W/mem_switch" run_case memory_switch 0 "key push press
expect-trace refuse aa mem 10 < 20
check cp $W/mem_ok $W/mem_switch
key push press
expect-trace spawn aa
await ready"
MEMINFO="$W/mem_ok" run_case memory_ok 0 "key push press
expect-not refuse
await ready"

# ------------------------------------------------------------------ invalid manifests
ROOT="$W/rbad"; A="$ROOT/sd/g80apps"
mkapp "$ROOT" good Good 1
mkapp "$ROOT" idmis Idmis 1; sed -i '' 's/"id":"idmis"/"id":"other"/' "$A/idmis/app.json"
mkdir -p "$A/Bad.Name"; echo '{}' > "$A/Bad.Name/app.json"
mkdir -p "$A/nojson"
mkapp "$ROOT" badjson X 1; echo '{"id":"badjson",' > "$A/badjson/app.json"
mkapp "$ROOT" noname X 1; sed -i '' 's/"name":"X",//' "$A/noname/app.json"
mkapp "$ROOT" longname "$(printf 'N%.0s' $(seq 1 41))" 1
mkapp "$ROOT" absexec X 1; sed -i '' 's#"bin/tapp"#"/bin/sh"#' "$A/absexec/app.json"
mkapp "$ROOT" dotdot X 1; sed -i '' 's#"bin/tapp"#"../good/bin/tapp"#' "$A/dotdot/app.json"
mkapp "$ROOT" noexec X 1; chmod -x "$A/noexec/bin/tapp"
mkapp "$ROOT" missing X 1; rm "$A/missing/bin/tapp"
mkapp "$ROOT" badproto X 1; sed -i '' 's#"g80app/1"#"g80app/2"#' "$A/badproto/app.json"
mkapp "$ROOT" manyargs X 1 ",\"args\":[$(printf '"a",%.0s' $(seq 1 16))\"a\"]"
mkapp "$ROOT" badenv X 1 ',"env":{"G80_WID":"1"}'
mkapp "$ROOT" ldenv X 1 ',"env":{"LD_PRELOAD":"x"}'
mkapp "$ROOT" lowenv X 1 ',"env":{"lower":"x"}'
mkapp "$ROOT" badres X 1 ',"resident":"yes"'
mkapp "$ROOT" badfull X 1 ',"fullscreen":1'
mkapp "$ROOT" badclose X 1 ',"close_label":""'
mkapp "$ROOT" badicon X 1 ',"icon":"../x.png"'
mkapp "$ROOT" clamp Clamp 2 ',"min_free_mb":9999'
mkapp "$ROOT" bigfile X 1; head -c 70000 /dev/zero | tr '\0' ' ' >> "$A/bigfile/app.json"
run_case manifests 0 "expect-state apps=2
expect-trace problem Bad.Name: folder name is not a valid id
expect-trace problem absexec: exec must be a relative path
expect-trace problem badclose: close_label must be 1-30 characters
expect-trace problem badenv: env name G80_WID is not allowed
expect-trace problem badfull: fullscreen must be true or false
expect-trace problem badicon: icon must be a relative path
expect-trace problem badjson: app.json is not valid JSON
expect-trace problem badproto: protocol must be g80app/1 or none
expect-trace problem badres: resident must be true or false
expect-trace problem bigfile: app.json is larger than 64 KB
expect-trace problem dotdot: exec must be a relative path without '..'
expect-trace problem idmis: id does not match the folder
expect-trace problem ldenv: env name LD_PRELOAD is not allowed
expect-trace problem longname: name must be 1-40 characters
expect-trace problem lowenv: env name lower is not allowed
expect-trace problem manyargs: more than 16 args
expect-trace problem missing: exec bin/tapp not found
expect-trace problem noexec: exec bin/tapp is not executable
expect-trace problem nojson: no app.json
expect-trace problem noname: name missing
expect-state problems=20
expect-state focus=clamp
key jog press 2
key push press
expect-state screen=settings
shot settings
key jog press 3
shot settings_problem
key jog press 100
shot settings_scrolled
key back press
expect-state screen=grid
key jog press -2
expect-state focus=clamp
key push press
expect-trace refuse clamp mem 69 < 400"
check_ok manifests "settings screen differs from grid" differ "$W/manifests/settings.png" "$W/manifests/settings_scrolled.png"

# ------------------------------------------------------------------ settings: turn off flow
ROOT="$W/roff"; mkapp "$ROOT" aa Alpha 1
run_case turn_off 0 "key jog press 1
key push press
expect-state screen=settings
key jog press 100
key push press
expect-state confirm=1
shot confirm
key push press
expect-state confirm=0
expect-state screen=settings
check test ! -e $ROOT/disabled
key push press
key back press
expect-state confirm=0
key push press
key jog press -1
key push press
expect-trace write disabled
expect-sent off
expect-state screen=off
shot off
check test -s $ROOT/disabled
key jog press 1
expect-state screen=off
shell quit"
check_ok turn_off "confirm dialog differs from off screen" differ "$W/turn_off/confirm.png" "$W/turn_off/off.png"
ROOT="$W/roff2"; mkapp "$ROOT" aa Alpha 1
run_case turn_off_touch 0 "tap 470 230
expect-state screen=settings
tap 640 151
expect-state confirm=0
tap 640 351
expect-state confirm=1
tap 800 548
expect-state confirm=0
tap 640 351
tap 460 548
expect-sent off
check test -s $ROOT/disabled"

# ------------------------------------------------------------------ shell protocol
ROOT="$W/r3"
run_case shell_proto 0 "expect-sent ready
shell ping 7
expect-sent pong 7
shell hello g80shell/1 wid=0 lang=ru fg=1
shell ping x
expect-sent pong 7
shell key nonsense press
shell key jog press 99999
shell this is not a line
shell ev 1401 1 0 00ff
shell wid 0
expect-sent pong 7
shell key jog press 1
expect-state focus=bb
shell bg
expect-state fg=0
shell fg
expect-sent drawn
shell ping 4294967295
expect-sent pong 4294967295"

ROOT="$W/ropen"
run_case shell_quit 0 "key push press
await ready
wait 1000
shell quit
expect-trace A> aa quit
wait 1700
check false"
check_ok shell_quit "exit 0 within 2 s of quit" \
    awk '/# shell quit/ {q=$1} /^[0-9]+ exit 0/ {e=$1} END {exit !(q != "" && e != "" && e - q <= 2000)}' "$W/shell_quit/trace.txt"
ROOT="$W/rign"
run_case shell_quit_stubborn 0 "key push press
await ready
shell quit
wait 1900
check false"
check_ok shell_quit_stubborn "exit within 2 s although the app ignores quit" \
    awk '/# shell quit/ {q=$1} /^[0-9]+ exit 0/ {e=$1} END {exit !(q != "" && e != "" && e - q <= 2000)}' "$W/shell_quit_stubborn/trace.txt"

# ------------------------------------------------------------------ media (spec 70): roots, rw, card pulled
cat > "$W/mnt.sh" <<'EOS'
#!/bin/sh
# mnt.sh <root> <medium> <opts> | mnt.sh -u <root> <medium>: change the fake mounts from a launcher "check"
if [ "$1" = -u ]; then grep -v " $2/$3 " "$2/mounts" > "$2/mounts.t"; mv "$2/mounts.t" "$2/mounts"; exit 0; fi
grep -v " $1/$2 " "$1/mounts" > "$1/mounts.t"; echo "/dev/fake_$2 $1/$2 vfat $3 0 0" >> "$1/mounts.t"; mv "$1/mounts.t" "$1/mounts"
EOS
chmod 755 "$W/mnt.sh"
MNT="sh $W/mnt.sh"

ROOT="$W/rmedia"; mkapp "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2 "" usb1; mkapp "$ROOT" aa Other 3 "" usb1
mkapp "$ROOT" cc Charlie 4 "" usb2
mnt "$ROOT" sd ro,relatime,fmask=0000; mnt "$ROOT" usb2 rw,nosuid,nodev,noexec; mnt "$ROOT" usb1 rw,relatime
run_case media_roots 0 "expect-state media=sd,usb1,usb2
expect-state apps=2
expect-state focus=aa
expect-trace problem USB: aa: on another medium already, ignored here
expect-trace problem USB 2: cannot run apps here (noexec)
expect-state problems=2
key jog press 2
key push press
expect-state screen=settings
shot settings"

ROOT="$W/rnomedia"; mkdir -p "$ROOT"; : > "$ROOT/mounts"
run_case media_none 0 "expect-state media=
expect-state apps=0
shot grid
key jog press 1
key push press
shot settings"
check_ok media_none "no card = the same picture as a card without g80apps/ (both say Insert the apps card)" same "$W/grid0/grid.png" "$W/media_none/grid.png"
check_ok media_none "settings without media differs from settings with three media" differ "$W/media_roots/settings.png" "$W/media_none/settings.png"

ROOT="$W/rrw"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled","HOME":"/nope"}'
mkapp "$ROOT" bb Bravo 2 ',"env":{"TAPP_MODE":"unhandled,ignorequit"}'
run_case media_rw 0 "expect-state rw:sd=0
key push press
expect-trace pending aa
expect-trace mount remount,rw $ROOT/sd
await trace mount-done rw $ROOT/sd ok
expect-trace spawn aa
await ready
expect-state rw:sd=1
expect-state refs:sd=1
check grep -q 'cwd=.*/rrw/sd/g80apps/aa\$' app-aa/env.txt
check grep -qx 'G80_APP_DIR=$ROOT/sd/g80apps/aa' app-aa/env.txt
check grep -qx 'G80_DATA_DIR=$ROOT/sd/Documents/aa' app-aa/env.txt
check grep -qx 'G80_LOG_DIR=$ROOT/sd/Documents/aa' app-aa/env.txt
check grep -qx 'HOME=$ROOT/sd/Documents/aa' app-aa/env.txt
check grep -qx 'TMPDIR=$ROOT/sd/Documents/aa' app-aa/env.txt
check grep -qx 'G80_SAVE_DIR=(unset)' app-aa/env.txt
check test -f $ROOT/sd/Documents/aa/stderr.log
key back press
await exit
expect-trace media-idle $ROOT/sd
expect-trace mount remount,ro $ROOT/sd
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0
key jog press 1
key push press
await ready
mark
key back press
expect-state screen=grid
expect-state refs:sd=1
key jog press -1
key push press
await ready
expect-state refs:sd=2
expect-not mount remount
wait 5000
expect-trace signal bb KILL
expect-state refs:sd=1
expect-state rw:sd=1
key back press
await exit
await trace mount-done ro $ROOT/sd ok
expect-state refs:sd=0
expect-state rw:sd=0"
check_ok media_rw "mount log: rw, ro, rw, ro" sh -c "[ \"\$(tr '\n' ' ' < $ROOT/mount.log)\" = 'remount,rw sd remount,ro sd remount,rw sd remount,ro sd ' ]"

ROOT="$W/rorphan"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled,forkchild"}'
run_case media_orphan 0 "key push press
await ready
check test -s app-aa/child.pid
key back press
await exit
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0
wait 300
check sh -c '! kill -0 \$(cat app-aa/child.pid) 2>/dev/null'"
check_ok media_orphan "launcher log: the leftover helper was killed" grep -q "killed processes it left behind" "$ROOT/log/launcher.log"

ROOT="$W/rpoweroff"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled"}'
run_case power_off 0 "key push press
await ready
expect-state rw:sd=1
shell ev 3211 1 0 -
expect-trace close aa power off
await exit
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0
expect-state screen=grid
shell ev 801 1 0 -
shell ev 1401 1 0 00ff
shell ev x 1 0 -
shell ping 3
expect-sent pong 3"

ROOT="$W/rrwfail"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled"}'; touch "$ROOT/sd.fail_rw"
run_case media_rw_fail 0 "key push press
await trace mount-done rw $ROOT/sd fail
expect-trace spawn aa
await ready
expect-state rw:sd=0
key back press
await exit
expect-not mount remount,ro"

ROOT="$W/rbusy"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"unhandled"}'; touch "$ROOT/sd.fail_ro"
run_case media_ebusy 0 "key push press
await ready
key back press
await exit
await trace mount-done ro $ROOT/sd fail
expect-state rw:sd=1
mark
wait 4000
expect-not mount remount,ro
wait 1500
expect-trace mount remount,ro $ROOT/sd
await trace mount-done ro $ROOT/sd fail
check rm $ROOT/sd.fail_ro
wait 5500
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0"

ROOT="$W/rrenew"; mkapp "$ROOT" aa Alpha 1
run_case media_renew 0 "key push press
await ready
expect-state rw:sd=1
mark
check $MNT $ROOT sd ro,relatime
poll-mounts
expect-trace mount remount,rw $ROOT/sd
await trace mount-done rw $ROOT/sd ok
expect-state rw:sd=1
mark
check $MNT $ROOT sd ro,relatime
poll-mounts
expect-not mount remount
expect-state rw:sd=0
expect-state screen=app"

ROOT="$W/rpull"; mkapp "$ROOT" aa Alpha 1
run_case media_pull_front 0 "key push press
await ready
expect-state screen=app
check $MNT -u $ROOT sd
poll-mounts
expect-trace medium-gone $ROOT/sd
expect-trace signal aa KILL
expect-state screen=grid
expect-state toast=Apps card removed
expect-state media=
expect-state apps=0
await exit
shell ping 7
expect-sent pong 7
check $MNT $ROOT sd ro,relatime
poll-mounts
expect-state apps=1
expect-state focus=aa
key push press
await ready
expect-state screen=app"

# the dead mount a card pulled under a running app leaves (launcher 1.9.3): unmounted, by device; the next card is normal
ROOT="$W/rpulldev"; mkapp "$ROOT" aa Alpha 1; mkdir -p "$ROOT/sysblock"; touch "$ROOT/sysblock/fake_sd"
run_case media_pull_dev 0 "key push press
await ready
check rm $ROOT/sysblock/fake_sd
poll-mounts
expect-trace medium-gone $ROOT/sd
expect-trace signal aa KILL
expect-state screen=grid
expect-state toast=Apps card removed
expect-state media=
expect-trace umount /dev/fake_sd
await exit
await trace umount-done /dev/fake_sd ok
expect-trace dead-clear $ROOT/sd
check sh -c '! grep -q $ROOT/sd $ROOT/mounts'
mark
wait 6000
expect-not umount
check touch $ROOT/sysblock/fake_sd
check $MNT $ROOT sd ro,relatime
poll-mounts
expect-trace medium-new $ROOT/sd
expect-state apps=1
key push press
await ready
expect-state rw:sd=1"

ROOT="$W/rdeadfail"; mkapp "$ROOT" aa Alpha 1; mkdir -p "$ROOT/sysblock"; touch "$ROOT/sysblock/fake_sd" "$ROOT/sd.fail_umount"
run_case media_dead_fail 0 "key push press
await ready
check rm $ROOT/sysblock/fake_sd
poll-mounts
expect-state toast=Apps card removed
await trace umount-done /dev/fake_sd fail
wait 6500
expect-trace dead-stays $ROOT/sd
expect-state toast=Card removed. Restart the car to use it.
mark
wait 10000
expect-not umount"
check_ok media_dead_fail "three tries, no more" sh -c "[ \$(grep -c '^umount /dev/fake_sd' $ROOT/mount.log) = 3 ]"

ROOT="$W/rdeadover"; mkapp "$ROOT" aa Alpha 1; mkdir -p "$ROOT/sysblock"; touch "$ROOT/sysblock/fake_sd" "$ROOT/sd.fail_umount"
run_case media_dead_covered 0 "key push press
await ready
check rm $ROOT/sysblock/fake_sd
poll-mounts
await trace umount-done /dev/fake_sd fail
check rm $ROOT/sd.fail_umount
check touch $ROOT/sysblock/fake_sd2
check sh -c 'echo /dev/fake_sd2 $ROOT/sd vfat ro,relatime 0 0 >> $ROOT/mounts'
mark
poll-mounts
expect-trace medium-new $ROOT/sd
expect-trace dead-clear $ROOT/sd
expect-state apps=1
wait 6000
expect-not umount
mark
check rm $ROOT/sysblock/fake_sd2
check sh -c 'grep -v fake_sd2 $ROOT/mounts > $ROOT/m2; mv $ROOT/m2 $ROOT/mounts'
poll-mounts
expect-trace umount /dev/fake_sd
await trace umount-done /dev/fake_sd ok
check sh -c '! grep -q $ROOT/sd $ROOT/mounts'"

ROOT="$W/rdeadother"; mkapp "$ROOT" aa Alpha 1; rm -rf "$ROOT/sd/g80apps"; mkdir -p "$ROOT/sysblock" "$ROOT/usb1/g80apps"
touch "$ROOT/sysblock/fake_sd" "$ROOT/sysblock/fake_usb1"; mnt "$ROOT" sd ro,relatime; mnt "$ROOT" usb1 rw,relatime
run_case media_dead_not_ours 0 "check rm $ROOT/sysblock/fake_sd $ROOT/sysblock/fake_usb1
poll-mounts
expect-trace medium-gone $ROOT/sd
expect-trace medium-gone $ROOT/usb1
wait 6000
expect-not umount"

ROOT="$W/rpullbg"; mkapp "$ROOT" aa Alpha 1
run_case media_pull_bg 0 "key push press
await ready
shell bg
wait 200
expect-state stopped=1
check $BEAT_STILL
check $MNT -u $ROOT sd
wait 2000
expect-trace medium-gone $ROOT/sd
expect-trace signal aa KILL
await exit
expect-state open=none
shell fg
expect-state screen=grid
expect-state apps=0"

ROOT="$W/rusb"; mkapp "$ROOT" uu Usb 1 "" usb1; mnt "$ROOT" sd ro,relatime; mnt "$ROOT" usb1 rw,relatime
run_case media_usb_rw 0 "expect-state media=sd,usb1
key push press
await ready
expect-not mount remount
check grep -qx 'G80_DATA_DIR=$ROOT/usb1/Documents/uu' app-uu/env.txt
check test -d $ROOT/usb1/Documents/uu"

ROOT="$W/rspew"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"spew"}'
run_case media_stderr_cap 0 "key push press
await ready
sleep 700
check test \$(wc -c < $ROOT/sd/Documents/aa/stderr.log) -gt 1048576
wait 2000
expect-trace stderr-cap aa"

# ------------------------------------------------------------------ settings state (launcher.json)
ROOT="$W/rstate"; mkapp "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2
run_case state_save 0 "key jog press 1
expect-state focus=bb
shell bg
expect-trace write state bb"
check_ok state_save "launcher.json written" grep -q '"focus": "bb"' "$ROOT/state/launcher.json"
run_case state_load 0 "expect-state focus=bb"
mkdir -p "$ROOT/state"; echo 'garbage{' > "$ROOT/state/launcher.json"
run_case state_corrupt 0 "expect-state focus=aa"

# ------------------------------------------------------------------ park (spec 30 §5.1: CarPlay's BACK)
ROOT="$W/rpark"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park"}'
run_case park_resident 0 "key push press
await ready
expect-trace map aa
key back press
await app park
expect-trace park aa app asked
expect-trace unmap aa
expect-trace A> aa bg
expect-state screen=grid
expect-state parked=1
expect-state mapped=0
expect-state open=aa
wait 500
expect-not signal aa STOP
check $BEAT_MOVING
mark
key jog press 1
key jog press -1
shell bg
shell fg
wait 11000
expect-not A> aa
key push press
expect-trace unpark aa tile
expect-trace map aa
expect-trace A> aa fg
expect-state screen=app
expect-state parked=0
expect-state mapped=1
key menu press
key menu release
expect-trace A> aa key menu press"
run_case park_header_back 0 "key push press
await ready
down 50 40
up 50 40
await app park
expect-state parked=1
mark
down 50 40
up 50 40
expect-not A> aa key back
expect-sent back"
run_case park_card_pulled 0 "key push press
await ready
key back press
await app park
expect-state parked=1
check $MNT -u $ROOT sd
poll-mounts
expect-trace close aa card removed
expect-trace signal aa KILL
expect-state open=none
expect-state screen=grid"

ROOT="$W/rpark2"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park"}'; mkapp "$ROOT" bb Beta 2
run_case park_then_other_app 0 "key push press
await ready
key back press
await app park
key jog press 1
key push press
expect-trace close aa another app opened
expect-trace A> aa quit
expect-state toast=Alpha closed
expect-trace spawn bb
await ready
expect-state open=bb
wait 3000
expect-trace reap aa exit=0"

ROOT="$W/rpark3"; mkapp "$ROOT" aa Alpha 1 ',"env":{"TAPP_MODE":"park"}'
run_case park_not_resident 0 "key push press
await ready
key back press
expect-trace close aa park (not resident)
expect-state open=none
expect-state screen=grid"

ROOT="$W/rpark4"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park,wantfgmenu"}'
run_case park_wantfg 0 "key push press
await ready
key back press
await app park
expect-state parked=1
shell lang ru
await app want-fg
expect-trace unpark aa want-fg
expect-state screen=app
expect-state mapped=1
expect-trace A> aa fg"

# ------------------------------------------------------------------ the side (spec 30 §5.5, launcher 1.11.0)
# the parked resident app runs on beside the one opened then, and is the parked app again when that one closes
printf 'MemTotal: 2000000 kB\nMemFree: 900000 kB\nBuffers: 10240 kB\nCached: 20480 kB\n' > "$W/mem_big"
PARKED='key push press
await ready
key back press
await app park
expect-state parked=1'
ASIDE="$PARKED
key jog press 1
key push press
expect-trace side-put aa
expect-trace spawn bb
await ready
expect-state open=bb
expect-state side=aa"
export MEMINFO="$W/mem_big"
ROOT="$W/rside"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park","TAPP_TITLE":"On the way"}'; mkapp "$ROOT" bb Beta 2 ',"env":{"TAPP_MODE":"unhandled"}'
run_case side_keep 0 "$ASIDE
expect-not close aa
expect-state toast=
$(echo "check $BEAT_MOVING")
wait 60000
expect-not signal aa
expect-not A> aa ping
shell lang fr
expect-trace A> aa lang fr
shell parked 1
expect-trace A> aa parked 1
shell bg
shell fg
expect-state open=bb
expect-not A> aa fg
key back press
expect-trace close bb back-unhandled
expect-trace side-back aa
expect-state open=aa
expect-state parked=1
expect-state side=none
expect-state screen=grid
expect-state title:aa=On the way
key jog press -1
key push press
expect-trace unpark aa tile
expect-state screen=app
expect-state mapped=1"
check_ok side_keep "the cost of two apps is logged" grep -q "side: aa runs on beside the next app (908 MB free" "$ROOT/log/launcher.log"
rm -rf "$ROOT/state"; run_case side_quit 0 "$ASIDE
shell quit"
check_ok side_quit "both get quit and the launcher exits 0" sh -c "grep -q 'A> aa quit' $W/side_quit/trace.txt && grep -q 'A> bb quit' $W/side_quit/trace.txt && grep -q 'reap aa' $W/side_quit/trace.txt"
rm -rf "$ROOT/state"; run_case side_poweroff 0 "$ASIDE
shell ev 801
expect-trace A> aa quit
expect-trace A> bb quit
expect-state side=none
await exit
expect-state open=none"
rm -rf "$ROOT/state"; run_case side_pull 0 "$ASIDE
expect-state refs:sd=2
check sh -c 'grep -v \" $ROOT/sd \" $ROOT/mounts > $ROOT/mounts.new; cp $ROOT/mounts $ROOT/mounts.was; mv $ROOT/mounts.new $ROOT/mounts'
poll-mounts
expect-trace signal bb KILL
expect-trace signal aa KILL
expect-state open=none
expect-state side=none
await exit
expect-state idle=1"
[ -f "$ROOT/mounts.was" ] && mv "$ROOT/mounts.was" "$ROOT/mounts"
rm -rf "$ROOT/state"; run_case side_crash 0 "$ASIDE
check sh -c 'kill -9 \$(cat app-aa/pid.txt)'
await trace reap aa signal=9
expect-state side=none
expect-state open=bb
expect-state screen=app
expect-state toast=Alpha stopped"
rm -rf "$ROOT/state"; MEMINFO="$W/mem_ok" run_case side_low_memory 0 "$PARKED
key jog press 1
key push press
expect-trace close aa another app opened
expect-state toast=Alpha closed
expect-trace spawn bb
expect-state side=none"
ROOT="$W/rside2"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park"}'; mkapp "$ROOT" bb Beta 2 ',"resident":true,"env":{"TAPP_MODE":"park"}'; mkapp "$ROOT" cc Gamma 3 ',"resident":true,"env":{"TAPP_MODE":"park"}'
run_case side_swap 0 "$ASIDE
key back press
await app park
expect-state parked=1
key jog press -1
key push press
expect-trace side-swap aa bb
expect-trace unpark aa tile
expect-state open=aa
expect-state side=bb
expect-state mapped=1
key back press
await app park
key jog press 2
key push press
expect-trace close bb another app goes to the side
expect-trace side-put aa
expect-trace spawn cc
await ready
expect-state side=aa"
ROOT="$W/rsideop"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park"}'; mkapp "$ROOT" bb Beta 2 ',"resident":true,"env":{"TAPP_MODE":"park"}'
run_case side_uninstall 0 "$ASIDE
key back press
await app park
key jog press -1
key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
expect-trace close aa its files are being deleted
await trace appop-end aa ok
expect-state side=none
expect-state open=bb
expect-state parked=1"
ROOT="$W/rside3"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"env":{"TAPP_MODE":"park,wantfgmenu"}'; mkapp "$ROOT" bb Beta 2
run_case side_want_fg_game 0 "$ASIDE
shell lang ru
await trace A< aa want-fg
expect-state open=bb
expect-state side=aa
expect-not close bb"
unset MEMINFO

# ------------------------------------------------------------------ fullscreen apps + the app menu (spec 30 §5.2, launcher 1.4.0)
# app.json "fullscreen": the app window covers the header (1280x720 at 0,0); MENU opens the launcher's menu
# over it: Minimize (resident) or Back to <name> (not resident) / <close_label> or Close <name>.
ROOT="$W/rfull"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"close_label":"Stop Alpha","env":{"TAPP_MODE":"park"}'
run_case fullscreen_menu 0 "key push press
expect-trace A> aa hello g80app/1 en 1280 720
await ready
expect-trace map aa
mark
key menu press
wait 300
expect-not appmenu
expect-state screen=app
key menu release
expect-trace appmenu aa
expect-trace unmap aa
expect-trace A> aa bg
expect-not A> aa key menu
expect-state screen=menu
expect-state appmenu=1
expect-state mapped=0
shot full_menu
expect-state screen=menu
wait 500
expect-not signal aa STOP
mark
shell bg
shell fg
expect-not A> aa
expect-state screen=menu
key back press
expect-trace appmenu-back aa back
expect-trace map aa
expect-trace A> aa fg
expect-state screen=app
expect-state appmenu=0
key back release
key menu press
key menu release
expect-state menufocus=0
key push press
expect-trace appmenu-pick Minimize
expect-trace park aa menu
expect-state parked=1
expect-state screen=grid
key push press
expect-trace unpark aa tile
expect-state screen=app
expect-state mapped=1
key menu press
key menu release
key jog press 5
key push press
expect-trace appmenu-pick Stop Alpha
expect-trace close aa menu
expect-trace A> aa quit
expect-state open=none
expect-state screen=grid"
check_ok fullscreen_menu "the app got the whole screen" grep -q "hello g80app/1 en 1280 720" "$W/fullscreen_menu/app-aa/recv.txt"
run_case fullscreen_touch 0 "key push press
await ready
mark
tap 50 40
expect-trace ptr->app 50 40
expect-not tap back
key menu press
key menu release
expect-state screen=menu
tap 900 130
expect-trace appmenu-pick Minimize
expect-trace park aa menu
expect-state screen=grid
key push press
expect-trace unpark aa tile
expect-state screen=app
key menu press
key menu release
tap 900 700
expect-state screen=menu
tap 640 700
expect-trace appmenu-back aa tap outside
expect-state screen=app
key menu press
key menu release
down 50 40
up 50 40
expect-trace appmenu-back aa back
expect-state screen=app
mark
key menu press
key menu release
key left press
expect-trace appmenu-back aa left
expect-state screen=app"

# the app's own menu item (app.json "menu_item", launcher 1.5.0): one row before the close item; picking it
# sends "menu <id>" to the app and goes back to the app
ROOT="$W/rfull3"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"close_label":"Stop Alpha","menu_item":{"id":"hud-clear","label":"Clear navi arrow"},"env":{"TAPP_MODE":"park"}'
mkapp "$ROOT" badmid X 1 ',"menu_item":{"id":"Bad Id","label":"x"}'
mkapp "$ROOT" badmlabel X 1 ',"menu_item":{"id":"ok","label":""}'
mkapp "$ROOT" badmkind X 1 ',"menu_item":"hud-clear"'
run_case fullscreen_menu_item 0 "expect-trace problem badmid: menu_item must have an id like an app id
expect-trace problem badmkind: menu_item must have an id like an app id
expect-trace problem badmlabel: menu_item label must be 1-30 characters
key push press
await ready
expect-trace map aa
mark
key menu press
key menu release
expect-state screen=menu
shot full_menu_item
key jog press 1
key push press
expect-trace appmenu-pick Clear navi arrow
expect-trace appmenu-item aa hud-clear
expect-trace A> aa menu hud-clear
expect-trace appmenu-back aa item
expect-trace A> aa fg
expect-state screen=app
expect-state appmenu=0
key menu press
key menu release
key jog press 5
key push press
expect-trace appmenu-pick Stop Alpha
expect-trace close aa menu"
check_ok fullscreen_menu_item "the app got the menu line" grep -q "^menu hud-clear" "$W/fullscreen_menu_item/app-aa/recv.txt"

# multiple menu items with stay + live menu-label updates (app.json "menu_items", launcher 1.7.0)
ROOT="$W/rfull4"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"close_label":"Stop Alpha","menu_item":{"id":"hud-clear","label":"Clear navi arrow"},"menu_items":[{"id":"hud-clear","label":"Clear navi arrow"},{"id":"ride-out","label":"Bad cable guard: On","stay":true},{"id":"on-plug","label":"Auto-start on plug: Off","stay":true},{"id":"warm-boot","label":"Prewarm at boot: Off","stay":true}],"env":{"TAPP_MODE":"park,menutoggle"}'
mkapp "$ROOT" badmdup X 1 ',"menu_items":[{"id":"a","label":"One"},{"id":"a","label":"Two"}]'
mkapp "$ROOT" badmstay X 1 ',"menu_items":[{"id":"a","label":"One","stay":"yes"}]'
mkapp "$ROOT" badmempty X 1 ',"menu_items":[]'
run_case fullscreen_menu_items 0 "expect-trace problem badmdup: menu_items[1] duplicate id a
expect-trace problem badmempty: menu_items must have 1-16 items
expect-trace problem badmstay: menu_items[0] stay must be true or false
key push press
await ready
expect-trace map aa
key menu press
key menu release
expect-state screen=menu
shot full_menu_items
key jog press 2
key push press
expect-trace appmenu-pick Bad cable guard: On
expect-trace appmenu-item aa ride-out
expect-trace A> aa menu ride-out
expect-trace appmenu-label aa ride-out Bad cable guard: Off
expect-state screen=menu
shot full_menu_items_off
key push press
expect-trace appmenu-pick Bad cable guard: Off
expect-trace appmenu-item aa ride-out
expect-trace appmenu-label aa ride-out Bad cable guard: On
expect-state screen=menu
key jog press 3
key push press
expect-trace appmenu-pick Stop Alpha
expect-trace close aa menu"
check_ok fullscreen_menu_items "the tick box follows the label" differ "$W/fullscreen_menu_items/full_menu_items.png" "$W/fullscreen_menu_items/full_menu_items_off.png"
check_ok fullscreen_menu_items "app got both ride-out clicks" sh -c "test \"\$(grep -c '^menu ride-out\$' '$W/fullscreen_menu_items/app-aa/recv.txt')\" -eq 2"

# a menu longer than the screen scrolls (launcher 1.9.0): 8 rows at a time, by jog and by finger. "menu_more" holds
# what launchers before 1.9.0 would refuse in "menu_items" (more than 6)
six='{"id":"i1","label":"One"},{"id":"i2","label":"Two"},{"id":"i3","label":"Three"},{"id":"i4","label":"Four","stay":true},{"id":"i5","label":"Five"},{"id":"i6","label":"Six"}'
ROOT="$W/rfull5"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"close_label":"Stop Alpha","menu_items":['"$six"'],"menu_more":[{"id":"i7","label":"Seven","stay":true},{"id":"i8","label":"Eight","stay":true}],"env":{"TAPP_MODE":"park"}'
mkapp "$ROOT" badmore X 1 ',"menu_items":['"$six"'],"menu_more":[{"id":"i3","label":"x"}]'
mkapp "$ROOT" badmany X 1 ',"menu_items":['"$six"'],"menu_more":[{"id":"b1","label":"x"},{"id":"b2","label":"x"},{"id":"b3","label":"x"},{"id":"b4","label":"x"},{"id":"b5","label":"x"},{"id":"b6","label":"x"},{"id":"b7","label":"x"},{"id":"b8","label":"x"},{"id":"b9","label":"x"},{"id":"ba","label":"x"},{"id":"bb","label":"x"}]'
run_case fullscreen_menu_scroll 0 "expect-trace problem badmany: menu_more must have 1-10 items
expect-trace problem badmore: menu_more[0] duplicate id i3
key push press
await ready
key menu press
key menu release
expect-state menutop=0
shot scroll_top
key jog press 7
expect-state menutop=0
key jog press 1
expect-state menufocus=8
expect-state menutop=1
key jog press 20
expect-state menufocus=9
expect-state menutop=2
shot scroll_end
key jog press -2
key push press
expect-trace appmenu-item aa i7
expect-state menutop=2
expect-state screen=menu
key jog press -20
expect-state menutop=0
expect-state menufocus=0
down 900 600
move 900 590
move 900 380
expect-state menutop=2
expect-state menufocus=2
up 900 380
expect-state screen=menu
expect-state menutop=2
shot scroll_drag
down 900 400
move 900 700
up 900 700
expect-state menutop=0
expect-state menufocus=2
expect-state screen=menu
key jog press 7
expect-state menutop=2
tap 900 600
expect-trace appmenu-pick Eight
expect-state screen=menu
expect-state menufocus=8
key jog press 1
key push press
expect-trace appmenu-pick Stop Alpha
expect-trace close aa menu"
check_ok fullscreen_menu_scroll "a finger that scrolled picked nothing" sh -c "test \"\$(grep -c '^menu i' '$W/fullscreen_menu_scroll/app-aa/recv.txt')\" -eq 2"

# an item that sets a number (launcher 1.12.0): the adjuster, by jog, tilt, buttons and a finger on the bar
VOL='{"id":"mute","label":"Mute: Off","stay":true},{"id":"vol","label":"Volume: 0 dB","stay":true,"range":[-12,12,2]}'
ROOT="$W/rrange"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"menu_items":['"$VOL"'],"env":{"TAPP_MODE":"menuvalue"}'
mkapp "$ROOT" badr1 X 1 ',"menu_items":[{"id":"a","label":"One","range":[0,10]}]'
mkapp "$ROOT" badr2 X 1 ',"menu_items":[{"id":"a","label":"One","range":[5,5,1]}]'
mkapp "$ROOT" badr3 X 1 ',"menu_items":[{"id":"a","label":"One","range":[0,10,3]}]'
mkapp "$ROOT" badr4 X 1 ',"menu_more":[{"id":"a","label":"One","range":[0,1000,1]}]'
mkapp "$ROOT" badr5 X 1 ',"menu_items":[{"id":"a","label":"One","range":[0,10,0]}]'
run_case menu_range 0 "expect-trace problem badr1: menu_items[0] range must be
expect-trace problem badr2: menu_items[0] range must be
expect-trace problem badr3: menu_items[0] range must be
expect-trace problem badr4: menu_more[0] range must be
expect-trace problem badr5: menu_items[0] range must be
expect-state apps=1
key push press
await ready
expect-trace appmenu-value aa vol 0
key menu press
key menu release
expect-state menuedit=none
shot range_menu
key jog press 2
key push press
expect-state menuedit=vol
expect-state screen=menu
shot range_zero
key jog press 2
expect-trace A> aa menu vol 4
expect-trace appmenu-label aa vol Volume: 4 dB
shot range_four
key left press
expect-trace A> aa menu vol 2
key up press
expect-trace A> aa menu vol 4
key jog press -20
expect-trace A> aa menu vol -12
key push press
expect-trace appmenu-adjust vol close push
expect-state menuedit=none
expect-state menufocus=2
expect-state screen=menu
key push press
expect-state menuedit=vol
key back press
expect-state menuedit=none
expect-state screen=menu
key push press
tap 1045 380
expect-trace A> aa menu vol -10
tap 235 380
expect-trace A> aa menu vol -12
down 640 380
expect-trace A> aa menu vol 0
move 700 650
expect-trace A> aa menu vol 2
move 1200 650
expect-trace A> aa menu vol 12
expect-trace appmenu-value aa vol 5
up 1200 650
expect-state menuedit=vol
key jog press 1
expect-trace A> aa menu vol 6
tap 640 300
expect-state menuedit=vol
tap 640 520
expect-trace appmenu-adjust vol close ok
expect-state screen=menu
key push press
tap 60 400
expect-trace appmenu-adjust vol close tap outside
expect-state screen=menu
key push press
key menu press
key menu release
expect-trace appmenu-adjust vol close menu
expect-state screen=menu
key push press
expect-state menuedit=vol
check kill -9 \$(cat $W/menu_range/app-aa/pid.txt)
wait 200
expect-state open=none
expect-state menuedit=none"
check_ok menu_range "the adjuster is drawn, and follows the value" differ "$W/menu_range/range_zero.png" "$W/menu_range/range_four.png"
# the app has not said where it stands, or it would be stopped: a plain item
ROOT="$W/rrange2"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"menu_items":['"$VOL"']'
run_case menu_range_unsaid 0 "key push press
await ready
key menu press
key menu release
key jog press 2
key push press
expect-trace appmenu-item aa vol
expect-state menuedit=none
expect-state screen=menu"
ROOT="$W/rrange3"; mkapp "$ROOT" aa Alpha 1 ',"fullscreen":true,"menu_items":['"$VOL"'],"env":{"TAPP_MODE":"menuvalue"}'
run_case menu_range_not_resident 0 "key push press
await ready
key menu press
key menu release
key jog press 2
key push press
expect-trace appmenu-item aa vol
expect-state menuedit=none"

ROOT="$W/rfull2"; mkapp "$ROOT" aa Alpha 1 ',"fullscreen":true'
run_case fullscreen_not_resident 0 "key push press
await ready
key menu press
key menu release
expect-state screen=menu
wait 300
expect-trace signal aa STOP
key jog press 1
shot full_menu_nonres
key push press
expect-trace appmenu-pick Close Alpha
expect-trace close aa menu
expect-state open=none"
run_case fullscreen_not_resident_back 0 "key push press
await ready
key menu press
key menu release
wait 300
expect-trace signal aa STOP
key menu press
key menu release
expect-trace signal aa CONT
expect-trace A> aa fg
expect-state screen=app
key menu press
key menu release
key push press
expect-trace appmenu-pick Back to Alpha
expect-trace appmenu-back aa picked
expect-state screen=app"

# ------------------------------------------------------------------ the car's own pop-ups (spec 30 §5.3, launcher 1.9.2)
# They come as raw words from the shell (testapps/popup_lines.py builds the same lines), go over whatever is
# open, take all input, and leave everything below as it was.
pop() { python3 "$L/testapps/popup_lines.py" "$@"; }
P41="$(pop 1 5 41 'text=A new version is on the SD Card.\nUpdate now?' btn=0: btn=1:)"
P26="$(pop 2 5 26 'text=Navigation is currently unavailable.\nPlease check the SD Card.' btn=0: priority=0)"
ROOT="$W/rpop"; mkapp "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2 ',"resident":true,"fullscreen":true,"env":{"TAPP_MODE":"park,wantfgmenu"}'
rm -rf "$ROOT/state"; run_case popup_grid 0 "key jog press 1
expect-state focus=bb
$P41
expect-trace popup 41 type=5 buttons=2
expect-state popup=1
expect-state screen=grid
shot pop41
key push press
expect-not popup-answer
wait 500
key menu press
key menu release
key jog press 1
expect-state focus=bb
key push press
expect-trace popup-pick Cancel
expect-sent popup-answer 1 3 0
expect-state popup=0
key push release
expect-state focus=bb
expect-state open=none
mark
$P26
wait 500
shot pop26
tap 1038 360
expect-sent popup-answer 2 2 0
expect-state popup=0
expect-state open=none"
rm -rf "$ROOT/state"; run_case popup_touch 0 "$P41
tap 1038 290
expect-not popup-answer
wait 500
tap 640 700
tap 400 360
expect-not popup-answer
down 1038 290
up 1038 424
expect-not popup-answer
expect-state popup=1
tap 1038 424
expect-sent popup-answer 1 3 0
$P26
wait 500
tap 640 700
expect-sent popup-answer 2 9 0
expect-state popup=0
expect-state screen=grid"
# over an app: hidden (bg, SIGSTOP), back to it afterwards (SIGCONT, fg); keys of the pop-up stay out of it
rm -rf "$ROOT/state"; run_case popup_app 0 "key push press
await ready
expect-state mapped=1
key left press
mark
$P41
expect-trace A> aa key left cancel
expect-trace unmap aa
expect-trace A> aa bg
expect-state mapped=0
expect-state screen=app
key left release
wait 500
expect-trace signal aa STOP
shot pop_app
key jog press -1
key push press
expect-trace popup-pick OK
expect-trace S> popup-answer 1 2 0
expect-trace map aa
expect-trace signal aa CONT
expect-trace A> aa fg
expect-state mapped=1
key push release
expect-not A> aa key
key push press
expect-trace A> aa key push press
key push release
expect-trace A> aa key push release"
# the car closes it (BACK: only the release comes; HOME: then bg)
rm -rf "$ROOT/state"; run_case popup_car_closes 0 "key push press
await ready
$P41
mark
shell popup-hide
expect-trace popup-closed the car
expect-trace A> aa fg
expect-not popup-answer
key back release
expect-not A> aa key
expect-state screen=app
$P41
mark
shell bg
shell popup-hide
expect-trace map aa
expect-not A> aa fg
wait 300
expect-state stopped=1
shell fg
expect-trace signal aa CONT
expect-trace A> aa fg
expect-state popup=0
expect-state mapped=1"
# fullscreen app: over it, over its menu (the menu is still there after), while parked, and an app that wants
# the front or starts while one is up stays behind it
rm -rf "$ROOT/state"; run_case popup_fullscreen 0 "key jog press 1
key push press
await ready
$P41
wait 500
expect-not signal bb STOP
expect-state mapped=0
tap 1038 424
expect-state mapped=1
key menu press
key menu release
expect-state screen=menu
key jog press 1
$P41
wait 500
tap 1038 424
expect-state screen=menu
expect-state menufocus=1
expect-state mapped=0
key jog press -1
key push press
expect-state parked=1
mark
$P41
wait 500
tap 1038 424
expect-not A> bb
expect-state parked=1
expect-state screen=grid"
rm -rf "$ROOT/state"; run_case popup_wantfg 0 "key jog press 1
key push press
await ready
key back press
await app park
$P41
shell lang ru
await app want-fg
expect-trace unpark bb want-fg
expect-state screen=app
expect-state mapped=0
wait 500
shot pop_ru
key back press
expect-sent popup-answer 1 0 0
expect-state mapped=1
expect-trace A> bb fg"
rm -rf "$ROOT/state"; run_case popup_app_dies 0 "key push press
await ready
$P41
shell ev 801 1 -1 -
expect-state open=none
expect-state popup=1
wait 500
tap 1038 424
expect-state popup=0
expect-state screen=grid"
rm -rf "$ROOT/state"; run_case popup_replace_timeout 0 "$P26
$(pop 3 2 50 'text=The next one' btn=3:Later 'btn=4:Not now' btn=3:Restart timeout=8000)
expect-state popup=1
wait 500
shot pop3btn
key jog press 1
key push press
expect-sent popup-answer 3 4 0
$(pop 4 2 50 'text=Going in 9 s' btn=0: btn=1: timeout=8000)
key jog press 1
wait 5000
$(pop 5 2 50 'text=Going in 4 s' btn=0: btn=1: timeout=8000)
wait 7900
expect-state popup=1
wait 200
expect-sent popup-answer 5 1 0
expect-state popup=0"
rm -rf "$ROOT/state"; run_case popup_kinds 0 "$(pop 1 7 60 'text=A short message' timeout=9000)
shot pop_toast
wait 2900
expect-state popup=1
wait 200
expect-sent popup-answer 1 1 0
expect-state popup=0
$(pop 2 1 61 'text=Message box')
expect-state popup=1
shell popup-hide
$(pop 3 3 62 title=Custom 'text=Line one\nLine two\nLine three' btn=0:)
shot pop_custom
$(pop 4 6 63 title=List 'text=First|Second|Third' btn=3:Close)
wait 500
shot pop_list
$(pop 5 10 64 'text=Read this first.' btn=0: 'check=Do not show again' checked=0)
wait 500
key jog press 5
key push press
shot pop_check
key jog press -5
key push press
expect-sent popup-answer 5 2 1
$(pop 6 2 65 'text=Stays' btn=0: keep=1 timeout=1000)
wait 5000
key push press
expect-sent popup-answer 6 2 0
expect-state popup=1
shell popup-hide
$(pop 7 4 66 title=Progress)
expect-state popup=0
$(pop 8 5 67 "text=$(printf 'A long text with many words in it. %.0s' $(seq 14))" title=Long btn=0: btn=1:)
wait 500
shot pop_long"
# damaged or incomplete lines never show anything, and never hurt
rm -rf "$ROOT/state"; run_case popup_bad 0 "shell popup-show 1
shell popup 1 5
shell popup-data 1 z5
shell popup-show 1
shell popup 2 2405
shell popup-data 2 5 z9999
shell popup-show 2
shell popup 3 2405
shell popup-data 3 5 z65 48
shell popup-show 3
shell popup 4 2405
shell popup-data 4 5 123456789
shell popup-data 4 zz qq
shell popup-data 4 z2404
shell popup-show 4
shell popup
shell popup x y
shell popup-data 5
shell popup-answer 1 2 3
expect-state popup=0
shell popup 6 2405
shell popup-data 6 $(python3 -c 'print(" ".join(["ffffffff"]*400))')
shell popup-data 6 $(python3 -c 'print(" ".join(["ffffffff"]*400))')
shell popup-data 6 z1605
shell popup-show 6
expect-state popup=0
shell popup 7 2405
shell popup-data 7 5 $(python3 -c 'print(" ".join(["41"]*400))')
shell popup-data 7 $(python3 -c 'print(" ".join(["ffffff"]*400))')
shell popup-data 7 $(python3 -c 'print(" ".join(["1f600"]*400))')
shell popup-data 7 $(python3 -c 'print(" ".join(["7fffffff"]*400))')
shell popup-data 7 z804
shell popup-show 7
expect-state popup=1
shot pop_garbage
wait 500
key push press
expect-trace S> popup-answer 7
expect-state popup=0
$(pop 8 5 41 'text=Old firmware' btn=0: words=2404)
wait 500
tap 640 700
expect-state popup=1"
# an app's own notice ("notice <text>", launcher 1.10.0): the same box over its menu, answered to nobody
ROOT="$W/rnotice"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"menu_items":[{"id":"ride-out","label":"Bad cable guard: On","stay":true}],"env":{"TAPP_MODE":"menutoggle,notice"}'
run_case popup_notice 0 "key push press
await ready
key menu press
key menu release
expect-state screen=menu
key jog press 1
key push press
expect-trace appmenu-label aa ride-out Bad cable guard: Off
expect-trace notice Restart the car to apply this fully.
expect-state popup=1
shot notice
shell popup-hide
wait 500
expect-state popup=1
key push press
expect-trace popup-pick OK
expect-trace popup-closed picked
expect-not popup-answer
expect-state popup=0
expect-state screen=menu
mark
key push press
expect-trace notice Restart
$P41
expect-trace popup 41
shell popup-hide
expect-trace popup-closed the car
expect-state popup=0
expect-state screen=menu"

# ------------------------------------------------------------------ app menu: pin / unpin (launcher 1.3.0)
# MENU on a tile opens the app's menu; Pin writes "pinned":true into its app.json (making the read-only
# card writable for the write, read-only again after) and the app sorts first.
ROOT="$W/rpin"; mkapp "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2; mkapp "$ROOT" cc Charlie 3
run_case pin 0 "expect-state focus=aa
key jog press 2
expect-state focus=cc
key menu press
key menu release
expect-state menu=1
shot pin_menu
key push press
await trace scan
expect-state menu=0
expect-state pinned:cc=1
expect-state focus=cc
key jog press -5
expect-state focus=cc
expect-state toast=Pinned Charlie
wait 3000
expect-state rw:sd=0
shot pin_grid"
check_ok pin "app.json says pinned:true, other members kept" \
    grep -q '"id":"cc".*"name":"Charlie".*"pinned":true' "$ROOT/sd/g80apps/cc/app.json"
check_ok pin "the menu was drawn over the grid" png_ok "$W/pin/pin_menu.png"

run_case unpin 0 "expect-state focus=cc
key menu press
key menu release
key push press
await trace scan
expect-state pinned:cc=0
key jog press -5
expect-state focus=aa"
check_ok unpin "app.json says pinned:false" grep -q '"pinned":false' "$ROOT/sd/g80apps/cc/app.json"

run_case pin_menu_close 0 "key menu press
key menu release
expect-state menu=1
key back press
expect-state menu=0
expect-state screen=grid
key menu press
key menu release
tap 40 700
expect-state menu=0
key jog press 9
expect-state focus=settings
key menu press
key menu release
expect-state menu=0"

ROOT="$W/rpinfail"; mkapp "$ROOT" aa Alpha 1; touch "$ROOT/sd.fail_rw"
run_case pin_ro_card 0 "key menu press
key menu release
key push press
wait 2000
expect-state pinned:aa=0
expect-state toast=Could not pin Alpha"
check_ok pin_ro_card "app.json untouched" sh -c "! grep -q pinned '$ROOT/sd/g80apps/aa/app.json'"

# ------------------------------------------------------------------ app order & MENU reorder (launcher 1.22.0)
ROOT="$W/rord"; mkapp "$ROOT" aa alpha 30; mkapp "$ROOT" bb Bravo 10; mkapp "$ROOT" cc charlie 20; mkapp "$ROOT" dd Delta 5
run_case app_order_default_and_menu 0 "expect-state apps=4
expect-state order=aa,bb,cc,dd
expect-state customorder=0
expect-state focus=aa
key menu press
key menu release
expect-state menu=1
key jog press 4
expect-state menufocus=4
key push press
expect-state toast=alpha is already first
expect-state menu=1
key jog press 1
expect-state menufocus=5
key push press
await trace order-saved
expect-state order=bb,aa,cc,dd
expect-state customorder=1
expect-state focus=aa
expect-state menu=1
expect-state toast=Position 2 of 4
key push press
await trace order-saved
expect-state order=bb,cc,aa,dd
expect-state toast=Position 3 of 4
key jog press -1
key push press
await trace order-saved
expect-state order=bb,aa,cc,dd
expect-state toast=Position 2 of 4
key jog press 3
expect-state menufocus=7
key push press
await trace order-saved
expect-state order=bb,cc,dd,aa
expect-state menu=0
expect-state toast=alpha moved last
key menu press
key menu release
key jog press 6
expect-state menufocus=6
key push press
await trace order-saved
expect-state order=aa,bb,cc,dd
expect-state menu=0
expect-state toast=alpha moved first
key menu press
key menu release
key jog press 8
expect-state menufocus=8
expect-state menutop=1
shot order_menu_scrolled
key push press
await trace order-saved 0
expect-state customorder=0
expect-state order=aa,bb,cc,dd
expect-state menu=0
expect-state toast=Sorted A-Z
wait 3000
expect-state rw:sd=0"
check_ok app_order_default_and_menu ".order.json removed by Sort A-Z" test ! -e "$ROOT/sd/g80apps/.order.json"
check_ok app_order_default_and_menu "scrolled menu png ok" png_ok "$W/app_order_default_and_menu/order_menu_scrolled.png"

ROOT="$W/rordfile"; mkapp "$ROOT" aa Alpha 30; mkapp "$ROOT" bb Bravo 20; mkapp "$ROOT" cc Charlie 10; mkapp "$ROOT" dd Delta 5
printf '{"order":["cc","ghost","cc","BAD!","aa"]}\n' > "$ROOT/sd/g80apps/.order.json"
run_case app_order_file 0 "expect-state customorder=1
expect-state order=cc,aa,bb,dd
expect-state focus=cc
key jog press 1
expect-state focus=aa
key menu press
key menu release
key jog press 5
key push press
await trace order-saved
expect-state order=cc,bb,aa,dd
check grep -q '\"ghost\"' $ROOT/sd/g80apps/.order.json"

ROOT="$W/rordpin"; mkapp "$ROOT" aa Alpha 1 ',"pinned":true'; mkapp "$ROOT" bb Bravo 2 ',"pinned":true'
mkapp "$ROOT" cc Charlie 3; mkapp "$ROOT" dd Delta 4
run_case app_order_pinned_group 0 "expect-state order=aa,bb,cc,dd
key jog press 1
expect-state focus=bb
key menu press
key menu release
key jog press 5
key push press
expect-state toast=Bravo is already last
expect-state order=aa,bb,cc,dd
key jog press -1
key push press
await trace order-saved
expect-state order=bb,aa,cc,dd"

ROOT="$W/rordfail"; mkapp "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2; touch "$ROOT/sd.fail_rw"
run_case app_order_ro_card 0 "key menu press
key menu release
key jog press 5
key push press
wait 2000
expect-state order=aa,bb
expect-state toast=Could not save order"
check_ok app_order_ro_card "no .order.json created" test ! -e "$ROOT/sd/g80apps/.order.json"

# ------------------------------------------------------------------ app menu: info, wipe, uninstall (launcher 1.10.0)
# mkdata <root> <id>: a data folder with a sub-folder, a read-only file and a symlink that leads out of it
mkdata() {
    local d="$1/sd/Documents/$2"
    mkdir -p "$d/sub/deep"; echo save > "$d/save.json"; echo x > "$d/sub/deep/x"; echo r > "$d/ro"; chmod 444 "$d/ro"
    for i in $(seq 1 120); do echo "$i" > "$d/sub/f$i"; done
    printf 'first line\nbad \001\377 bytes\nlast line\n' > "$d/stderr.log"
    ln -s "$1/outside" "$d/link"
}
mkops() { ROOT="$1"; mkapp "$ROOT" aa Alpha 1 "${2:-}"; mkapp "$ROOT" bb Bravo 2; mkdir -p "$ROOT/outside"; echo keep > "$ROOT/outside/keep"; mkdata "$ROOT" aa; mkdata "$ROOT" bb; }

mkops "$W/rinfo"
run_case ops_info 0 "key menu press
key menu release
shot menu
key jog press 1
key push press
expect-state screen=info
shot info
key jog press 20
shot info_end
key push press
expect-state screen=info
key back press
expect-state screen=grid
key menu press
key menu release
tap 980 210
expect-state screen=info
tap 50 50
expect-state screen=grid"
check_ok ops_info "the page is drawn and scrolls" differ "$W/ops_info/info.png" "$W/ops_info/info_end.png"
check_ok ops_info "looking changes nothing" test ! -e "$ROOT/mount.log"

run_case ops_cancel 0 "key menu press
key menu release
key jog press 2
key push press
expect-state confirm=2
shot wipe
key push press
expect-state confirm=0
key menu press
key menu release
key jog press 3
key push press
expect-state confirm=3
shot uninstall
key back press
expect-state confirm=0
key menu press
key menu release
key jog press 3
key push press
tap 820 548
expect-state confirm=0
expect-state screen=grid
expect-not appop"
check_ok ops_cancel "Cancel (the focused button) changes nothing" test -e "$ROOT/sd/Documents/aa/save.json" -a -e "$ROOT/sd/g80apps/aa/app.json" -a ! -e "$ROOT/mount.log"
check_ok ops_cancel "the two dialogs differ" differ "$W/ops_cancel/wipe.png" "$W/ops_cancel/uninstall.png"

run_case ops_wipe 0 "key menu press
key menu release
key jog press 2
key push press
key jog press -1
key push press
await trace appop-end aa ok
expect-state toast=Data of Alpha wiped
expect-state apps=2
wait 6000
expect-state rw:sd=0
expect-state refs:sd=0
key menu press
key menu release
key jog press 2
key push press
expect-state confirm=0
expect-state toast=Alpha has no data
key push press
await ready
expect-state open=aa"
check_ok ops_wipe "only Alpha's data went, the app stays" sh -c "test ! -e '$ROOT/sd/Documents/aa/save.json' -a -e '$ROOT/sd/g80apps/aa/app.json' -a -e '$ROOT/sd/Documents/bb/sub/deep/x'"
check_ok ops_wipe "a symlink is not followed, no trash left" sh -c "test -e '$ROOT/outside/keep' && ! ls -a '$ROOT/sd/Documents' '$ROOT/sd/g80apps' | grep -q trash"

mkops "$W/runin"; mkdir -p "$ROOT/sd/g80apps/.trash-old/x"; touch "$ROOT/sd/g80apps/.trash-old/x/y"
mkdir -p "$ROOT/sd/g80apps/.installer"; touch "$ROOT/sd/g80apps/.installer/STATE"
run_case ops_uninstall 0 "expect-state apps=2
key menu press
key menu release
key jog press 3
key push press
tap 460 548
await trace appop-end aa ok
expect-state toast=Alpha uninstalled
expect-state apps=1
expect-state problems=0
expect-state focus=bb
wait 6000
expect-state rw:sd=0"
check_ok ops_uninstall "the app went, its data and the installer's folder stay" sh -c "test ! -e '$ROOT/sd/g80apps/aa' -a -e '$ROOT/sd/Documents/aa/save.json' -a -e '$ROOT/sd/g80apps/.installer/STATE'"
check_ok ops_uninstall "an earlier run's leftover is cleared too" sh -c "! ls -a '$ROOT/sd/g80apps' | grep -q trash"

# a parked app is closed first; one that ignores quit and TERM is killed, and nothing is deleted before it is gone
mkops "$W/rparkop" ',"resident":true,"env":{"TAPP_MODE":"park,ignorequit"}'
run_case ops_parked 0 "key push press
await ready
key back press
await trace park aa
key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
expect-trace close aa its files are being deleted
expect-not appop-delete
key push press
expect-state open=none
wait 3900
expect-not appop-delete
wait 200
await trace reap aa
await trace appop-delete g80apps/aa
await trace appop-end aa ok
expect-state apps=1"

ROOT="$W/ropsro"; mkops "$ROOT"; touch "$ROOT/sd.fail_rw"
run_case ops_ro_card 0 "key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
wait 1000
expect-trace appop-end aa the card is read-only
expect-state toast=Could not uninstall Alpha
expect-state apps=2
expect-state refs:sd=0"

mkops "$W/ropsfail"; chmod 555 "$ROOT/sd/g80apps"
run_case ops_fail 0 "key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
await trace appop-end aa the helper failed
expect-state toast=Could not uninstall Alpha
expect-state apps=2"
chmod 755 "$ROOT/sd/g80apps"

# the card is pulled while the app is still closing: nothing is deleted, and the card put back is whole
mkops "$W/ropspull" ',"resident":true,"env":{"TAPP_MODE":"park,ignorequit"}'
run_case ops_pull 0 "key push press
await ready
key back press
await trace park aa
key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
check grep -v ' $ROOT/sd ' $ROOT/mounts > $ROOT/m2; cp $ROOT/mounts $ROOT/m1; cp $ROOT/m2 $ROOT/mounts
poll-mounts
expect-trace appop-gone aa
expect-state pending=0
expect-state apps=0
check cp $ROOT/m1 $ROOT/mounts
poll-mounts
expect-state apps=2
expect-not appop-delete"

# ------------------------------------------------------------------ services (spec 30 §10, launcher 1.6.0)
# mksvc <root> <id> <name> <order> [extra json] [medium]: a tapp app whose app.json declares
# "service": {"exec": "bin/svc"} (testapps/tsvc.sh)
mksvc() {
    local med="${6:-sd}"
    mkapp "$1" "$2" "$3" "$4" ",\"service\":{\"exec\":\"bin/svc\"}${5:-}" "$med"
    cp "$L/testapps/tsvc.sh" "$1/$med/g80apps/$2/bin/svc"; chmod 755 "$1/$med/g80apps/$2/bin/svc"
}
# waitgrep <pattern> <file>: up to 5 s of real time for the line (a service writes on its own clock)
cat > "$W/waitgrep.sh" <<'EOW'
i=0; while [ $i -lt 50 ]; do grep -q -- "$1" "$2" 2>/dev/null && exit 0; sleep 0.1; i=$((i + 1)); done; exit 1
EOW
WG="sh $W/waitgrep.sh"

ROOT="$W/rsvc"; mksvc "$ROOT" aa Alpha 1; mkapp "$ROOT" bb Bravo 2
run_case svc_start 0 "expect-trace S> ready
expect-state svc:aa=wait
expect-state svc:bb=none
wait 990
expect-not svc-spawn
wait 10
expect-trace svc-spawn aa 1
expect-trace V> aa hello g80svc/1 1
expect-state svc:aa=run
check $WG 'hello g80svc/1 1' svc-aa/recv.txt
check grep -q 'run=1 svc=1 cwd=/ id=aa app=$ROOT/sd/g80apps/aa data=$ROOT/sd/Documents/aa home=$ROOT/sd/Documents/aa tmp=$W/svc_start wid=none' svc-aa/start.txt
expect-state rw:sd=0
expect-state refs:sd=0
expect-not mount remount
key jog press 2
key push press
shot settings
key back press
key jog press -1
key push press
await ready
expect-state open=bb
expect-state svc:aa=run
shell bg
shell fg
expect-state svc:aa=run
quit
expect-trace svc-stop aa launcher quit
await trace svc-reap aa exit=0"
check_ok svc_start "launcher.log names the service" grep -q "service aa found" "$ROOT/log/launcher.log"

ROOT="$W/rsvcdone"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_MODE":"done"}'
run_case svc_done 0 "wait 1000
await trace svc-reap aa exit=0
expect-trace svc-done aa
expect-state svc:aa=done
wait 120000
expect-not svc-spawn aa 2
expect-state svcruns:aa=1"

ROOT="$W/rsvccrash"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_MODE":"crash"}'
run_case svc_crash 0 "wait 1000
await trace svc-reap aa exit=3
expect-trace svc-restart aa 1
expect-state svc:aa=wait
wait 1990
expect-not svc-spawn aa 2
wait 10
expect-trace svc-spawn aa 2
await trace svc-reap aa exit=3
expect-trace svc-restart aa 2
wait 4000
await trace svc-reap aa exit=3
expect-trace svc-restart aa 3
wait 8000
await trace svc-reap aa exit=3
expect-trace svc-restart aa 4
wait 16000
await trace svc-reap aa exit=3
expect-trace svc-restart aa 5
wait 32000
expect-trace svc-spawn aa 6
await trace svc-reap aa exit=3
expect-trace svc-off aa
expect-state svc:aa=off
expect-state svcruns:aa=6
mark
wait 300000
expect-not svc-spawn
key jog press 1
key push press
shot settings
shell ping 3
expect-sent pong 3"
check_ok svc_crash "six starts, then left off" sh -c "[ \$(wc -l < $W/svc_crash/svc-aa/start.txt) -eq 6 ]"
check_ok svc_crash "the crash's stderr tail is in launcher.log" grep -q "stderr ends: boom on stderr" "$ROOT/log/launcher.log"
check_ok svc_crash "Settings shows the service left off" differ "$W/svc_start/settings.png" "$W/svc_crash/settings.png"

# Settings > Services: a row for each, BACK goes to the row it came from; no services, no row
ROOT="$W/rsvclist"; mksvc "$ROOT" s0 "Crashing one" 1 ',"env":{"TSVC_MODE":"crash"}'
for i in 1 2 3 4 5 6 7; do mksvc "$ROOT" s$i "Service $i" 2; done
run_case svc_list 0 "wait 1000
await trace svc-spawn s7
key jog press 100
key push press
key jog press 1
shot settings
key push press
expect-state screen=services
expect-state confirm=0
shot services
key jog press 100
shot scrolled
key push press
expect-state screen=services
key back press
expect-state screen=settings
shot back
key push press
expect-state screen=services
tap 50 40
expect-state screen=settings
tap 640 251
expect-state screen=services
tap 640 151
expect-state screen=services
$(printf 'key menu press\nwait 500\nkey menu release')
expect-state screen=switch
key back press
expect-state screen=services
key back press
await trace svc-reap s0 exit=3
wait 2000
await trace svc-reap s0 exit=3
wait 4000
await trace svc-reap s0 exit=3
wait 8000
await trace svc-reap s0 exit=3
wait 16000
await trace svc-reap s0 exit=3
wait 32000
await trace svc-off s0
key back press
key push press
key jog press 1
shot settings_warn
key push press
expect-state screen=services
shot services_warn"
check_ok svc_list "BACK: Settings as before, on the row Services" same "$W/svc_list/settings.png" "$W/svc_list/back.png"
check_ok svc_list "the list scrolls" differ "$W/svc_list/services.png" "$W/svc_list/scrolled.png"
check_ok svc_list "Settings shows that a service is off" differ "$W/svc_list/settings.png" "$W/svc_list/settings_warn.png"

ROOT="$W/rsvcpull"; mksvc "$ROOT" aa Alpha 1
run_case svc_pull 0 "wait 1000
expect-trace svc-spawn aa 1
check $WG hello svc-aa/recv.txt
check $MNT -u $ROOT sd
poll-mounts
expect-trace medium-gone $ROOT/sd
expect-trace svc-signal aa KILL
await trace svc-reap aa signal=9
expect-state svc:aa=none
expect-state apps=0
check $MNT $ROOT sd ro,relatime
poll-mounts
expect-trace svc-new aa
expect-trace svc-spawn aa 1
expect-state svc:aa=run"

ROOT="$W/rsvcopen"; mksvc "$ROOT" cp CarPlay 1 ',"resident":true,"env":{"TSVC_SEND":"open"}'
run_case svc_open 0 "expect-state open=none
wait 1000
await trace V< cp open
expect-trace V> cp ok opened
await trace spawn cp
expect-trace A> cp hello g80app/1 en 1280 627
await ready
expect-state screen=app
expect-state open=cp
expect-not S> want-fg
expect-not A> cp bg"

ROOT="$W/rsvcbusy"; mksvc "$ROOT" cp CarPlay 1 ',"env":{"TSVC_SEND":"open"}'; mkapp "$ROOT" bb Bravo 2
run_case svc_open_busy 0 "key push press
await ready
expect-state open=bb
wait 1000
await trace V> cp busy app bb
expect-state open=bb
expect-state screen=app"
check_ok svc_open_busy "the dropped open is logged" grep -q "service cp: open dropped: app bb" "$ROOT/log/launcher.log"

# launcher 1.11.0: an app whose own service runs on (a music player) only loses its screen; "open driver" gets past a game
ROOT="$W/rsvcover"; mksvc "$ROOT" cp CarPlay 1 ',"resident":true,"env":{"TAPP_MODE":"park","TSVC_SEND":"open"}'; mksvc "$ROOT" mm Music 2 ''
run_case svc_open_over_service 0 "key jog press 1
key push press
await ready
expect-state open=mm
wait 1000
await trace spawn cp
expect-trace V> cp ok opened
await ready
expect-state open=cp
expect-state screen=app
expect-state toast=
expect-state svc:mm=run"
check_ok svc_open_over_service "the music's screen closed, said in the log" grep -q "close mm: another app opened, its service runs on" "$ROOT/log/launcher.log"
ROOT="$W/rsvcdrv"; mksvc "$ROOT" cp CarPlay 1 ',"env":{"TSVC_SEND":"open%driver"}'; mkapp "$ROOT" bb Bravo 2
run_case svc_open_driver 0 "key push press
await ready
expect-state open=bb
shell bg
wait 1000
await trace V> cp ok opened
expect-sent want-fg
expect-state open=cp"
# the app on the side: a plug-in brings it back over a music app, not over a game
ROOT="$W/rsvcside"; mksvc "$ROOT" cp CarPlay 1 ',"resident":true,"env":{"TAPP_MODE":"park","TSVC_WAIT":"go","TSVC_SEND":"open"}'; mksvc "$ROOT" mm Music 2 ''; mkapp "$ROOT" nn Nice 3
MEMINFO="$W/mem_big" run_case svc_open_side 0 "key push press
await ready
key back press
await app park
key jog press 1
key push press
await trace spawn mm
await ready
expect-state side=cp
wait 1000
await trace svc-spawn cp
check touch svc-cp/go
await trace V> cp ok unparked
expect-state open=cp
expect-state side=none
expect-state parked=0
expect-state mapped=1"
rm -rf "$ROOT/state"; MEMINFO="$W/mem_big" run_case svc_open_side_game 0 "key push press
await ready
key back press
await app park
key jog press 2
key push press
await trace spawn nn
await ready
expect-state side=cp
wait 1000
await trace svc-spawn cp
check touch svc-cp/go
await trace V> cp busy app nn
expect-state open=nn
expect-state side=cp"

ROOT="$W/rsvcset"; mksvc "$ROOT" cp CarPlay 1 ',"env":{"TSVC_SEND":"open"}'
run_case svc_open_settings 0 "key jog press 1
key push press
expect-state screen=settings
wait 1000
await trace V> cp busy screen
expect-state screen=settings
expect-state open=none"

ROOT="$W/rsvcbg"; mksvc "$ROOT" cp CarPlay 1 ',"resident":true,"env":{"TSVC_SEND":"open"}'
run_case svc_open_bg 0 "key jog press 1
key push press
expect-state screen=settings
shell bg
wait 1000
await trace V> cp ok opened
expect-sent want-fg
await trace spawn cp
expect-trace A> cp hello g80app/1 en 1280 627
expect-trace A> cp bg
expect-state screen=app
shell fg
expect-trace A> cp fg
expect-state open=cp"

ROOT="$W/rsvcpark"; mksvc "$ROOT" cp CarPlay 1 ',"resident":true,"env":{"TAPP_MODE":"park","TSVC_SEND":"open"}'
run_case svc_open_parked 0 "key push press
await ready
key back press
await app park
expect-state parked=1
expect-state screen=grid
wait 1000
await trace V< cp open
expect-trace unpark cp service
expect-trace A> cp fg
expect-trace V> cp ok unparked
expect-state parked=0
expect-state screen=app"

ROOT="$W/rsvcrw"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_SEND":"rw ro"}'
run_case svc_rw 0 "expect-state rw:sd=0
wait 1000
await trace V< aa rw
expect-trace mount remount,rw $ROOT/sd
await trace V> aa rw-ok
await trace V> aa ro-ok
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0
expect-state svcrw:aa=0"
check_ok svc_rw "mount log: rw, ro" sh -c "[ \"\$(tr '\n' ' ' < $ROOT/mount.log)\" = 'remount,rw sd remount,ro sd ' ]"

# launcher 1.17.0: rw asked while the medium is on its way back to ro: the answer waits for that, then for its own rw
ROOT="$W/rsvcrwrace"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_SEND":"rw ro rw"}'; touch "$ROOT/sd.slow_ro"
run_case svc_rw_race 0 "wait 1000
await trace V> aa ro-ok
await trace mount-done ro $ROOT/sd ok
await trace mount-done rw $ROOT/sd ok
await trace V> aa rw-ok
expect-state rw:sd=1
expect-state svcrw:aa=2"
check_ok svc_rw_race "no rw-ok before the medium is writable again" sh -c "[ \"\$(grep -oE 'mount-done r[ow]|V> aa rw-ok' $W/svc_rw_race/trace.txt | head -4 | tr '\n' ',')\" = 'mount-done rw,V> aa rw-ok,mount-done ro,mount-done rw,' ]"

ROOT="$W/rsvchold"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_SEND":"rw"}'
run_case svc_rw_hold 0 "wait 1000
await trace V> aa rw-ok
expect-state svcrw:aa=2
expect-state rw:sd=1
wait 9990
expect-not rw-revoked
wait 10
expect-trace V> aa rw-revoked
await trace mount-done ro $ROOT/sd ok
expect-state rw:sd=0
expect-state svc:aa=run"

ROOT="$W/rsvcrwfail"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_SEND":"rw"}'; touch "$ROOT/sd.fail_rw"
run_case svc_rw_fail 0 "wait 1000
await trace V> aa rw-fail
expect-state svcrw:aa=0
expect-state refs:sd=0
expect-state rw:sd=0"

ROOT="$W/rsvcquit"; mksvc "$ROOT" aa Alpha 1 ',"env":{"TSVC_MODE":"stubborn"}'
run_case svc_quit_stubborn 0 "wait 1000
check $WG hello svc-aa/recv.txt
quit"
check_ok svc_quit_stubborn "quit, TERM, KILL, exit 0" sh -c "grep -q 'svc-stop aa launcher quit' $W/svc_quit_stubborn/trace.txt &&
    grep -q 'svc-signal aa TERM' $W/svc_quit_stubborn/trace.txt && grep -q 'svc-signal aa KILL' $W/svc_quit_stubborn/trace.txt &&
    grep -q '^[0-9]* exit 0' $W/svc_quit_stubborn/trace.txt"

ROOT="$W/rsvcbad"; mksvc "$ROOT" good Good 1
mkapp "$ROOT" s1 S1 2 ',"service":"bin/tapp"'
mkapp "$ROOT" s2 S2 3 ',"service":{}'
mkapp "$ROOT" s3 S3 4 ',"service":{"exec":"bin/nope"}'
mkapp "$ROOT" s4 S4 5 ',"service":{"exec":"../s1/bin/tapp"}'
mkapp "$ROOT" s5 S5 6 ',"service":{"exec":"app.json"}'; chmod 644 "$ROOT/sd/g80apps/s5/app.json"
mkapp "$ROOT" s6 S6 7 ',"service":null'
run_case svc_invalid 0 "expect-state apps=2
expect-trace problem s1: service must be an object with exec
expect-trace problem s2: service exec missing
expect-trace problem s3: service exec bin/nope not found
expect-trace problem s4: service exec must be a relative path without '..'
expect-trace problem s5: service exec app.json is not executable
expect-state svc:good=wait
expect-state svc:s6=none
wait 1000
expect-trace svc-spawn good 1
expect-not svc-spawn s"

# wipe and uninstall stop the service first; after a wipe it starts again, after an uninstall it does not
ROOT="$W/rsvcops"; mksvc "$ROOT" aa Alpha 1; mkdir -p "$ROOT/sd/Documents/aa"; echo c > "$ROOT/sd/Documents/aa/config.txt"
run_case svc_ops 0 "wait 1000
expect-trace svc-spawn aa 1
key menu press
key menu release
key jog press 2
key push press
key jog press -1
key push press
expect-trace svc-stop aa its files are being deleted
await trace svc-reap aa
await trace appop-delete Documents/aa
await trace appop-end aa ok
wait 100
expect-trace svc-spawn aa 2
key menu press
key menu release
key jog press 3
key push press
key jog press -1
key push press
await trace svc-reap aa
await trace appop-delete g80apps/aa
await trace appop-end aa ok
wait 60000
expect-not svc-spawn
expect-state svc:aa=none
expect-state apps=0"

# ------------------------------------------------------------------ the car's sound (spec 30 §11, launcher 1.11.0)
# aa and bb play, cc speaks; say.sh <id> <line> makes a service say a line (testapps/tsvc_say.py)
cat > "$W/say.sh" <<'EOW'
d="svc-$1"; n=1; while [ -e "$d/c$n" ] || [ -e "$d/d$n" ]; do n=$((n + 1)); done; echo "$2" > "$d/t"; mv "$d/t" "$d/c$n"
EOW
SAY="sh $W/say.sh"
mksay() { mksvc "$ROOT" "$1" "$2" "$3"; cp "$L/testapps/tsvc_say.py" "$ROOT/sd/g80apps/$1/bin/svc"; }
if command -v python3 >/dev/null; then
ROOT="$W/raudio"; mksay aa Alpha 1; mksay bb Bravo 2; mksay cc Charlie 3
run_case audio_free 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
expect-state music=aa:on
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY aa 'audio done music end'
await trace V< aa audio done music end
expect-state music=-:free
check $SAY bb 'audio want music auto'
await trace V< bb audio want music auto
await trace V> bb audio yes music
expect-state music=bb:on
check grep -qx 1 svc-aa/env.txt"
run_case audio_driver_takes 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music auto'
await trace V< aa audio want music auto
await trace V> aa audio yes music
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
await trace V> aa audio stop music bb
expect-state music=aa:stopping
expect-not V> bb audio yes
check $SAY aa 'audio done music'
await trace V< aa audio done music
await trace V> bb audio yes music
expect-state music=bb:on"
run_case audio_auto_refused 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio want music auto'
await trace V< bb audio want music auto
await trace V> bb audio no music busy
expect-not V> aa audio stop
expect-state music=aa:on
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY bb 'audio want music auto'
await trace V< bb audio want music auto
await trace V> bb audio no music busy"
run_case audio_newest_waits 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
await trace V> aa audio stop music bb
check $SAY cc 'audio want music driver'
await trace V< cc audio want music driver
await trace V> bb audio no music taken
check $SAY bb 'audio want music auto'
await trace V< bb audio want music auto
await trace V> bb audio no music busy
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> cc audio no music taken
check $SAY aa 'audio done music'
await trace V< aa audio done music
await trace V> aa audio yes music
expect-state music=aa:on"
run_case audio_withdrawn 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
await trace V> aa audio stop music bb
check $SAY bb 'audio done music'
await trace V< bb audio done music
check $SAY aa 'audio done music'
await trace V< aa audio done music
expect-state music=-:free
expect-not audio yes music"
run_case audio_speech 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
expect-state music=aa:holding
expect-state voice=cc:wait
expect-not V> cc audio yes
check $SAY aa 'audio held'
await trace V< aa audio held
await trace V> cc audio yes speech other
expect-state music=aa:held
expect-state voice=cc:speech
check $SAY bb 'audio want speech'
await trace V< bb audio want speech
await trace V> bb audio no speech busy
check $SAY bb 'audio want talk'
await trace V< bb audio want talk
await trace V> bb audio no talk busy
wait 5000
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
await trace V> aa audio go
expect-state music=aa:on
expect-state voice=-:free
check $SAY aa 'audio held'
await trace V< aa audio held
expect-state music=aa:on"
run_case audio_speech_own 0 "wait 1000
await trace svc-spawn cc
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> cc audio yes speech own
check $SAY cc 'audio want talk'
await trace V< cc audio want talk
await trace V> cc audio yes talk own
wait 200000
expect-state voice=cc:talk
check $SAY cc 'audio done voice car'
await trace V< cc audio done voice car
expect-state voice=-:free"
run_case audio_same_app_talk 0 "wait 1000
await trace svc-spawn cc
check $SAY cc 'audio want music driver'
await trace V< cc audio want music driver
await trace V> cc audio yes music
check $SAY cc 'audio want talk'
await trace V< cc audio want talk
await trace V> cc audio yes talk own
expect-not V> cc audio hold
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio no music voice
expect-state music=cc:on
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
expect-state music=cc:on
expect-not V> cc audio go"
run_case audio_no_music_in_voice 0 "wait 1000
await trace svc-spawn cc
check $SAY cc 'audio want talk'
await trace V< cc audio want talk
await trace V> cc audio yes talk own
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio no music voice
check $SAY bb 'audio want music auto'
await trace V< bb audio want music auto
await trace V> bb audio no music voice
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music"
run_case audio_held_timeout 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
wait 999
expect-not V> cc audio yes
wait 1
await trace V> cc audio yes speech other
expect-state music=aa:held"
run_case audio_voice_over_quickly 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
await trace V> aa audio go
check $SAY aa 'audio held'
await trace V< aa audio held
expect-state music=aa:on
expect-not V> cc audio yes"
run_case audio_stop_kill 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
await trace V> aa audio stop music bb
wait 2999
expect-not svc-signal
wait 1
expect-trace svc-signal aa KILL
await trace svc-reap aa signal=9
expect-not V> bb audio yes
wait 1000
await trace V> bb audio yes music
expect-state music=bb:on
wait 2000
expect-trace svc-spawn aa 2"
run_case audio_crash_music 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY aa 'audio held'
await trace V< aa audio held
await trace V> cc audio yes speech other
check sh -c 'kill -9 \$(cat svc-aa/pid.txt)'
await trace V> cc audio yes speech own
await trace svc-reap aa signal=9
expect-state music=-:free
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
expect-not V> bb audio yes
wait 1000
await trace V> bb audio yes music"
run_case audio_crash_voice 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want talk'
await trace V< cc audio want talk
await trace V> aa audio hold
check $SAY aa 'audio held'
await trace V< aa audio held
await trace V> cc audio yes talk other
check sh -c 'kill -9 \$(cat svc-cc/pid.txt)'
await trace svc-reap cc signal=9
wait 999
expect-not V> aa audio go
wait 1
await trace V> aa audio go
expect-state music=aa:on"
run_case audio_music_ends_in_voice 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY aa 'audio done music car'
await trace V< aa audio done music car
await trace V> cc audio yes speech own
check $SAY cc 'audio done voice'
await trace V< cc audio done voice
expect-not V> aa audio go
expect-state music=-:free"
run_case audio_voice_during_handover 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio want music driver'
await trace V< bb audio want music driver
await trace V> aa audio stop music bb
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
expect-not V> cc audio yes
check $SAY aa 'audio done music'
await trace V< aa audio done music
await trace V> cc audio yes speech own
await trace V> bb audio no music voice"
run_case audio_lines_cross 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio held'
await trace V< aa audio held
check $SAY aa 'audio done music'
await trace V< aa audio done music
check $SAY aa 'audio done voice'
await trace V< aa audio done voice
expect-state music=-:free
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY bb 'audio done music'
await trace V< bb audio done music
check $SAY bb 'audio done voice'
await trace V< bb audio done voice
check $SAY bb 'audio held'
await trace V< bb audio held
expect-state music=aa:on
expect-state voice=-:free"
run_case audio_eof_holding 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY aa EOF
await trace svc-eof aa
expect-not svc-signal
wait 1000
expect-trace svc-signal aa KILL
await trace svc-reap aa signal=9
expect-state music=-:free
check $SAY bb EOF
await trace svc-eof bb
wait 5000
expect-not svc-signal bb"
run_case audio_speech_90s 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY aa 'audio held'
await trace V< aa audio held
await trace V> cc audio yes speech other
wait 89000
expect-state voice=cc:speech
wait 1000
await trace V> aa audio go
expect-state voice=-:free"
run_case audio_unknown 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want everything'
await trace V< aa audio want everything
expect-state music=-:free
expect-state voice=-:free"
check_ok audio_unknown "said in the log" grep -q "service aa: unknown line: audio want everything" "$ROOT/log/launcher.log"
run_case audio_pull 0 "wait 1000
await trace svc-spawn cc
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
await trace V> aa audio yes music
check $SAY cc 'audio want speech'
await trace V< cc audio want speech
await trace V> aa audio hold
check $SAY aa 'audio held'
await trace V< aa audio held
await trace V> cc audio yes speech other
check grep -v ' $ROOT/sd ' $ROOT/mounts > $ROOT/m2; cp $ROOT/mounts $ROOT/m1; cp $ROOT/m2 $ROOT/mounts
poll-mounts
sleep 500
expect-state svc:aa=none
expect-state svc:cc=none
expect-state music=-:free
expect-state voice=-:free
check cp $ROOT/m1 $ROOT/mounts
poll-mounts
await trace svc-spawn cc 1
check $SAY aa 'audio want music driver'
await trace V< aa audio want music driver
expect-not V> aa audio yes
wait 1000
await trace V> aa audio yes music"
else
    echo "skip audio (no python3)"
fi

# the real CarPlay folder (build/carplay, if built): its app.json passes with the service, and the
# service (cp_service.py, both options 0 by default) exits 0 at once and is not restarted
if [ -f "$REPO/build/carplay/app.json" ] && command -v python3 >/dev/null; then
    ROOT="$W/rsvccp"; mkdir -p "$ROOT/sd/g80apps"; cp -R "$REPO/build/carplay" "$ROOT/sd/g80apps/carplay"
    CP_PYTHON=python3 run_case svc_carplay 0 "expect-state apps=1
expect-state problems=0
expect-state svc:carplay=wait
wait 1000
expect-trace svc-spawn carplay 1
await trace svc-reap carplay exit=0
expect-trace svc-done carplay
wait 60000
expect-not svc-spawn carplay 2
expect-state rw:sd=0"
    check_ok svc_carplay "nothing written to the card with both options 0" test ! -e "$ROOT/sd/Documents/carplay/service.log"
else
    echo "skip svc_carplay (build/carplay not built)"
fi

# ------------------------------------------------------------------ SEEK and the wheel's other buttons (spec 30 §12, launcher 1.13.0)
# aa and bb play and take SEEK, cc plays and does not, dd wants the voice button; "say.sh KEYS <line>" = the button helper
# (it runs as long as the launcher). The setting "SEEK controls app music" (launcher 1.18.0) is on by default (1.21.0): seekmode sets it for a case
seekmode() { mkdir -p "$ROOT/state"; printf '{"focus": "aa", "seek_to_apps": %s}\n' "$1" > "$ROOT/state/launcher.json"; }
# the row in Settings, from the grid: down to the last one, and up again
SEEKROW="key jog press 100
key push press
key jog press 100
key jog press -1"
if command -v python3 >/dev/null; then
check_ok keys_buttons "what each button does (--keys --sim)" python3 "$L/testapps/test_keydev.py" "$B/g80launcher"
ROOT="$W/rkeys"; mksay aa Alpha 1; mksay bb Bravo 2; mksay cc Charlie 3; mksay dd Delta 4
for i in aa bb; do
    sed 's|"exec":"bin/svc"|"exec":"bin/svc","keys":["later","seek"]|' "$ROOT/sd/g80apps/$i/app.json" > "$W/aj"; mv "$W/aj" "$ROOT/sd/g80apps/$i/app.json"
done
export G80_KEYS_CMD="exec python3 $L/testapps/tkeys.py"
seekmode true
run_case keys_seek 0 "expect-state seekapps=1
await trace K> menu 1
wait 1000
await trace svc-spawn dd
expect-state keys=ready:-
check $SAY aa 'audio want music driver'
await trace V> aa audio yes music
await trace K> media 1
check $SAY KEYS 'next 1'
await trace V> aa audio key next 1
check $SAY KEYS 'next 0'
await trace V> aa audio key next 0
check $SAY bb 'audio want music driver'
await trace V> aa audio stop music bb
check $SAY KEYS 'prev 1'
await trace V> bb audio key prev 1
check $SAY aa 'audio done music'
await trace V> bb audio yes music
check $SAY KEYS 'prev 0'
await trace V> bb audio key prev 0
expect-not V> aa audio key prev
check $SAY cc 'audio want speech'
await trace V> bb audio hold
check $SAY KEYS 'next 1'
await trace V> bb audio key next 1
check $SAY bb 'audio done music'
await trace V< bb audio done music
await trace K> media 0
check $SAY KEYS 'next 0'
await trace V> bb audio key next 0
wait 60000
expect-not K> quit
expect-state keys=ready:-"
run_case keys_not_for_all 0 "wait 1000
await trace svc-spawn dd
check $SAY cc 'audio want music driver'
await trace V> cc audio yes music
wait 1000
key seek+ press
key seek+ release
expect-not V> cc audio key
expect-not K> media 1"
run_case keys_shell 0 "wait 1000
await trace svc-spawn dd
key seek+ press
expect-not audio key
check $SAY aa 'audio want music driver'
await trace V> aa audio yes music
key seek- press
expect-trace V> aa audio key prev 1
key seek- release
expect-trace V> aa audio key prev 0"
run_case keys_voice 0 "await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY dd 'keys on 400'
await trace K> holdms 400
await trace V> dd keys ready
expect-state keys=ready:dd
check $SAY dd 'keys voice 1'
await trace K> voice 1
expect-not K> media 1
check $SAY KEYS hold
await trace V> dd keys hold
check $SAY KEYS up
await trace V> dd keys up
check $SAY aa 'keys on'
await trace V> aa keys no busy
check $SAY aa 'keys voice 0'
await trace V< aa keys voice 0
expect-not K> voice 0 again
expect-state keys=ready:dd
check $SAY bb 'audio want music driver'
await trace K> media 1
check $SAY KEYS 'next 1'
await trace V> bb audio key next 1
expect-not V> dd keys next
mark
wait 7000
expect-trace K> voice 0
check $SAY dd 'keys voice 1'
await trace K> voice 1
mark
check $SAY dd 'keys off'
await trace K> voice 0
expect-state keys=ready:-
check $SAY dd 'keys nonsense'
await trace V< dd keys nonsense"
run_case keys_owner_dies 0 "await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY dd 'keys on'
await trace V> dd keys ready
check $SAY dd 'keys voice 1'
await trace K> voice 1
mark
check $SAY dd 'EXIT 3'
await trace svc-reap dd
expect-state keys=ready:-
sleep 100"
# its socket closes and its process ends in either order: the buttons go back once, with the first of the two
check_ok keys_owner_dies "the helper gives the buttons back, once" sh -c "sed '1,/EXIT 3/d' '$W/keys_owner_dies/trace.txt' | grep -c 'K> voice 0' | grep -qx 1"
run_case keys_helper_dies 0 "await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY aa 'audio want music driver'
await trace K> media 1
check $SAY dd 'keys on'
await trace V> dd keys ready
mark
check $SAY KEYS 'EXIT 4'
await trace keys-end
expect-trace V> dd keys lost
expect-state keys=off:dd
check $SAY dd 'keys on 400'
await trace V< dd keys on 400
check $SAY dd 'keys voice 1'
await trace V< dd keys voice 1
wait 1000
expect-not keys-spawn
wait 1500
expect-trace keys-spawn
await trace K< ready
await trace V> dd keys ready
await trace K> holdms 400
await trace K> voice 1
await trace K> media 1
expect-state keys=ready:dd
check $SAY KEYS hold
await trace V> dd keys hold"
export KEYS_MODE=busy
run_case keys_busy 0 "wait 1000
await trace svc-spawn dd
check $SAY dd 'keys on'
await trace V> dd keys lost
expect-state keys=off:dd
wait 4000
mark
check $SAY dd 'keys on'
await trace V< dd keys on
wait 5000
expect-not keys-spawn
wait 60000
expect-trace keys-spawn"
unset KEYS_MODE

# off: SEEK is the car's, whatever the apps do; an app that asks for the other buttons gets them
OFF="expect-state seekapps=0
await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY aa 'audio want music driver'
await trace V> aa audio yes music
wait 10000
key seek+ press
key seek+ release
key seek- press
key seek- release
check $SAY dd 'keys on 400'
await trace V> dd keys ready
check $SAY dd 'keys voice 1'
await trace K> voice 1
check $SAY KEYS hold
await trace V> dd keys hold
check $SAY KEYS up
await trace V> dd keys up
wait 60000
expect-not K> quit
expect-state keys=ready:dd"
seekmode false; run_case keys_off 0 "$OFF"
check_ok keys_off "no SEEK for the app, nobody refused" sh -c '! grep -qE "V> .. (audio key|keys no)|K> media 1" "$1"' _ "$W/keys_off/trace.txt"
# on is the default (1.21.0), also after a file that is damaged or older: 1.18 wrote "seek_apps": false without being asked
ON="expect-state seekapps=1
await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY aa 'audio want music driver'
await trace V> aa audio yes music
await trace K> media 1
check $SAY KEYS 'next 1'
await trace V> aa audio key next 1"
rm -rf "$ROOT/state"; run_case keys_on_default 0 "$ON"
n=0
for t in '{"focus": "aa", "seek_to_apps": fal' '{"focus": "aa", "seek_to_apps": "false"}' '{"focus": "aa", "seek_to_apps": 0}' '{"focus": "aa", "hold_menu": false}' '{"focus": "aa", "hold_menu": true, "seek_apps": false}' ''; do
    n=$((n + 1)); mkdir -p "$ROOT/state"; printf '%s' "$t" > "$ROOT/state/launcher.json"
    run_case keys_on_state$n 0 "$ON"
done
mkdir -p "$ROOT/state"; echo '{"focus": "bb", "hold_menu": false, "seek_apps": false}' > "$ROOT/state/launcher.json"
run_case keys_old_file 0 "expect-state focus=bb
expect-state seekapps=1
await trace K> menu 1
key jog press 1
key push press"
check_ok keys_old_file "written without the old keys" sh -c 'grep -q "\"focus\": \"cc\", \"seek_to_apps\": true" "$1" && ! grep -qE "hold_menu|seek_apps" "$1"' _ "$ROOT/state/launcher.json"
# with no app that has the music SEEK is the open app's, as before 1.13.0; and with music, too, while the setting is off
seekmode false; run_case keys_off_open_app 0 "wait 1000
await trace svc-spawn dd
key push press
await ready
check $SAY bb 'audio want music driver'
await trace V> bb audio yes music
key seek+ press
expect-trace A> aa key seek+ press
expect-not V> bb audio key"

# the switch in Settings: kept, and off looks different from on
rm -rf "$ROOT/state"; run_case keys_setting 0 "$SEEKROW
shot on
key push press
expect-state seekapps=0
expect-state confirm=0
shot off"
check_ok keys_setting "on looks different from off" differ "$W/keys_setting/off.png" "$W/keys_setting/on.png"
check_ok keys_setting "off kept" grep -q '"seek_to_apps": false' "$ROOT/state/launcher.json"
run_case keys_setting_kept 0 "expect-state seekapps=0
$SEEKROW
key push press
expect-state seekapps=1"
check_ok keys_setting_kept "on kept" grep -q '"seek_to_apps": true' "$ROOT/state/launcher.json"

# live, while music plays and an app has the voice button: only SEEK changes hands, the helper stays
seekmode true; run_case keys_live 0 "$SEEKROW
await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY aa 'audio want music driver'
await trace K> media 1
check $SAY dd 'keys on'
await trace V> dd keys ready
check $SAY dd 'keys voice 1'
await trace K> voice 1
check $SAY KEYS 'next 1'
await trace V> aa audio key next 1
mark
key push press
expect-state seekapps=0
await trace K> media 0
check $SAY KEYS 'next 0'
await trace V> aa audio key next 0
key seek+ press
expect-not V> aa audio key next
key push press
expect-state seekapps=1
await trace K> media 1
check $SAY KEYS 'next 1'
await trace V> aa audio key next 1
expect-state keys=ready:dd"
check_ok keys_live "one helper, nobody refused" sh -c '[ "$(grep -c keys-spawn "$1")" = 1 ] && ! sed "/ quit end of script/,\$d" "$1" | grep -qE "K> quit|V> dd keys no"' _ "$W/keys_live/trace.txt"
# buttons held down when the helper dies: their releases come, before the "lost"
seekmode true; run_case keys_dies_held 0 "await trace K> menu 1
wait 1000
await trace svc-spawn dd
check $SAY aa 'audio want music driver'
await trace K> media 1
check $SAY dd 'keys on'
await trace V> dd keys ready
check $SAY KEYS 'next 1'
await trace V> aa audio key next 1
check $SAY KEYS hold
await trace V> dd keys hold
check $SAY KEYS 'call 1'
await trace V> dd keys call 1
check $SAY KEYS 'end 1'
await trace V> dd keys end 1
check $SAY KEYS 'end 0'
await trace V> dd keys end 0
mark
check $SAY KEYS 'EXIT 4'
await trace V> aa audio key next 0
await trace V> dd keys up
await trace V> dd keys call 0
await trace V> dd keys lost"
check_ok keys_dies_held "one release for each press" sh -c '[ "$(grep -v " # " "$1" | grep -c "V> dd keys end 0")" = 1 ] && [ "$(grep -v " # " "$1" | grep -c "V> dd keys up")" = 1 ]' _ "$W/keys_dies_held/trace.txt"
unset G80_KEYS_CMD
fi

# ------------------------------------------------------------------ hold MENU: the app switcher (spec 30 §5.6, launcher 1.14.0)
HOLD='key menu press
wait 500
key menu release'
MEMINFO="$W/mem_big"
ROOT="$W/rsw"; mkapp "$ROOT" aa Alpha 1 ',"resident":true,"fullscreen":true,"env":{"TAPP_MODE":"park"}'; mkapp "$ROOT" bb Beta 2; mkapp "$ROOT" cc Gamma 3 ',"env":{"TAPP_TITLE":"Your turn"}'
fresh() { rm -rf "$ROOT/state"; }
TWO="key push press
await ready
key back press
await app park
key jog press 1
key push press
expect-trace spawn bb
await ready"
run_case switch_two 0 "$TWO
mark
key menu press
wait 499
expect-not switch-open
wait 1
expect-trace unmap bb
expect-trace A> bb bg
expect-state screen=switch
expect-state switch=aa
shot switch
key menu long
key menu release
expect-not A> bb key menu
expect-state screen=switch
key push press
expect-trace close bb switched to another app
expect-trace side-back aa
expect-trace unpark aa tile
expect-state open=aa
expect-state mapped=1
expect-state focus=aa
$HOLD
expect-state switch=bb
key push press
expect-trace park aa switched
expect-trace spawn bb
await ready
expect-state side=aa
expect-state screen=app"
check_ok switch_two "a picture of the switcher" png_ok "$W/switch_two/switch.png"
fresh; run_case switch_short 0 "$TWO
mark
key menu press
expect-not A> bb key menu
wait 200
key menu release
expect-trace A> bb key menu press
expect-trace A> bb key menu release
wait 1000
expect-state screen=app
mark
key menu press
key down press
expect-trace A> bb key menu press
expect-trace A> bb key down press
key menu release
wait 1000
expect-state screen=app
key menu press
key menu cancel
wait 1000
expect-state screen=app"
fresh; run_case switch_cancel 0 "$TWO
$HOLD
mark
key back press
expect-trace map bb
expect-trace A> bb fg
expect-state screen=app
expect-state open=bb
$HOLD
key menu press
key menu release
expect-state screen=app
$HOLD
tap 640 680
expect-state screen=app
$HOLD
tap 50 40
expect-state screen=app
$HOLD
key jog press 5
expect-state switch=bb
key push press
expect-state open=bb
expect-state screen=app
$HOLD
tap 640 350
expect-trace unpark aa tile
expect-state open=aa"
fresh; run_case switch_menu_then_hold 0 "key push press
await ready
key menu press
key menu release
expect-state screen=menu
$HOLD
expect-state screen=switch
expect-state switch=(apps)
key back press
expect-state screen=app
expect-state mapped=1"
fresh; run_case switch_grid 0 "$HOLD
expect-state screen=switch
expect-state switch=(apps)
shot one
key jog press 1
expect-state switch=(apps)
key push press
expect-state screen=grid
key push press
await ready
key back press
await app park
$HOLD
expect-state screen=switch
expect-state switch=aa
key back press
expect-state screen=grid
key jog press 2
key push press
await ready
$HOLD
expect-state switch=aa
shot title
check sh -c 'kill -9 \$(cat app-cc/pid.txt)'
await trace reap cc
expect-state screen=grid
$HOLD
expect-state switch=cc
key jog press 1
expect-state switch=cc
key jog press -1
expect-state switch=aa
key jog press -1
expect-state switch=(apps)
key jog press -1
expect-state switch=(apps)"
# the cards keep their places, whatever was used last; the chosen one is the app before
PLACES="key jog press -9
expect-state switch=(apps)
key jog press 1
expect-state switch=aa
key jog press 1
expect-state switch=bb
key jog press 1
expect-state switch=cc
key jog press 1
expect-state switch=cc"
fresh; run_case switch_places 0 "$TWO
$HOLD
key jog press -9
key push press
await trace reap bb
key jog press 1
key push press
expect-trace spawn cc
await ready
$HOLD
expect-state switch=bb
$PLACES
key jog press -2
expect-state switch=aa
key push press
expect-trace unpark aa tile
$HOLD
expect-state switch=cc
$PLACES
key push press
expect-trace spawn cc
await ready
$HOLD
expect-state switch=aa
$PLACES"
# "Apps Launcher": leaves a resident app parked, closes another one; from the grid it is the grid
fresh; run_case switch_to_grid 0 "$TWO
$HOLD
key jog press -9
mark
key push press
expect-trace close bb switched to Apps Launcher
expect-state screen=grid
expect-state focus=bb
expect-trace side-back aa
expect-state parked=1
key jog press -1
key push press
expect-trace unpark aa tile
expect-state open=aa
expect-state screen=app
$HOLD
expect-state switch=bb
mark
tap 330 350
expect-trace park aa switched to Apps Launcher
expect-state screen=grid
expect-state open=aa
expect-state parked=1
$HOLD
expect-state switch=aa
key jog press -1
key push press
expect-state screen=grid
expect-state parked=1"
fresh; run_case switch_home 0 "$TWO
$HOLD
shell bg
expect-state screen=app
mark
shell fg
expect-trace A> bb fg
expect-state mapped=1
key menu press
shell bg
shell fg
wait 1000
expect-state screen=app
key menu press
key menu release
expect-trace A> bb key menu press"
fresh; run_case switch_deaf 0 "$TWO
key menu press
wait 600
expect-state screen=switch
key menu press
expect-state screen=app
mark
key menu press
expect-trace A> bb key menu press
wait 1000
expect-state screen=app"
cp "$W/mem_big" "$W/mem_now"; fresh; MEMINFO="$W/mem_now" run_case switch_memory 0 "$TWO
key back press
$HOLD
check cp $W/mem_ok $W/mem_now
shell bg
shell fg
expect-state screen=app
check sed -i.bak s/40000/1000/ $W/mem_now
check sed -i.bak s/20480/1000/ $W/mem_now
$HOLD
key push press
expect-trace unpark aa tile
$HOLD
expect-state switch=bb
key push press
expect-state toast=Not enough memory for Beta
expect-state screen=switch
expect-state open=aa
key back press
expect-state screen=app"
fresh; run_case switch_card_pulled 0 "$TWO
$HOLD
check sh -c 'grep -v \" $ROOT/sd \" $ROOT/mounts > $ROOT/mounts.new; cp $ROOT/mounts $ROOT/mounts.was; mv $ROOT/mounts.new $ROOT/mounts'
poll-mounts
expect-state open=none
expect-state screen=grid
key push press
wait 1000"
[ -f "$ROOT/mounts.was" ] && mv "$ROOT/mounts.was" "$ROOT/mounts"
# more cards than fit: the launcher's is the first of the row, not always on the screen; a tap hits what is drawn
SWR="$ROOT"; ROOT="$W/rswm"; many=""
for i in 1 2 3 4 5 6; do mkapp "$ROOT" a$i "App $i" $i; many="$many
key push press
await ready
$HOLD
key jog press -20
key push press
await trace reap a$i
key jog press 1"; done
run_case switch_many 0 "$many
$HOLD
expect-state switch=a6
shot end
tap 180 350
expect-state open=a3
await ready
$HOLD
key jog press -9
expect-state switch=(apps)
shot start
tap 180 350
expect-state screen=grid"
check_ok switch_many "the row scrolls" differ "$W/switch_many/end.png" "$W/switch_many/start.png"
ROOT="$SWR"
# on the car's own screens the button helper tells the hold: it runs from the start, always
if command -v python3 >/dev/null; then
export G80_KEYS_CMD="exec python3 $L/testapps/tkeys.py"
SAYK="sh $W/say.sh KEYS"
fresh; run_case switch_helper 0 "await trace K> menu 1
expect-state keys=ready:-
wait 120000
expect-state keys=ready:-
expect-not K> quit
check $SAYK 'EXIT 4'
await trace keys-end
expect-state keys=off:-
wait 2500
expect-trace keys-spawn
await trace K> menu 1"
fresh
run_case switch_from_car 0 "await trace K> menu 1
$TWO
shell bg
wait 1000
mark
check $SAYK 'menu hold'
await trace switch-open
expect-state screen=switch
expect-state switch=bb
expect-sent want-fg
shell fg
expect-not A> bb fg
expect-sent drawn
key back press
expect-sent back
expect-state screen=switch
expect-not A> bb fg
shell bg
expect-state screen=app
expect-not A> bb fg
check $SAYK 'menu hold'
await trace switch-open
shell fg
key jog press -1
key push press
expect-trace unpark aa tile
expect-trace A> aa fg
shell bg
check $SAYK 'menu hold'
await trace switch-open
wait 3000
expect-state screen=app
check $SAYK 'menu hold'
await trace switch-open
shell fg
key back press
wait 1000
expect-state screen=app
expect-state mapped=1
check $SAYK 'menu hold'
await trace switch-open
expect-state screen=switch"
# nothing opened yet: Apps comes to the front with the one card; and that card over an open app
fresh; run_case switch_car_grid 0 "await trace K> menu 1
shell bg
mark
check $SAYK 'menu hold'
await trace switch-open
expect-state switch=(apps)
expect-sent want-fg
shell fg
key push press
expect-state screen=grid
expect-not S> back
$TWO
shell bg
check $SAYK 'menu hold'
await trace switch-open
shell fg
expect-state switch=bb
key jog press -9
mark
key push press
expect-trace close bb switched to Apps Launcher
expect-state screen=grid
expect-not S> back"
unset G80_KEYS_CMD
fi
unset MEMINFO

# ------------------------------------------------------------------ the car's Bluetooth (spec 30 §13, launcher 1.16.0)
# aa may use it, bb does not say so; the real helper on a stand-in module (emulator/bt_sim.py) with a stand-in phone app.
if command -v python3 >/dev/null; then
if [ -z "$FILTER" ] || [[ bt_helper == *"$FILTER"* ]]; then check_ok bt_helper "the helper on its own (--bt)" python3 "$L/testapps/test_btdev.py" "$B/g80launcher"; fi
ROOT="$W/rbt"; mkapp "$ROOT" aa Alpha 1 ',"bluetooth":true'; mkapp "$ROOT" bb Bravo 2
for i in aa bb; do cp "$L/testapps/tsvc_say.py" "$ROOT/sd/g80apps/$i/bin/tapp"; done
sed 's|d="svc-|d="app-|' "$W/say.sh" > "$W/asay.sh"; ASAY="sh $W/asay.sh"; OBD=00197D0A1B2C
# bt_case <name> <script>: with a module of its own; afterwards the phone app must run and no helper be left
bt_case() {
    if [ -n "$FILTER" ] && [[ "$1" != *"$FILTER"* ]]; then return; fi
    local d="$W/$1.mod" u p sim; mkdir -p "$d"
    python3 "$REPO/emulator/bt_sim.py" "$d" echo & sim=$!
    for _ in $(seq 100); do [ -f "$d/uart" ] && break; sleep 0.05; done
    read -r u p < "$d/uart"
    G80_BT_CMD="exec '$B/g80launcher' --bt --uart $u --phone $p" run_case "$1" 0 "$2"
    sleep 0.6
    check_ok "$1" "the phone app runs afterwards" bash -c 'case "$(ps -o state= -p "$1")" in [SRI]*) ! pgrep -f -- "--bt --uart $2 " >/dev/null ;; *) false ;; esac' _ "$p" "$u"
    check_ok "$1" "it lost nothing it should have, and no other link was touched" bash -c '! grep -q "!!" "$1/log" && ! grep -q SPRX "$1/stolen" 2>/dev/null' _ "$d"
    kill $sim; wait $sim 2>/dev/null
}
bt_case bt_session "key push press
await trace A> aa parked
shot before
check $ASAY aa 'bt on'
await trace A> aa bt ready
expect-state bt=ready
shot paused
check $ASAY aa 'bt search 20'
await trace A> aa bt found $OBD 001F00 OBDII
await trace A> aa bt done search ok
wait 2000
expect-trace B> hb
check $ASAY aa 'bt pair $OBD auto'
await trace A> aa bt done pair ok
check $ASAY aa 'bt connect $OBD'
await trace A> aa bt done connect ok /tmp/g80bt.
mark
bg
expect-trace A> aa bg
expect-trace B> quit
await trace A> aa bt gone screen
await trace bt-end
expect-state bt=off
fg
expect-trace A> aa fg
check $ASAY aa 'bt paired'
await trace A> aa bt done paired off
check $ASAY aa 'bt on'
await trace A> aa bt ready
check $ASAY aa 'bt off'
check $ASAY aa 'bt on'
await trace A> aa bt gone off
await trace A> aa bt ready
check $ASAY aa 'bt dance'
await trace A< aa bt dance
expect-not B> dance
mark
key back press
wait 200
expect-trace B> quit
await trace bt-end
expect-state bt=off"
if [ -z "$FILTER" ] || [[ bt_session == *"$FILTER"* ]]; then
    check_ok bt_session "the header says that the phone is paused" differ "$W/bt_session/before.png" "$W/bt_session/paused.png"; fi
bt_case bt_covered "key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt ready
check $ASAY aa 'notice Something to read'
await trace A> aa bg
wait 10000
key push press
expect-trace A> aa fg
wait 9000
expect-not B> quit
expect-state bt=ready
check $ASAY aa 'notice Something more'
await trace A> aa bg
wait 14000
expect-not B> quit
wait 1500
expect-trace B> quit
await trace A> aa bt gone screen"
bt_case bt_app_dies "key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt ready
check $ASAY aa 'EXIT 3'
await trace B> quit
await trace bt-end"
bt_case bt_helper_killed "key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt ready
check pkill -KILL -f -- \"--bt --uart \$(cut -d' ' -f1 $W/bt_helper_killed.mod/uart)\"
await trace A> aa bt gone error
await trace bt-end
expect-state bt=off"
bt_case bt_launcher_ends "key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt ready"
run_case bt_refused 0 "key jog press 1
key push press
await trace A> bb parked
check $ASAY bb 'bt on'
await trace A> bb bt no manifest
check $ASAY bb 'bt search 20'
await trace A> bb bt done search off
check $ASAY bb 'bt off'
await trace A> bb bt gone off
key back press
wait 200
key jog press -1
key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt no device
expect-state bt=off"
ROOT="$W/rbt3"; mkapp "$ROOT" aa Alpha 1 ',"bluetooth":"phone"'
cp "$L/testapps/tsvc_say.py" "$ROOT/sd/g80apps/aa/bin/tapp"
bt_case bt_phone "key push press
await trace A> aa parked
check $ASAY aa 'bt on'
await trace A> aa bt ready
check $ASAY aa 'bt paired'
await trace A> aa bt device A4C3F0112233
await trace A> aa bt done paired ok 1"
ROOT="$W/rbt2"; mkapp "$ROOT" aa Alpha 1 ',"bluetooth":"yes"'
run_case bt_manifest 0 "expect-state apps=0"
fi

# ------------------------------------------------------------------ the real SDK demo app (if built)
DEMO="$REPO/build/host/sdk/demo"
if [ -x "$DEMO" ]; then
    ROOT="$W/rdemo"; mkdir -p "$ROOT/sd/g80apps/demo/bin"; cp "$DEMO" "$ROOT/sd/g80apps/demo/bin/demo"
    printf '{"id":"demo","name":"SDK Demo","exec":"bin/demo","protocol":"g80app/1"}\n' > "$ROOT/sd/g80apps/demo/app.json"
    run_case sdk_demo 0 "key push press
await ready
expect-trace map demo
wait 10000
await app pong 1
key jog press 1
key back press
await app back-
shell quit"
    check_ok sdk_demo "demo drew into its headless dir" test -s "$W/sdk_demo/app-demo/proto.txt"
else
    echo "skip sdk_demo (build/host/sdk/demo not built)"
fi

# ------------------------------------------------------------------ script errors are reported
ROOT="$W/r0"
run_case script_error 2 "frobnicate"
run_case expect_failure 3 "expect-state screen=settings"

echo
echo "launcher tests: $pass passed, $fail failed"
[ "$fail" = 0 ] || { printf '  failed: %s\n' "${failed[@]}"; exit 1; }
exit 0
