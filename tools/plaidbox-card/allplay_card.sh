#!/bin/sh
# Behind the AllPlay card in the PlaidBox toolbox. Runs on the car as root.
# allplay_card.sh status | check | start | reconnect    Nothing here runs by itself at boot.
R=${ALLPLAY_ROOT:-}                       # only for tests
B=$R/tmp/allplay-tesla; D=$R/home/thirdparty/allplay; L=$R/tmp/allplay-card.log; K=$R/run/allplay-card.lock
WAIT=${ALLPLAY_WAIT:-21}                  # PlaidBox ends a button after 25 s
say() { echo "$*"; }
running() { pidof allplay-rootd >/dev/null 2>&1; }
showing() { ss -tn 2>/dev/null | grep ESTAB | awk '$4 ~ /:7000$/ {f=1} END {exit !f}'; }
parked() { [ "$(lv VAPI_shiftState 2>/dev/null)" = '"P"' ] && [ "$(lv VAPI_parkBrakeApplied 2>/dev/null)" = '"true"' ]; }
result() { sed -n 's/^exit=//p' "$L" 2>/dev/null | tail -n 1; }
# Prints connected, blocked, away or none for the paired phones.
phone() {
  timeout 1 dbus-send --system --print-reply --dest=org.bluez / org.freedesktop.DBus.ObjectManager.GetManagedObjects 2>/dev/null |
  awk 'function end() { if (p) P=1; if (p && b) B=1; if (p && c) C=1; p=b=c=0 }
    /object path/ {end()} /string "(Paired|Blocked|Connected)"/ {gsub(/"/,"",$2); k=$2; next}
    k && /boolean/ { if (/true/) { if (k=="Paired") p=1; if (k=="Blocked") b=1; if (k=="Connected") c=1 } k="" }
    END { end(); if (C) print "connected"; else if (B) print "blocked"; else print P ? "away" : "none" }'
}
reason() {
  case "$1" in
    3) say "不在 P 挡或手刹没拉" ;;
    4) say "车上保存的安装包缺失或损坏，需要从电脑重新安装" ;;
    7) say "AllPlay 的控制通道被别的程序占住，重启车机可以解除" ;;
    *) say "$(grep -v '^exit=' "$L" 2>/dev/null | tail -n 1 | cut -c1-90)" ;;
  esac
}
last() { grep -aE "$2" "$1" 2>/dev/null | tail -n 1; }
gear() { g=$(lv VAPI_shiftState 2>/dev/null | tr -d '"'); case "$g" in P|R|N|D) say "$g 挡" ;; *) say "读不到，踩一下刹车" ;; esac; }
channel() { iw dev "$1" info 2>/dev/null | sed -n 's/.*channel \([0-9]*\) .*/\1/p'; }
band() { if [ "$1" -gt 14 ]; then say "5 GHz 信道 $1"; else say "2.4 GHz 信道 $1"; fi; }
# Collects the facts, then sets stage to the first step that is not done yet.
look() {
  other=; pidof carplay-d >/dev/null 2>&1 && other=1
  run=; running && run=1
  cp=; showing && cp=1
  bt=$(bt-type 2>/dev/null); ph=$(phone); ap=$(channel allplayap0); net=$(channel wlan0)
  q=$(pidof QtCar 2>/dev/null); icon=; [ -n "$q" ] && last "$B/rootd.log" 'launcher injected into QtCar pid=' | grep -qE "pid=(${q%% *})\$" && icon=1
  join=; case "$(last "$R/var/log/wpa_supplicant/current" 'allplayap0: (AP-STA-|AP-ENABLED|AP-DISABLED)')" in *AP-STA-CONNECTED*) join=1 ;; esac
  # Status 5 means that the phone no longer knows this pairing.
  key=; case "$(last "$R/var/log/bluetoothd/current" 'bonding_failed\(\) status 5|new_link_key|Wireless iAP phone connected')" in *"status 5"*) key=1 ;; esac
  r=$(result); [ "$r" != 0 ] || r=
  if busy; then stage=busy
  elif [ ! -x "$B/restart_media.sh" ]; then
    if [ ! -s "$D/allplay.tar.gz" ]; then stage=absent; elif [ -n "$r" ]; then stage=failed; else stage=saved; fi
  elif [ -n "$other" ]; then stage=other
  elif [ -z "$run" ]; then if [ -n "$r" ]; then stage=failed; else stage=stopped; fi
  elif [ -n "$cp" ]; then if [ -n "$icon" ]; then stage=ok; else stage=icon; fi
  else case "$bt" in bluez-*) case "$ph" in
      none) stage=pair ;;
      connected) if [ -z "$ap" ]; then stage=hotspot; elif [ -z "$join" ]; then stage=join; else stage=picture; fi ;;
      *) if [ -n "$key" ]; then stage=key; elif [ "$ph" = blocked ]; then stage=blocked; else stage=away; fi ;; esac ;;
    *) stage=switch ;; esac
  fi
}
# colour|short state|what to do
advice() {
  case "$stage" in
    busy) say "blue|正在处理|请稍等，完成后会更新" ;;
    absent) say "gray|未安装|需要从电脑重新安装" ;;
    saved) say "amber|需要恢复|车机重启过。挂 P 挡后点「启动 / 恢复」" ;;
    failed) say "red|启动失败|$(reason "$r")" ;;
    other) say "red|有冲突|PlaidBox 的 CarPlay 正在运行，请先关闭或卸载它" ;;
    stopped) if parked; then say "amber|已停止|点「启动 / 恢复」"; else say "amber|已停止|现在挡位：$(gear)。挂 P 挡、拉起手刹后点「启动 / 恢复」"; fi ;;
    switch) say "blue|正在准备蓝牙|一般一分钟内完成，超过两分钟再点「启动 / 恢复」" ;;
    pair) say "amber|还没配对|在 AllPlay 设置里搜索并配对 iPhone" ;;
    key) say "red|需要重新配对|iPhone 已经不认这辆车。请在两边都删除配对，再重新配对" ;;
    blocked) say "amber|手机被阻止|一般一分钟内自动恢复，没恢复就点「重新连接手机」" ;;
    away) say "amber|等待手机|请确认 iPhone 在车上，蓝牙已打开" ;;
    hotspot) say "amber|热点没打开|点「重新连接手机」" ;;
    join) say "amber|手机没加入热点|超过一分钟就点「重新连接手机」，并看看 iPhone 是否连着别的 Wi-Fi" ;;
    picture) say "amber|等待画面|超过一分钟没有画面，点「重新连接手机」" ;;
    icon) say "blue|已连接，图标加载中|一般半分钟内出现，没出现就点「启动 / 恢复」" ;;
    ok) say "green|已连接|CarPlay 正常，不用操作" ;;
  esac
}
check() {
  look; a=$(advice); t=${a#*|}
  say "结论：${t%%|*}"; say "建议：${t#*|}"; say ""
  if parked; then say "✓ 挡位：P，手刹已拉"; else say "– 挡位：$(gear)（启动和重连要在 P 挡）"; fi
  [ -z "$other" ] || say "✗ 冲突：PlaidBox 的 CarPlay 也在运行"
  if [ -n "$run" ]; then say "✓ AllPlay：运行中"; elif [ -x "$B/restart_media.sh" ]; then say "✗ AllPlay：已停止"; else say "✗ AllPlay：车机重启后被清掉了"; fi
  if [ -s "$D/allplay.tar.gz" ]; then say "✓ 备份安装包：有"; else say "✗ 备份安装包：没有"; fi
  [ -n "$run" ] || return 0
  if [ -n "$icon" ]; then say "✓ 图标：已显示"; else say "… 图标：还没加载"; fi
  case "$bt" in bluez-*) say "✓ 车机蓝牙：已切换" ;; *) say "… 车机蓝牙：还没切换" ;; esac
  case "$ph" in
    connected) say "✓ 手机蓝牙：已连接" ;; blocked) say "✗ 手机蓝牙：被车机阻止" ;;
    away) say "✗ 手机蓝牙：已配对，没连接" ;; *) say "✗ 手机蓝牙：没有配对的手机" ;; esac
  [ "$stage" != key ] || say "✗ 配对：iPhone 已不认这辆车"
  if [ -n "$ap" ]; then say "✓ AllPlay 热点：已打开，$(band "$ap")"; else say "✗ AllPlay 热点：没打开"; fi
  if [ -n "$join$cp" ]; then say "✓ 手机加入热点：是"; else say "✗ 手机加入热点：否"; fi
  if [ -n "$ap" ] && [ -n "$net" ] && [ "$net" != "$ap" ]; then say "! 车机 Wi-Fi：$(band "$net")，和 AllPlay 不同，可能卡顿或断开"
  elif [ -n "$net" ]; then say "✓ 车机 Wi-Fi：和 AllPlay 同一信道"; else say "– 车机 Wi-Fi：没连接（不影响 CarPlay）"; fi
  if [ -n "$cp" ]; then say "✓ CarPlay：已连接，最近 $(last "$B/media.log" 'Screen stream: [0-9.]+s' | sed -n 's/.*(\([0-9]*\)[.0-9]* fps).*/\1/p') 帧/秒（画面不动时会变低）"
  else say "✗ CarPlay：没有连接"; fi
  n=$(sed -n '/ready: /{s/.*/=/p;};/phone blocked after disconnect/p;/phone allowed again/p' "$B/rootd.log" | awk '/^=/ {b=a=0} /blocked/ {b++} /allowed/ {a++} END {print b+0, a+0}')
  say "– 本次启动后：断开被阻止 ${n% *} 次，自动恢复 ${n#* } 次"
}
busy() { [ -e "$K" ] && ! flock -n "$K" true; }
# Another program reading the service's control pipe swallows every stop command.
pipe_taken() {
  for f in $R/proc/[0-9]*/fd/*; do
    case "$(readlink "$f" 2>/dev/null)" in */service/allplay/supervise/control)
      p=${f%/fd/*}; [ "$(cat "$p/comm" 2>/dev/null)" = runsv ] || { echo "control pipe held by $(cat "$p/comm") ${p##*/}"; return 0; } ;;
    esac
  done; return 1
}

do_start() {
  parked || return 3
  if [ ! -x "$B/restart_media.sh" ]; then
    [ ! -e "$B" ] || mv "$B" "$B.broken.$$" || return 4
    s=$(mktemp -d "$R/tmp/allplay-stage.XXXXXX") || return 4
    echo "restoring the saved package"
    tar -xzf "$D/allplay.tar.gz" -C "$s" && (cd "$s/allplay-tesla" && sha256sum -c ../SHA256SUMS >/dev/null 2>&1) || { rm -rf "$s"; return 4; }
    parked || { rm -rf "$s"; return 3; }
    mv "$s/allplay-tesla" "$B" && rm -rf "$s" || return 4
  fi
  pipe_taken && return 7
  # The car's timeout leaves a watcher behind for a second. Keep the lock away from it.
  timeout 75 "$B/restart_media.sh" 8>&- || return 1
  "$B/bin/allplay-rootd" --request hotspot on && "$B/bin/allplay-rootd" --request bluetooth on
}
do_reconnect() {
  q="$B/bin/allplay-rootd --request"
  $q bluetooth off && $q hotspot off || return 1
  # Wait for the old session to end, so that it is not taken for the new one.
  i=0; while [ $i -lt 10 ]; do sleep 1; i=$((i+1)); [ $i -ge 4 ] && ! showing && break; done
  $q hotspot on && $q bluetooth on
}
# The work goes on even if PlaidBox ends the button first.
launch() {
  exec 8>"$K"; flock -n 8 || { say "上一次操作还没完成，请稍等"; exit 1; }
  : > "$L"; setsid -f sh "$0" "run-$1" </dev/null >>"$L" 2>&1
  i=0; while [ $i -lt "$WAIT" ]; do
    r=$(result); [ -n "$r" ] && { [ "$r" = 0 ] || return 1; showing && return 0; }
    sleep 1; i=$((i+1))
  done
  [ -n "$r" ] && return 2 || return 5
}

case "$1" in
  status) look; advice ;;
  check) check ;;
  start)
    parked || { say "没有启动：现在挡位：$(gear)。停好车，看到屏幕显示 P、手刹拉上后再点"; exit 1; }
    [ -x "$B/restart_media.sh" ] || [ -s "$D/allplay.tar.gz" ] || { say "车上没有安装包，需要从电脑重新安装"; exit 1; }
    pidof carplay-d >/dev/null 2>&1 && { say "没有启动：PlaidBox 的 CarPlay 正在运行，请先关闭或卸载它"; exit 1; }
    launch start; case $? in
      0) say "已启动，CarPlay 已连接" ;;
      2) say "AllPlay 已启动，正在等手机连接，一般一分钟内完成" ;;
      5) say "还在启动，请稍后看卡片上的状态" ;;
      *) say "启动失败：$(reason "$(result)")"; exit 1 ;; esac ;;
  reconnect)
    running || { say "AllPlay 没有运行，请点「启动 / 恢复」"; exit 1; }
    launch reconnect; case $? in
      0) say "已重新连接" ;;
      2|5) say "已重新打开蓝牙和热点，正在等手机连接。一分钟后还没连上，再点「启动 / 恢复」" ;;
      *) say "重新连接失败：$(reason "$(result)")"; exit 1 ;; esac ;;
  run-start) do_start; r=$?; exec 8>&-; echo "exit=$r" ;;
  run-reconnect) do_reconnect; r=$?; exec 8>&-; echo "exit=$r" ;;
  *) echo "usage: allplay_card.sh status|check|start|reconnect"; exit 2 ;;
esac
