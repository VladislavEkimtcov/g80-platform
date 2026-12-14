#!/bin/sh
# guest, root: restart AppNavi with the command line and environment UISM gave it (docs/43 4.1e)
P=$(pidof AppNavi)
if [ -n "$P" ]; then
  tr "\0" " " < /proc/$P/cmdline > /tmp/navi_cmd; tr "\0" "\n" < /proc/$P/environ > /tmp/navi_env
  sed -n "s/^DBUS_SESSION_BUS_ADDRESS=//p" /tmp/navi_env > /tmp/navi_bus
fi
cat > /tmp/navi_launch.sh <<'XX'
#!/bin/sh
while IFS= read -r l; do case "$l" in PWD=*|OLDPWD=*|SHLVL=*|_=*|"") ;; *) export "$l" ;; esac; done < /tmp/navi_env
cd /navi/Bin
exec $(cat /tmp/navi_cmd)
XX
chmod 755 /tmp/navi_launch.sh
[ -n "$P" ] && { kill $P; sleep 3; pidof AppNavi >/dev/null && kill -9 $(pidof AppNavi); sleep 1; }
su meego -c "nohup /tmp/navi_launch.sh >/tmp/navi_run.out 2>&1 &"
sleep 3; echo "new AppNavi: $(pidof AppNavi)"
