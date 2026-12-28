#!/bin/bash
# Emulator E2E: SEEK goes to the app that has the music, else to the car (launcher 1.13.0, spec 30 section 12), with the real
# launcher, Xorg and UISM, with the setting "SEEK controls app music" (1.18.0) off, on, and switched in Settings while music
# plays. keys_e2e_guest.py says what it checks. About eight minutes (the launcher is restarted for the setting, at most once a minute). Before it, once:
#   tests/emulator_e2e.sh --keep E3          the launcher installed, the unit running, its card in the slot
#   G80_INSTANCE=1 tests/emulator_keys.sh
set -u
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/.." && pwd); emu="$repo/emulator/g80emu"
export G80_INSTANCE=${G80_INSTANCE:-1}
[ "$G80_INSTANCE" = 3 ] && { echo "instance 3 belongs to another agent" >&2; exit 2; }
"$emu" status | grep -q '^running' || { echo "instance $G80_INSTANCE is not running" >&2; exit 2; }
gx() { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
LL=/usr_data/g80/log/launcher.log
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
CARD="$repo/build/e2e/keys_card.img"; cp "$repo/build/e2e/kept_card.img" "$CARD" || exit 1
printf '#!/bin/sh\nexec sleep 3600\n' > "$t/app"
printf '#!/bin/sh\nexport G80_HEADLESS=/rw_data/tmp/keysapp; rm -rf $G80_HEADLESS; mkdir -p $G80_HEADLESS\nexec /usr/bin/python $G80_APP_DIR/bin/say.py\n' > "$t/service"
echo '{"id":"keysapp","name":"Keys","version":1,"exec":"bin/app","protocol":"none","order":90,"service":{"exec":"bin/service","keys":["seek"]}}' > "$t/app.json"
export MTOOLS_SKIP_CHECK=1; I="$CARD@@1M"
mmd -D s -i "$I" ::/g80apps/keysapp ::/g80apps/keysapp/bin 2>/dev/null
mcopy -o -i "$I" "$t/app.json" ::/g80apps/keysapp/ && mcopy -o -i "$I" "$t/app" "$t/service" ::/g80apps/keysapp/bin/ &&
    mcopy -o -i "$I" "$repo/core/launcher/testapps/tsvc_say.py" ::/g80apps/keysapp/bin/say.py || { echo "the card image" >&2; exit 1; }
n0=$(gx "wc -l < $LL" | tr -dc 0-9)
"$emu" sd eject >/dev/null 2>&1; sleep 3; "$emu" sd insert "$CARD" >/dev/null 2>&1
for _ in $(seq 20); do gx "tail -n +$((n0 + 1)) $LL | grep -q 'service keysapp: start' && echo GOT" | grep -q GOT && break; sleep 1; done
"$emu" push "$here/keys_e2e_guest.py" /tmp/keys_e2e_guest.py >/dev/null || exit 1
sleep 2
BAD=0
"$emu" exec 'python /tmp/keys_e2e_guest.py' 420 | tr -d '\r' | tee "$t/out"
grep -q 'RESULT .* 0 failed' "$t/out" || BAD=1

echo "== the switch in Settings, live"
W=http://127.0.0.1:${G80_WEB_PORT:-8080}
if ! curl -s -o /dev/null -m 2 "$W/api/status"; then
    "$emu" web --port "${G80_WEB_PORT:-8080}" >/dev/null 2>&1 & w=$!; trap 'rm -rf "$t"; pkill -P $w; kill $w' EXIT; sleep 3
fi
key() { curl -s -XPOST "$W/api/key" -d "{\"id\":\"$1\",\"action\":\"tap\"}" >/dev/null; sleep 1; }
jog() { curl -s -XPOST "$W/api/jog" -d "{\"dial\":\"ccp\",\"steps\":$1}" >/dev/null; sleep 3; }
touch_at() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"$3\"}" >/dev/null; sleep 0.12; }
seek_row() {   # HOME, the Apps tile, the last tile = Settings, the row above the last one
    key ccp_home; sleep 2; touch_at 365 240 down; touch_at 365 240 up; sleep 4
    jog 16; key ccp_push; jog 24; jog -1
    "$emu" shot "$repo/build/e2e/keys_settings.png" >/dev/null 2>&1
}
# exec prints only when its command has ended: the guest part runs on its own there, and its file is read again and again
gx 'rm -f /tmp/live; ( python /tmp/keys_e2e_guest.py live > /tmp/live 2>&1; echo ENDED >> /tmp/live ) </dev/null >/dev/null 2>&1 &'
done=0; end=$((SECONDS + 420))
while [ $SECONDS -lt $end ]; do
    gx 'cat /tmp/live' 10 > "$t/live"
    grep -aq '^ENDED' "$t/live" && break
    n=$(grep -ac 'TURN o' "$t/live")
    if [ "$n" -gt "$done" ]; then [ "$done" = 0 ] && seek_row; key ccp_push; done=$n; fi
    sleep 0.3
done
tr -d '\r' < "$t/live"
grep -aq 'RESULT .* 0 failed' "$t/live" || BAD=1
gx "tail -n +$((n0 + 1)) $LL | grep -E ' (keys|settings): '"
[ $BAD = 0 ]
