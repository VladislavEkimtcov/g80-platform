#!/bin/sh
# tsvc.sh — a host test service speaking g80svc/1 on fd 3 (spec 30 §10), for apps/launcher/test.sh.
#   $TSVC_MODE  run (default: wait for quit or EOF), done (exit 0 after hello), crash (exit 3 at once),
#               stubborn (ignore quit and SIGTERM: only SIGKILL ends it)
#   $TSVC_SEND  requests sent one after the other after hello, each answer recorded ("open", "rw ro", ...; % = a space)
#   $TSVC_WAIT  a file in $G80_HEADLESS that must exist before the first request
# Reports into $G80_HEADLESS: start.txt (one line per start: run number, cwd, the spec 30 variables),
# recv.txt (every line received).
d="${G80_HEADLESS:-/tmp}"
echo "run=$G80_SERVICE_RUN svc=$G80_SERVICE cwd=$(pwd) id=$G80_APP_ID app=$G80_APP_DIR data=$G80_DATA_DIR home=$HOME tmp=$TMPDIR wid=${G80_WID:-none}" >> "$d/start.txt"
if [ "$TSVC_MODE" = crash ]; then echo "boom on stderr" >&2; exit 3; fi
[ "$TSVC_MODE" = stubborn ] && trap '' TERM
IFS= read -r l <&3 && echo "$l" >> "$d/recv.txt"
[ "$TSVC_MODE" = done ] && exit 0
[ -n "$TSVC_WAIT" ] && while [ ! -e "$d/$TSVC_WAIT" ]; do sleep 0.05; done
for c in $TSVC_SEND; do
    echo "$c" | tr % ' ' >&3
    IFS= read -r l <&3 || break
    echo "$l" >> "$d/recv.txt"
done
while IFS= read -r l <&3; do
    echo "$l" >> "$d/recv.txt"
    [ "$l" = quit ] && [ "$TSVC_MODE" != stubborn ] && exit 0
done
if [ "$TSVC_MODE" = stubborn ]; then while :; do sleep 1; done; fi
exit 0
