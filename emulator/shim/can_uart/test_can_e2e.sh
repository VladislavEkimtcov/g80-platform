#!/bin/bash
# End-to-end test of the emulator's can0 stand-in (SHIMS.md R14/H15/M10, docs/41 §9) against the real
# OEM apps, on emulator instance 8 (overlay can_e2e) by default.
#
#   emulator/shim/can_uart/test_can_e2e.sh [--reuse] [--keep]
#
#   (fresh)  new overlay -> boot -> micom-rule, fixup, gl-install, gps-install -> reboot = BASELINE boot
#            (no can0: the QCAN apps must log "Error in RAW socket ioctl() call") -> can-install -> reboot
#   --reuse  reboot the existing overlay (can-install already done) and run only the CAN checks
#   --keep   leave the VM running at the end (default: g80emu stop for this instance only)
#
# Checks on the CAN boot: can0 registered before uxlaunch/UISM; up at 1 Mbit/s by the factory rc.local;
# no QCAN init errors; app sockets bound to can0; DHAVN_UcsDaemon alive; OEM frames reach can_sim;
# cansend_g80 frame reaches can_sim; injected frames (11- and 29-bit) reach a guest socket; guest
# loopback; micom_sim logs 0189 CAN-TP and never answers it. Exit 0 only if every check passes.
set -u
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
emu="$repo/emulator/g80emu"
export G80_INSTANCE=${G80_INSTANCE:-8}
[ "$G80_INSTANCE" = 3 ] && { echo "instance 3 belongs to another agent" >&2; exit 2; }
REUSE=0; KEEP=0; OVL=${CAN_E2E_OVERLAY:-can_e2e}
for a in "$@"; do case "$a" in --reuse) REUSE=1 ;; --keep) KEEP=1 ;; *) echo "unknown $a" >&2; exit 2 ;; esac; done
SD="${G80_OEM_SD_GZ:-$HOME/Downloads/NaU/oem_sd_card_backup_20261120/oem_sd_32gb_20261120.img.gz}"
RUN="${G80_EMU_DIR:-$HOME/Downloads/NaU/g80_emu}/run_$G80_INSTANCE"
[ "$G80_INSTANCE" = 1 ] && RUN="${G80_EMU_DIR:-$HOME/Downloads/NaU/g80_emu}/run"
CTL=$(( ${G80_CAN_PORT:-$((4566 + (G80_INSTANCE - 1) * 100))} + 1 ))
CS=(python3 -I "$repo/emulator/can_sim.py" --ctl-port "$CTL")

PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); printf '  \033[32mPASS\033[0m %s\n' "$1"; }
bad() { FAIL=$((FAIL+1)); printf '  \033[31mFAIL\033[0m %s\n' "$1"; [ -n "${2:-}" ] && printf '       %s\n' "$2"; return 0; }
gx()  { "$emu" exec "$1" "${2:-30}" 2>/dev/null | tr -d '\r'; }
cleanup() { [ "$KEEP" = 0 ] && "$emu" stop >/dev/null 2>&1; }
trap cleanup EXIT

sdopt=(); [ -f "$SD" ] && sdopt=(--sd "$SD") || echo "  (no OEM SD backup at $SD: booting without the map card, AppNavi will not run)"

LOGBASE=0
boot() {   # boot the overlay until the app load sequence ends (AppSettings); up to 3 tries (emulator boot flake).
    # LOGBASE = lines of log.log before this boot (PIDs repeat from boot to boot, so the log is cut there).
    local try i
    if ! gx 'echo up' 10 | grep -q up; then      # VM down (--reuse): bring it to the shell to measure the log
        "$emu" run "$OVL" ${sdopt[@]+"${sdopt[@]}"} >/dev/null 2>&1 || return 1
        "$emu" wait 600 >/dev/null 2>&1
    fi
    for try in 1 2 3; do
        LOGBASE=$(gx 'wc -l < /log_data/log/log.log' 15 | tr -dc 0-9)
        [ -n "$LOGBASE" ] || { echo "  cannot read log.log length"; return 1; }
        "$emu" stop >/dev/null 2>&1
        "$emu" run "$OVL" ${sdopt[@]+"${sdopt[@]}"} >/dev/null 2>&1 || return 1
        "$emu" wait 600 >/dev/null 2>&1
        for i in $(seq 1 100); do gx 'pidof AppSettings' 10 | grep -q '[0-9]' && { sleep 30; return 0; }; sleep 3; done
        echo "  boot try $try: AppSettings never started (emulator boot flake?), rebooting"
    done
    return 1
}
qcan_errors() {   # processes of this boot that logged a QCAN init error ("<proc>[<pid>]")
    gx "tail -n +$((LOGBASE + 1)) /log_data/log/log.log | grep -a 'QCAN.*Error in RAW socket ioctl' |
        sed -n 's/.* \\([A-Za-z_]*\\[[0-9]*\\]\\):.*/\\1/p' | sort -u" 60 | tr '\n' ' '
}

echo "== build"
bt=$(mktemp -d "${TMPDIR:-/tmp}/can_e2e.XXXXXX")
if "$here/build.sh" "$bt" >/dev/null 2>&1; then ok "g80emu_can.ko and cansend_g80 build"; else bad "build.sh failed"; exit 1; fi
rm -rf "$bt"

if [ "$REUSE" = 0 ]; then
    echo "== fresh overlay $OVL (instance $G80_INSTANCE)"
    "$emu" stop >/dev/null 2>&1; "$emu" rm "$OVL" >/dev/null 2>&1
    "$emu" new "$OVL" >/dev/null || { echo "overlay create failed"; exit 1; }
    "$emu" run "$OVL" ${sdopt[@]+"${sdopt[@]}"} >/dev/null 2>&1 || { echo "boot failed"; exit 1; }
    "$emu" wait 600 >/dev/null 2>&1
    for c in micom-rule fixup gl-install gps-install; do "$emu" "$c" >/dev/null 2>&1 || bad "g80emu $c"; done
    gx 'sync' 20 >/dev/null
    echo "== baseline boot (no can0)"
    boot || { bad "baseline boot: the apps never started"; exit 1; }
    if gx 'ip link show can0 2>&1' | grep -q 'does not exist'; then ok "baseline: no can0"; else bad "baseline: can0 exists without the shim"; fi
    base=$(qcan_errors)
    n=$(echo "$base" | wc -w | tr -d ' ')
    if [ "$n" -ge 3 ]; then ok "baseline: $n processes log 'Error in RAW socket ioctl() call' ($base)"
    else bad "baseline: expected QCAN init errors without can0, got $n" "$base"; fi
    if "$emu" can-install >/dev/null 2>&1; then ok "g80emu can-install"; else bad "g80emu can-install"; fi
    gx 'sync' 20 >/dev/null
fi

echo "== CAN boot"
mbase=$(wc -l < "$RUN/micom.log" 2>/dev/null || echo 0)
boot || { bad "CAN boot: the apps never started"; exit 1; }

d=$(gx 'dmesg | grep g80emu_can')
echo "$d" | grep -q 'registered can0' && ok "module registered can0" || bad "no 'registered can0' in dmesg" "$d"
echo "$d" | grep -q 'host link on 0000:02:0a.0' && ok "02:0a.0 bound to g80emu_can" || bad "02:0a.0 not bound" "$d"
order=$(gx 't=$(dmesg | sed -n "s/^\[ *\([0-9.]*\)\] g80emu_can: registered can0.*/\1/p" | head -1)
           for p in DHAVN_UcsDaemon uxlaunch UIStateManagerDaemon AppMediaPlayer; do pid=$(pidof $p | cut -d" " -f1)
             [ -n "$pid" ] && awk -v t="$t" -v n=$p "{s=\$22/100; printf \"%s %.2f %s\\n\", n, s, (t+0 < s) ? \"after\" : \"BEFORE\"}" /proc/$pid/stat; done
           echo "can0 $t"')
echo "$order" | sed 's/^/       /'
if echo "$order" | grep -q BEFORE; then bad "a process started before can0 existed"
elif echo "$order" | grep -q '^UIStateManagerDaemon .* after'; then ok "can0 registered before UcsDaemon, uxlaunch, UISM and AppMediaPlayer started"
else bad "could not time UISM"; fi
l=$(gx 'ip -d link show can0')
echo "$l" | grep -q 'UP' && echo "$l" | grep -q 'bitrate 1000000' && ok "can0 up at 1 Mbit/s (factory rc.local)" || bad "can0 not up at 1 Mbit/s" "$l"
e=$(qcan_errors)
[ -z "$(echo "$e" | tr -d ' ')" ] && ok "no QCAN 'Error in RAW socket ioctl()' from the running apps" || bad "QCAN init errors with can0" "$e"
nr=$(gx 'grep -c "^ *can0 .* raw" /proc/net/can/rcvlist_all' | tr -dc 0-9)
[ "${nr:-0}" -ge 3 ] && ok "$nr raw sockets of the apps receive on can0" || bad "only ${nr:-0} raw receivers on can0"
u=$(gx 'dmesg | grep "DHAVN_UcsDaemon.*segfault"; pidof DHAVN_UcsDaemon >/dev/null || echo "DHAVN_UcsDaemon not running"')
[ -z "$u" ] && ok "DHAVN_UcsDaemon alive, no segfault (no net add event after it started)" \
            || bad "DHAVN_UcsDaemon crashed or missing (net uevent for can0? udevmon.c:160)" "$u"

echo "== guest -> host"
for _ in $(seq 1 60); do c=$("${CS[@]}" --count 2>/dev/null); [ "${c:-0}" -gt 0 ] && break; sleep 2; done
st=$(printf 'status\n' | nc -w 2 127.0.0.1 "$CTL")
[ "${c:-0}" -gt 0 ] && ok "OEM app frames reach can_sim ($st)" || bad "no frame from the OEM apps in 120 s" "$st"
n=$("${CS[@]}" --count)
gx 'cansend_g80 send 7E1#0123456789ABCDEF' >/dev/null
r=$("${CS[@]}" --expect 7E1 --since "$n" --timeout 15)
[ "$r" = "7E1#0123456789ABCDEF" ] && ok "cansend_g80 frame reaches can_sim ($r)" || bad "cansend_g80 frame not at host" "$r"

echo "== host -> guest"
gx 'rm -f /tmp/cane2e.out; (cansend_g80 dump -n 2 -t 30 -f 5D7,18DAF110 > /tmp/cane2e.out 2>&1; echo "rc=$?" >> /tmp/cane2e.out) & sleep 1; echo started' >/dev/null
sleep 1
"${CS[@]}" --send 5D7 0102030405060708 >/dev/null
"${CS[@]}" --send 18DAF110#ABCD >/dev/null
for _ in $(seq 1 15); do o=$(gx 'cat /tmp/cane2e.out'); echo "$o" | grep -q 'rc=' && break; sleep 1; done
echo "$o" | grep -q 'can0 5D7#0102030405060708' && ok "injected 5D7 received by a guest socket" || bad "5D7 not received in the guest" "$o"
echo "$o" | grep -q 'can0 18DAF110#ABCD' && ok "injected 29-bit 18DAF110 received by a guest socket" || bad "18DAF110 not received" "$o"
o=$(gx 'rm -f /tmp/canlb.out; (cansend_g80 dump -n 1 -t 10 -f 7AB > /tmp/canlb.out 2>&1) & sleep 1; cansend_g80 send 7AB#C0FFEE >/dev/null; sleep 1; cat /tmp/canlb.out')
echo "$o" | grep -q '7AB#C0FFEE' && ok "guest loopback: a sent frame reaches the other local sockets" || bad "no guest loopback" "$o"

echo "== micom_sim 0189 (Layer 1)"
m=$(tail -n +"$((mbase + 1))" "$RUN/micom.log")
n189=$(echo "$m" | grep -c ' -> 0189 ')
n8189=$(echo "$m" | grep -c ' <- 8189 ')
[ "$n189" -gt 0 ] && ok "micom_sim decoded $n189 CAN-TP frames ($(echo "$m" | grep -m1 'CAN-TP tp=' | sed 's/^.*CAN-TP/CAN-TP/'))" \
    || echo "  (no 0189 frame this boot: decode not exercised)"
[ "$n8189" = 0 ] && ok "no 8189 reply sent for 0189" || bad "$n8189 replies to 0189"

echo
echo "PASS=$PASS FAIL=$FAIL"
[ "$FAIL" = 0 ] && echo "RESULT can_e2e=OK" || echo "RESULT can_e2e=FAIL"
[ "$FAIL" = 0 ]
