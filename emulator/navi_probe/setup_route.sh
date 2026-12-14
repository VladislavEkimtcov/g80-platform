#!/bin/sh
# guest, root. usage: setup_route.sh <lat> <lon>
# Run navi_relaunch.sh once first (it saves AppNavi's command line, environment and session bus), and
# push fake_most.py + setpos.py to /tmp. Then: the stand-in MOSTManager takes com.dhavn.mostmanager.qtdbus
# (queued, then the real one is killed), the start position goes into ConfigMap.dat, AppNavi restarts.
# Then:  su meego -c "DBUS_SESSION_BUS_ADDRESS=$(cat /tmp/navi_bus) python /tmp/fake_most.py route <lat> <lon> <name> 1"
# docs/43 section 4.1e.
BUS=$(cat /tmp/navi_bus)
own() { su meego -c "DBUS_SESSION_BUS_ADDRESS=$BUS dbus-send --session --print-reply --dest=org.freedesktop.DBus /org/freedesktop/DBus org.freedesktop.DBus.GetConnectionUnixProcessID string:com.dhavn.mostmanager.qtdbus" | awk '/uint32/{print $2}'; }
pgrep -f "fake_most.py serve" >/dev/null || su meego -c "DBUS_SESSION_BUS_ADDRESS=$BUS nohup python /tmp/fake_most.py serve >/tmp/fake_most.out 2>&1 &"
sleep 3
M=$(pidof DHAVN_MOSTManager); [ -n "$M" ] && { kill -STOP $M; kill -9 $M; sleep 2; }
O=$(own); echo "name owner: $(tr '\0' ' ' < /proc/$O/cmdline | cut -c1-40)"
P=$(pidof AppNavi); [ -n "$P" ] && { kill $P; sleep 3; pidof AppNavi >/dev/null && kill -9 $(pidof AppNavi); sleep 1; }
rm -f /rw_data/data/AppNavi/UserData/NA/Route/Recent.rp2
python /tmp/setpos.py $1 $2
su meego -c "nohup /tmp/navi_launch.sh    >/tmp/navi_run.out 2>&1 &"
sleep 3; echo "new AppNavi: $(pidof AppNavi)"
