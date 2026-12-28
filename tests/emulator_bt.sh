#!/bin/bash
# Emulator E2E: the car's Bluetooth for the apps (launcher 1.16.0, spec 30 section 13), instance 1, with the unit's real phone app, launcher,
# shell and UISM. The emulator has no Bluetooth module, so emulator/bt_sim.py is put in its place early in the boot (SHIMS.md).
# bt_e2e_guest.py says what the helper is asked; then an SDK app (sdk/c/tests/t_bt.c) does it from its tile. About five minutes. Before it, once:
#   G80_E2E_APPS=surround tests/emulator_e2e.sh --keep E3       (it misses CarPlay, 20 Questions and Durak: fine; then g80emu stop): overlay gopro with this launcher, build/e2e/kept_card.img
#   tests/emulator_bt.sh [--keep]             --keep: the unit stays up, with the web panel on 8080 (build/e2e/bt/web.pid), also after a failure
# BT_DEVICE=<i686 program>: what sits behind the serial link (default: an echo). BT_APP=<folder of a built app>: goes onto the card, too.
# BT_PHONE=<i686 program or Python 2.6 script>: the paired phone has a serial port, and this is behind it (app.json "bluetooth": "phone").
set -u
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/.." && pwd); emu="$repo/emulator/g80emu"; export G80_INSTANCE=1
KEEP="${1:-}"; EV="$repo/build/e2e/bt"; W=http://127.0.0.1:8080; mkdir -p "$EV"; CARD="$EV/card.img"; I="$CARD@@1M"; export MTOOLS_SKIP_CHECK=1
BAD=0; ok() { echo "  PASS $*"; }; bad() { echo "  FAIL $*"; BAD=$((BAD + 1)); }
pgrep -f '^[^ ]*qemu-system-i386 -name' >/dev/null && { echo "an emulator is running already (only one at a time)" >&2; exit 2; }
curl -s -o /dev/null -m 2 "$W/" && { echo "port 8080 is taken" >&2; exit 2; }
gx() { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
until_guest() { local end=$((SECONDS + $1)); while [ $SECONDS -lt $end ]; do gx "$2 && echo GOT" 12 | grep -q '^GOT' && return 0; sleep 0.5; done; return 1; }
key() { curl -s -XPOST "$W/api/key" -d "{\"id\":\"$1\",\"action\":\"tap\"}" >/dev/null; sleep "${2:-1}"; }
jog() { curl -s -XPOST "$W/api/jog" -d "{\"dial\":\"ccp\",\"steps\":$1}" >/dev/null; sleep "${2:-1.5}"; }
tap() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"down\"}" >/dev/null; sleep 0.12; curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"up\"}" >/dev/null; }
shot() { sleep 0.5; "$emu" shot "$EV/$1.png" >/dev/null 2>&1; }
lines() { gx "wc -l < $1" | tr -dc 0-9; }
LL=/usr_data/g80/log/launcher.log; AL=/navi/Documents/tbt/app-tbt.log; WEB=
# shellcheck source=../tools/toolchain.sh
source "$repo/tools/toolchain.sh"
"$repo/build.sh" >/dev/null || exit 1
t="$repo/build/e2e/bt/tbt"; mkdir -p "$t/bin"
# shellcheck disable=SC2046
xcc -c "$repo/sdk/c/tests/t_bt.c" $("$repo/sdk/c/flags.sh" target-cflags) -o "$EV/t_bt.o" && xlink "$t/bin/tbt" "$EV/t_bt.o" "$("$repo/sdk/c/flags.sh" target-lib)" -- $("$repo/sdk/c/flags.sh" target-xlibs) >/dev/null || exit 1
echo '{"id":"tbt","name":"Bluetooth test","version":1,"exec":"bin/tbt","protocol":"g80app/1","order":-9,"bluetooth":true}' > "$t/app.json"
cp "$repo/build/e2e/kept_card.img" "$CARD" || exit 1
mmd -D s -i "$I" ::/g80apps/tbt ::/bttest 2>/dev/null
mcopy -s -o -i "$I" "$t"/* ::/g80apps/tbt/ && mcopy -o -i "$I" "$here/bt_e2e_guest.py" "$repo/emulator/bt_sim.py" ::/bttest/ || exit 1
[ -z "${BT_DEVICE:-}" ] || mcopy -o -i "$I" "$BT_DEVICE" ::/bttest/device || exit 1
[ -z "${BT_PHONE:-}" ] || mcopy -o -i "$I" "$BT_PHONE" ::/bttest/phone || exit 1
if [ -n "${BT_APP:-}" ]; then a="::/g80apps/$(basename "$BT_APP")"; mmd -D s -i "$I" "$a" 2>/dev/null; mcopy -s -o -i "$I" "$BT_APP"/* "$a/" || exit 1; fi
DEV=echo; [ -z "${BT_DEVICE:-}" ] || DEV=/tmp/btdevice        # copied below, before the first connection
[ -z "${BT_PHONE:-}" ] || DEV="$DEV phoneapp phone=/tmp/btphone"
STARTED=0
bye() { [ "$KEEP" = --keep ] && return; [ -n "$WEB" ] && kill "$WEB" 2>/dev/null; [ $STARTED = 0 ] || "$emu" stop >/dev/null 2>&1; }
trap bye EXIT
for try in 1 2 3; do
    echo "== boot, try $try"; STARTED=1; "$emu" run gopro --sd "$CARD" >/dev/null || exit 1
    "$emu" wait 600 >/dev/null 2>&1
    # the phone app ends at once without a module: the stand-in must be there before it starts (about 30 s)
    "$emu" push "$repo/emulator/bt_sim.py" /tmp/bt_sim.py >/dev/null
    gx "mkdir -p /tmp/fakebt; chmod 777 /tmp/fakebt; python /tmp/bt_sim.py /tmp/fakebt $DEV unit </dev/null >/tmp/fakebt/err 2>&1 & sleep 4; cut -d' ' -f1 /proc/uptime"
    gx "test -e /dev/ttyPCH0 && echo GOT" | grep -q GOT || { echo "the stand-in module did not start: $(gx "cat /tmp/fakebt/err")"; exit 1; }
    "$emu" micom >/dev/null 2>&1
    until_guest 240 "pidof AppSettings >/dev/null && pidof AppBtPhone >/dev/null" && break
    "$emu" stop >/dev/null 2>&1; [ $try = 3 ] && { echo "no boot"; exit 1; }
done
echo "       up after $SECONDS s"
nohup "$emu" web --port 8080 >"$EV/web.txt" 2>&1 & WEB=$!
echo $WEB > "$EV/web.pid"; sleep 2; key ccp_home      # the first key takes up to half a minute to get through; not when it matters
until_guest 60 "grep -q 'scan:.*tbt' $LL" && ok "the launcher lists the app" || { bad "not listed: $(gx "tail -5 $LL")"; exit 1; }
v=$(sed -n 's/^#define L_VERSION *"\(.*\)"$/\1/p' "$repo/core/launcher/launcher.h"); [ "$(gx "cat /usr_data/g80/launcher/VERSION")" = "$v" ] && ok "launcher $v" || bad "the unit has another launcher: $(gx "cat /usr_data/g80/launcher/VERSION")"
u0=$(gx "cut -d' ' -f1 /proc/uptime"); p0=$(gx "pidof AppBtPhone")

echo "== the helper"
gx "cp -r /navi/bttest /tmp/bttest; [ ! -f /tmp/bttest/device ] || { cp /tmp/bttest/device /tmp/btdevice; chmod 755 /tmp/btdevice; }; [ ! -f /tmp/bttest/phone ] || { cp /tmp/bttest/phone /tmp/btphone; chmod 755 /tmp/btphone; }; chmod 644 /tmp/fakebt/log; chown -R meego /tmp/bttest; su meego -c 'python /tmp/bttest/bt_e2e_guest.py 30' 2>&1" 300 | tee "$EV/guest.txt"
grep -q '^RESULT 0 failed' "$EV/guest.txt" || bad "guest test"

echo "== an app, from its tile"
apps() {        # HOME, then the Apps tile; the launcher scans the card each time it comes to the front. Slow the first time after a boot, and a second tap
                # would open what is on the grid there
    local i s; for i in 1 2 3; do key ccp_home 4; s=$(lines $LL); tap 365 240; until_guest 45 "tail -n +$((s + 1)) $LL | grep -q ' scan: '" && { sleep 1; return 0; }; done; bad "Apps does not open"; return 1; }
others() { gx "ps -eo args | grep -v service | grep -c '[/]g80apps/[a-z0-9]*/bin/'" | tr -dc 0-9; }     # an app is open: a tap came twice and hit the grid
for i in 1 2 3; do
    apps; for _ in 1 2 3 4; do [ "$(others)" = 0 ] && break; echo "       another app is open: back"; key ccp_back 2; done
    shot 0_grid; jog -12 3; key ccp_push 1        # its order puts it first
    until_guest 15 "pidof tbt >/dev/null" && break
done
until_guest 2 "pidof tbt >/dev/null" || bad "it does not start: $(gx "tail -5 $LL")"
until_guest 20 "grep -q 'got ATI' $AL" && ok "on, search, pair, connect, talk" || bad "it said: $(gx "grep bt: $AL | tail -5")"
shot 1_paused
gx "cut -d' ' -f3 /proc/$p0/stat" | grep -q '[Tt]' && ok "the phone app is held" || bad "the phone app is not held"
key ccp_home 4; shot 2_home
until_guest 6 "tail -5 $LL | grep -q 'bt: the phone app goes on (screen)'" && ok "HOME: given back" || bad "$(gx "grep bt: $LL | tail -5")"
sleep 8
[ "$(gx "pidof AppBtPhone")" = "$p0" ] && gx "cut -d' ' -f3 /proc/$p0/stat" | grep -q '[SRD]' && ok "the phone app runs, the same process" || bad "the phone app: $p0, then $(gx "pidof AppBtPhone")"
apps; until_guest 10 "grep -q 'gone screen' $AL" && ok "the app was told" || bad "the app was not told: $(gx "tail -5 $AL")"
until_guest 20 "test \$(grep -c 'got ATI' $AL) = 2" && ok "back in front: it has it again" || bad "not again: $(gx "tail -5 $AL")"
s=$(gx "wc -l < $LL" | tr -dc 0-9)
gx "kill -9 \$(pidof tbt)"
until_guest 8 "tail -n +$((s + 1)) $LL | grep -q 'the phone app goes on'" && ok "the app is killed: given back" || bad "$(gx "tail -5 $LL")"
sleep 8
[ "$(gx "pidof AppBtPhone")" = "$p0" ] && ok "the phone app runs, the same process" || bad "the phone app: $p0, then $(gx "pidof AppBtPhone")"
gx "ps -eo args | grep -c '[g]80launcher --bt'" | grep -q '^0' && ok "no helper is left" || bad "a helper is left"
u1=$(gx "cut -d' ' -f1 /proc/uptime")
python3 -c "import sys; sys.exit(not float(sys.argv[2]) > float(sys.argv[1]))" "$u0" "$u1" && ok "no restart ($u0 -> $u1 s)" || bad "the unit restarted ($u0 -> $u1)"
gx "grep -E ' bt: ' $LL | tail -12"
echo "RESULT $BAD failed, $SECONDS s"; [ $BAD = 0 ]
