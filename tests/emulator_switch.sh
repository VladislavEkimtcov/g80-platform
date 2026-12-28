#!/bin/bash
# Emulator E2E: hold MENU = the app switcher (launcher 1.14.0, spec 30 section 5.6), inside Apps and on the car's own screens, with the
# real launcher, shell, Xorg and UISM. switch_e2e_guest.py says what it checks. About three minutes (the launcher is restarted for the setting, at most once a minute). Before it, once:
#   tests/emulator_e2e.sh --keep E3          the launcher installed, the unit running, its card in the slot
#   G80_INSTANCE=1 tests/emulator_switch.sh [card image]     (default: that run's card, build/e2e/kept_card.img; it is copied)
set -u
here=$(cd "$(dirname "$0")" && pwd); repo=$(cd "$here/.." && pwd); emu="$repo/emulator/g80emu"
export G80_INSTANCE=${G80_INSTANCE:-1}
[ "$G80_INSTANCE" = 3 ] && { echo "instance 3 belongs to another agent" >&2; exit 2; }
"$emu" status | grep -q '^running' || { echo "instance $G80_INSTANCE is not running" >&2; exit 2; }
gx() { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
LL=/usr_data/g80/log/launcher.log
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
CARD="$repo/build/e2e/switch_card.img"; cp "${1:-$repo/build/e2e/kept_card.img}" "$CARD" || exit 1
export MTOOLS_SKIP_CHECK=1; I="$CARD@@1M"
printf '#!/bin/sh\nexec sleep 3600\n' > "$t/app"
for a in swa swb; do
    printf '#!/bin/sh\nexport G80_HEADLESS=/rw_data/tmp/%s; rm -rf $G80_HEADLESS; mkdir -p $G80_HEADLESS\nexec /usr/bin/python $G80_APP_DIR/bin/say.py\n' $a > "$t/service"
    echo '{"id":"'$a'","name":"Switch '$a'","version":1,"exec":"bin/app","protocol":"none","fullscreen":true,"order":91,"service":{"exec":"bin/service"}}' > "$t/app.json"
    mmd -D s -i "$I" ::/g80apps/$a ::/g80apps/$a/bin 2>/dev/null
    mcopy -o -i "$I" "$t/app.json" ::/g80apps/$a/ && mcopy -o -i "$I" "$t/app" "$t/service" ::/g80apps/$a/bin/ &&
        mcopy -o -i "$I" "$repo/core/launcher/testapps/tsvc_say.py" ::/g80apps/$a/bin/say.py || { echo "the card image" >&2; exit 1; }
done
n0=$(gx "wc -l < $LL" | tr -dc 0-9)
"$emu" sd eject >/dev/null 2>&1; sleep 3; "$emu" sd insert "$CARD" >/dev/null 2>&1
for _ in $(seq 20); do gx "tail -n +$((n0 + 1)) $LL | grep -q 'service swb: start' && echo GOT" | grep -q GOT && break; sleep 1; done
for f in keys_e2e_guest.py switch_e2e_guest.py; do "$emu" push "$here/$f" /tmp/$f >/dev/null || exit 1; done
sleep 2
"$emu" exec 'python /tmp/switch_e2e_guest.py' 400 | tr -d '\r' | tee "$t/out"
gx "tail -n +$((n0 + 1)) $LL | grep -E ' (switcher|keys): '"
grep -q 'RESULT .* 0 failed' "$t/out"
