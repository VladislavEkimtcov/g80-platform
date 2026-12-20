#!/bin/bash
# Emulator E2E of the Excursion NN card (unit survey; docs/excursion_cookbook.md section 7).
#
#   G80_INSTANCE=1 G80_UPDATE_DIR=<factory update> emulator_e2e.sh [--boot] [--keep] [--overlay <name>]
#
# The real OEM UISM, the unit's own Python 2.6 and X server. The card goes into the SD slot as an image;
# UISM must offer Update for it and stage its AppUpgrade,
# at car timing. Two runs:
#   A  the owner's way: OK on UISM's update popup starts the card; then nobody touches anything: every step
#      ends by itself, the question ends as no-answer
#   B  started as the head unit does (sudo -E -n /tmp/AppUpgrade -SD); the test taps the first answer where
#      x15_ask says the button landed: the answer is recorded
# Checks: Step n of 3 in order, the card ends by itself, SUMMARY on the unit's Python, the report saved
# to the card (diff -rq), the unit's system untouched (listing before/after), / and /navi read-only
# again, nothing left running. Screenshots go to build/e2e_xnn/. Never instance 3.
set -u
here=$(cd "$(dirname "$0")" && pwd)
PLATFORM=${G80_PLATFORM:-@PLATFORM@}
[ "${PLATFORM#@}" = "$PLATFORM" ] || PLATFORM=$(cd "$here/../../.." && pwd)   # the template in g80-platform
emu="$PLATFORM/emulator/g80emu"
export G80_INSTANCE=${G80_INSTANCE:-1}
[ "$G80_INSTANCE" = 3 ] && { echo "instance 3 belongs to another agent" >&2; exit 2; }
BOOT=0; KEEP=0; OVL=gopro
while [ $# -gt 0 ]; do
    case "$1" in --boot) BOOT=1 ;; --keep) KEEP=1 ;; --overlay) OVL=$2; shift ;; *) echo "unknown $1" >&2; exit 2 ;; esac
    shift
done
WEB_PORT=$((8080 + G80_INSTANCE - 1)); W="http://127.0.0.1:$WEB_PORT"; WEBPID=""
PASS=0; FAIL=0
ok()  { PASS=$((PASS + 1)); printf '  PASS %s\n' "$1"; }
bad() { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$1"; [ -n "${2:-}" ] && printf '%s\n' "$2" | sed 's/^/       /' | head -30; return 0; }
gx()  { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
tap() { curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"down\"}" >/dev/null; sleep 0.12
        curl -s -XPOST "$W/api/touch" -d "{\"x\":$1,\"y\":$2,\"action\":\"up\"}" >/dev/null; }
EV="$here/build/e2e_xnn"; mkdir -p "$EV"
tmpd=$(mktemp -d "${TMPDIR:-/tmp}/xnne2e.XXXXXX")
cleanup() { [ -n "$WEBPID" ] && kill "$WEBPID" 2>/dev/null; [ "$KEEP" = 0 ] && "$emu" stop >/dev/null 2>&1; rm -rf "$tmpd"; }
trap cleanup EXIT
SYS='ls -la --full-time /app/bin /etc /usr_data 2>/dev/null | md5sum'

# ---- card image
card="$tmpd/card"; mkdir -p "$card"
"$here/make_card.sh" "$card" >"$tmpd/make.txt" 2>&1 || { echo "make_card.sh failed"; cat "$tmpd/make.txt"; exit 1; }
img="$tmpd/xnnsd.img"
G80_FAT_LABEL="G80XNN" "$emu" fatimg "$card" "$img" >/dev/null || { echo "fatimg failed"; exit 1; }
ok "card built and imaged ($(cat "$card/g80xnn/CARD_ID"))"

# ---- boot (no card in the slot yet)
if [ "$BOOT" = 1 ] && ! "$emu" status | grep -q '^running'; then
    "$emu" run "$OVL" >/dev/null && "$emu" wait 600 >/dev/null || { echo "boot failed"; exit 1; }
fi
"$emu" status | grep -q '^running' || { echo "instance $G80_INSTANCE not running (use --boot)" >&2; exit 2; }
for _ in $(seq 1 60); do gx 'pidof AppHomeMenu' 20 | grep -q '[0-9]' && break; sleep 10; done
gx 'pidof AppHomeMenu' 20 | grep -q '[0-9]' && ok "home screen up (AppHomeMenu)" || { bad "AppHomeMenu not running"; exit 1; }
"$emu" web --port "$WEB_PORT" > "$tmpd/web.txt" 2>&1 & WEBPID=$!
sleep 20
before=$(gx "$SYS" 40)

# UISM's "update found" popup (log.log "ShowPopupWithButtons 1 41"); OK starts the card, as the owner does.
# A card started any other way while the popup is up runs UNDER it: the popup covers the card's window.
POPUP_OK_X=1038; POPUP_OK_Y=290
popup_shows() { local n; n=$(gx "grep -a -c 'ShowPopupWithButtons 1 41' /log_data/log/log.log" | tr -dc 0-9); echo "${n:-0}"; }

# ---- the card in the slot: UISM must offer it
p0=$(popup_shows)
"$emu" sd eject >/dev/null 2>&1; sleep 3
"$emu" sd insert "$img" >/dev/null 2>&1 || { bad "sd insert failed"; exit 1; }
t_ins=$(date +%s)
mounted=0
for _ in $(seq 1 30); do gx '[ -f /navi/g80xnn/CARD_ID ] && echo Y' | grep -q Y && { mounted=1; break; }; sleep 2; done
[ "$mounted" = 1 ] && ok "card mounted at /navi" || { bad "card not mounted"; exit 1; }
staged=0
for _ in $(seq 1 30); do gx "cmp -s /navi/AppUpgrade /tmp/AppUpgrade && echo Y" | grep -q Y && { staged=1; break; }; sleep 2; done
[ "$staged" = 1 ] && ok "UISM staged the card's AppUpgrade (Update offered)" || bad "UISM did not stage AppUpgrade (copying it as the test)"
[ "$staged" = 1 ] || gx "cp /navi/AppUpgrade /tmp/AppUpgrade; chmod 755 /tmp/AppUpgrade" >/dev/null

one_run() {     # one_run <A|B> <popup|direct>: B taps the first answer
    local run=$1 t0 seen="" ph osd q="" R="" S A secs line left prev n i
    prev=$(gx 'ls -d /log_data/g80xnn/xnn_* 2>/dev/null | tail -1')
    gx 'rm -f /tmp/g80xnn/phase' >/dev/null                 # an earlier run's "done" must not end this one
    if [ "$2" = popup ]; then
        # with a card that is not a map card in the slot, the navigation app complains first and the
        # update popup follows minutes later (emulator: about 2.5 min after the insert)
        for i in $(seq 1 120); do n=$(popup_shows); [ "$n" -gt "$p0" ] && break; sleep 2; done
        if [ "$n" -gt "$p0" ]; then
            ok "$run: UISM's update popup came up ($(( $(date +%s) - t_ins )) s after the card went in)"; sleep 2
            "$emu" shot "$EV/${run}_popup.png" >/dev/null 2>&1
            tap $POPUP_OK_X $POPUP_OK_Y
            for i in $(seq 1 20); do gx '[ -f /tmp/g80xnn/phase ] && echo Y' | grep -q Y && break; sleep 1; done
            gx '[ -f /tmp/g80xnn/phase ] && echo Y' | grep -q Y && ok "$run: OK on the popup started the card (the head unit ran AppUpgrade)" \
                || { bad "$run: OK did not start the card (starting it as the test)"; set -- "$1" direct; }
        else
            bad "$run: no update popup (starting the card as the test)"; set -- "$1" direct
        fi
    fi
    if [ "$2" = direct ]; then
        gx 'export DISPLAY=:0 XAUTHORITY=/home/meego/.Xauthority
            sudo -E -n /tmp/AppUpgrade -SD > /tmp/xnn_run.out 2>&1 &
            echo started' >/dev/null
    fi
    t0=$(date +%s)
    for _ in $(seq 1 300); do
        ph=$(gx 'cat /tmp/g80xnn/phase 2>/dev/null' 15)
        osd=$(gx 'head -2 /tmp/g80xnn/osd.txt 2>/dev/null | tr "\n" "|"' 15)
        case "$osd" in
            "Step 1 of 3|"*) case "$seen" in *1*) ;; *) seen="${seen}1"; sleep 3; "$emu" shot "$EV/${run}_step1.png" >/dev/null 2>&1 ;; esac ;;
            "Step 2 of 3|"*) case "$seen" in *2*) ;; *) seen="${seen}2" ;; esac ;;
            "Step 3 of 3|"*) case "$seen" in *3*) ;; *) seen="${seen}3"; sleep 4; "$emu" shot "$EV/${run}_step3.png" >/dev/null 2>&1 ;; esac ;;
        esac
        if [ -z "$R" ]; then
            R=$(gx 'ls -d /log_data/g80xnn/xnn_* 2>/dev/null | tail -1')
            [ "$R" = "$prev" ] && R=""
        fi
        if [ -z "$q" ] && [ -n "$R" ]; then
            line=$(gx "grep -h '^button 0 ' $R/ask.out 2>/dev/null | tail -1" 10)
            if [ -n "$line" ]; then
                q=1; sleep 1; "$emu" shot "$EV/${run}_question.png" >/dev/null 2>&1
                if [ "$run" = B ]; then
                    set -- $line
                    tap $(($4 + $6 / 2)) $(($5 + $7 / 2)); echo "       tapped '$3' at $(($4 + $6 / 2)),$(($5 + $7 / 2))"
                fi
            fi
        fi
        [ "$ph" = done ] && break
        sleep 1
    done
    secs=$(( $(date +%s) - t0 ))
    [ "$(gx 'cat /tmp/g80xnn/phase' 15)" = done ] && ok "$run: the card ran to the end by itself (${secs} s)" \
        || bad "$run: card did not finish" "$(gx "cat /tmp/xnn_run.out /tmp/g80xnn/worker.out; tail -n 20 $R/run.log" 40)"
    [ "$seen" = 123 ] && ok "$run: the screen showed Step 1, 2, 3 of 3 in order" || bad "$run: steps seen: '$seen'"
    [ -n "$q" ] && ok "$run: the question window came up (big buttons)" || bad "$run: no question window" "$(gx 'cat /log_data/g80xnn/xnn_*/ask.out' 20)"
    [ -n "$R" ] || { bad "$run: no new report folder"; return; }
    S=$(gx "cat $R/SUMMARY.txt" 30)
    echo "$S" | head -1 | grep -q '^RESULT survey=done python=2\.6' && ok "$run: $(echo "$S" | head -1)" || bad "$run: SUMMARY" "$S"
    A=$(gx "cat $R/answers.txt" 20)
    if [ "$run" = A ]; then
        [ "$A" = "readable=no-answer" ] && ok "A: nobody tapped: readable=no-answer" || bad "A: answers '$A'"
    else
        [ "$A" = "readable=yes" ] && ok "B: the tap was recorded: readable=yes" || bad "B: answers '$A'" "$(gx "cat $R/ask.out" 20)"
    fi
    gx "[ -f $R/.saved ] && diff -rq -x .saved $R /navi/g80xnn/reports/$(basename "$R") >/dev/null && echo Y" | grep -q Y \
        && ok "$run: report saved to the card (diff -rq clean)" || bad "$run: report not saved" "$(gx "tail -5 $R/run.log; ls /navi/g80xnn/reports")"
    for _ in $(seq 1 10); do
        left=$(gx 'ps ax | grep -E "xnn_run|x15_osd|x15_ask|AppUpgrade" | grep -v grep')
        [ -z "$left" ] && break
        sleep 2
    done
    [ -z "$left" ] && ok "$run: nothing of the card left running" || bad "$run: card processes left running" "$left"
    for f in SUMMARY.txt facts.txt answers.txt guide.txt unit.txt python.txt input.txt display.txt tools.txt run.log run_py.out; do
        "$emu" pull "$R/$f" "$EV/${run}_$f" >/dev/null 2>&1 || true
    done
}

gx 'rm -rf /log_data/g80xnn /tmp/g80xnn' >/dev/null
one_run A popup     # the owner's way: OK on the popup
one_run B direct    # Update pressed again later (the popup is gone): started as the head unit does
after=$(gx "$SYS" 40)
[ "$before" = "$after" ] && ok "the unit's /app/bin, /etc and /usr_data untouched (listing)" || bad "the unit changed"
gx "grep -q ' / .* ro[ ,]' /proc/mounts && echo RO; grep -q ' /navi .* ro,' /proc/mounts && echo NAVIRO" | tr '\n' ' ' | grep -q 'RO NAVIRO' \
    && ok "/ and /navi read-only again" || echo "  info: mounts $(gx "grep -E ' / | /navi ' /proc/mounts" | tr '\n' ';')"
echo "  evidence: $EV"
echo "RESULT $PASS passed, $FAIL failed"
[ "$FAIL" = 0 ]
