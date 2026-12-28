#!/bin/bash
# Emulator E2E: SEEK goes to the app that has the music, else to the car (launcher 1.13.0, spec 30 section 12), with the real
# launcher, Xorg and UISM. keys_e2e_guest.py says what it checks. About a minute. Before it, once:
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
"$emu" exec 'python /tmp/keys_e2e_guest.py' 150 | tr -d '\r' | tee "$t/out"
gx "tail -n +$((n0 + 1)) $LL | grep -E ' keys: '"
grep -q 'RESULT .* 0 failed' "$t/out"
