#!/bin/sh
# Simulated car: fake root folder and fake vehicle commands. Changes nothing outside a temporary folder.
S=$(cd "$(dirname "$0")" && pwd)/allplay_card.sh; T=$(mktemp -d "${TMPDIR:-/tmp}/cardtest.XXXXXX"); bin=$T/bin; fails=0; n=0
export T ALLPLAY_WAIT=6; mkdir -p $bin
mk() { cat > $bin/$1; chmod 755 $bin/$1; }
mk lv <<'X'
#!/bin/sh
case $1 in VAPI_shiftState) cat $T/gear;; *) cat $T/brake;; esac
X
mk pidof <<'X'
#!/bin/sh
case $1 in allplay-rootd) [ -e $T/running ] && echo 1;; carplay-d) [ -e $T/pb ] && echo 2;; QtCar) cat $T/qtcar;; esac
X
mk ss <<'X'
#!/bin/sh
[ -e $T/showing ] && echo "ESTAB 0 0 10.0.0.1:7000 10.0.0.2:5000"; true
X
mk dbus-send <<'X'
#!/bin/sh
cat $T/bus 2>/dev/null
X
mk iw <<'X'
#!/bin/sh
f=$T/ch-$2; [ -s $f ] && echo "	channel $(cat $f) (1 MHz), width"; true
X
mk bt-type <<'X'
#!/bin/sh
cat $T/bt
X
command -v sha256sum >/dev/null || mk sha256sum <<'X'
#!/bin/sh
exec shasum -a 256 "$@"
X
command -v timeout >/dev/null || mk timeout <<'X'
#!/bin/sh
shift; exec "$@"
X
command -v setsid >/dev/null || mk setsid <<'X'
#!/bin/sh
shift; "$@" &
X
command -v flock >/dev/null || mk flock <<'X'
#!/usr/bin/env python3
import fcntl,os,sys
a=sys.argv[2]; fd=int(a) if a.isdigit() else os.open(a,os.O_RDWR)
try: fcntl.flock(fd,fcntl.LOCK_EX|fcntl.LOCK_NB)
except OSError: sys.exit(1)
X
PATH=$bin:$PATH; export PATH
pkg() { # builds the saved package; $1 = exit code of its restart script
  p=$T/pkg; rm -rf $p; mkdir -p $p/allplay-tesla/bin
  printf '#!/bin/sh\necho "fake start"; [ %s = 0 ] && touch $T/running && [ -e $T/phone ] && touch $T/showing\n[ %s = 0 ] || echo "timeout: run: allplay"\nexit %s\n' $1 $1 $1 > $p/allplay-tesla/restart_media.sh
  printf '%s\n' 'echo "ready: /run/x" >> ${0%/*}/rootd.log; echo "launcher injected into QtCar pid=500" >> ${0%/*}/rootd.log' > $T/log.txt; sed "1r $T/log.txt" $p/allplay-tesla/restart_media.sh > $T/new.txt; cat $T/new.txt > $p/allplay-tesla/restart_media.sh
  printf '#!/bin/sh\necho "$*" >> $T/requests\ncase "$*" in *"hotspot off") rm -f $T/showing;; *"bluetooth on") [ -e $T/phone ] && touch $T/showing;; esac; true\n' > $p/allplay-tesla/bin/allplay-rootd
  chmod 755 $p/allplay-tesla/restart_media.sh $p/allplay-tesla/bin/allplay-rootd
  (cd $p/allplay-tesla && sha256sum restart_media.sh bin/allplay-rootd > ../SHA256SUMS)
  (cd $p && tar -czf $ALLPLAY_ROOT/home/thirdparty/allplay/allplay.tar.gz allplay-tesla SHA256SUMS)
}
fresh() { rm -rf $T/car $T/pb $T/running $T/showing $T/phone $T/bus $T/requests; ALLPLAY_ROOT=$T/car; export ALLPLAY_ROOT
  mkdir -p $T/car/tmp $T/car/run $T/car/home/thirdparty/allplay $T/car/proc $T/car/var/log/wpa_supplicant $T/car/var/log/bluetoothd; W=$T/car/var/log/wpa_supplicant/current; K=$T/car/var/log/bluetoothd/current
  echo bluez-qca > $T/bt; echo 161 > $T/ch-allplayap0; echo 161 > $T/ch-wlan0; echo 500 > $T/qtcar; echo "x allplayap0: AP-ENABLED" > $W; : > $K; echo '"P"' > $T/gear; echo '"true"' > $T/brake; pkg ${1:-0}; }
bus() { printf 'object path "/d/%s"\n string "Paired"\n variant boolean %s\n string "Blocked"\n variant boolean %s\n string "Connected"\n variant boolean %s\n' x $1 $2 $3; }
ck() { n=$((n+1)); case "$2" in *"$3"*) echo "ok   $1" ;; *) fails=$((fails+1)); echo "FAIL $1: got [$2] want [$3]" ;; esac; }
run() { sh $S "$@" 2>&1; }
wait_done() { i=0; while ! grep -q '^exit=' $T/car/tmp/allplay-card.log && [ $i -lt 30 ]; do sleep 0.5; i=$((i+1)); done; sleep 0.3; }

fresh; rm $T/car/home/thirdparty/allplay/allplay.tar.gz; ck "nothing saved" "$(run status)" "gray|未安装"; ck "start, nothing saved" "$(run start)" "没有安装包"
fresh; ck "after a cold reboot" "$(run status)" "amber|需要恢复"; touch $T/phone; ck "restore" "$(run start)" "CarPlay 已连接"; ck "shown as connected" "$(run status)" "green|已连接"
ck "requests" "$(tr '\n' ' ' < $T/requests)" "hotspot on --request bluetooth on"; ck "no leftovers" "$(ls $T/car/tmp | tr '\n' ' ')x" "allplay-card.log allplay-tesla x"
: > $T/requests; ck "reconnect" "$(run reconnect)" "已重新连接"; ck "reconnect order" "$(sed 's/--request //' $T/requests | tr '\n' ' ')" "bluetooth off hotspot off hotspot on bluetooth on"
rm -f $T/showing $T/phone; bus true true false > $T/bus; ck "blocked" "$(run status)" "amber|手机被阻止"; bus true false true > $T/bus; ck "not on the hotspot" "$(run status)" "amber|手机没加入热点"
{ bus false true false; bus true false false; } > $T/bus; ck "other device blocked" "$(run status)" "amber|等待手机"; rm -f $T/running; ck "stopped" "$(run status)" "amber|已停止"; ck "reconnect while stopped" "$(run reconnect)" "没有运行"
fresh; ck "start, phone away" "$(run start)" "正在等手机连接"
fresh; echo '"<invalid>"' > $T/gear; ck "gear unknown" "$(run start)" "踩一下刹车"; ck "nothing restored" "$(ls $T/car/tmp)x" "x"
fresh; echo '"false"' > $T/brake; ck "no parking brake" "$(run start)" "没有启动"
fresh; echo broken > $T/car/home/thirdparty/allplay/allplay.tar.gz; ck "damaged package" "$(run start)" "缺失或损坏"; ck "damaged, status" "$(run status)" "red|启动失败"; ck "damaged, leftovers" "$(ls $T/car/tmp)x" "allplay-card.logx"
fresh; (cd $T/pkg && echo "# changed" >> allplay-tesla/restart_media.sh && tar -czf $T/car/home/thirdparty/allplay/allplay.tar.gz allplay-tesla SHA256SUMS); ck "wrong checksum" "$(run start)" "缺失或损坏"
fresh 1; ck "failed start" "$(run start)" "启动失败：timeout: run: allplay"; ck "failed start, status" "$(run status)" "red|启动失败"
fresh; mkdir -p $T/car/proc/77/fd; echo grep > $T/car/proc/77/comm; ln -s /run/service/allplay/supervise/control $T/car/proc/77/fd/3; ck "pipe taken" "$(run start)" "控制通道被别的程序占住"
echo runsv > $T/car/proc/77/comm; touch $T/phone; ck "pipe only held by runsv" "$(run start)" "CarPlay 已连接"
fresh; mkdir -p $T/car/tmp/allplay-tesla; echo old > $T/car/tmp/allplay-tesla/rootd.log; touch $T/phone; ck "incomplete folder" "$(run start)" "CarPlay 已连接"; ck "old folder kept" "$(cat $T/car/tmp/allplay-tesla.broken.*/rootd.log)" old
fresh; printf '#!/bin/sh\nsleep 9; touch $T/running\n' > $T/pkg/allplay-tesla/restart_media.sh; (cd $T/pkg/allplay-tesla && sha256sum restart_media.sh bin/allplay-rootd > ../SHA256SUMS; cd .. && tar -czf $T/car/home/thirdparty/allplay/allplay.tar.gz allplay-tesla SHA256SUMS)
ck "slow start" "$(run start)" "还在启动"; ck "busy" "$(run status)" "blue|正在处理"; ck "second press" "$(run start)" "还没完成"; wait_done; bus true false false > $T/bus; ck "finished later" "$(run status)" "等待手机"
fresh; touch $T/phone; run start >/dev/null; bus true false true > $T/bus; J="x allplayap0: AP-STA-CONNECTED"; L=$T/car/tmp/allplay-tesla/rootd.log
echo "$J" >> $W; echo "Screen stream: 5.0s, 171 frames (34.2 fps), 27 KB/s" > ${L%/*}/media.log
c=$(run check); ck "check, conclusion" "$c" "结论：已连接"; ck "check, frames" "$c" "最近 34 帧"; ck "check, channel" "$c" "5 GHz 信道 161"; ck "check, same channel" "$c" "同一信道"; case "$c" in *✗*|*…*) c=bad;; *) c=good;; esac; ck "check, all good" $c good
echo 2 > $T/ch-allplayap0; ck "check, other channel" "$(run check)" "! 车机 Wi-Fi：5 GHz 信道 161"; ck "check, 2.4 GHz" "$(run check)" "2.4 GHz 信道 2"; echo 161 > $T/ch-allplayap0; : > $T/ch-wlan0; ck "check, no Wi-Fi" "$(run check)" "没连接（不影响"
echo 501 > $T/qtcar; ck "icon missing" "$(run status)" "blue|已连接，图标加载中"; echo 50 > $T/qtcar; ck "similar pid" "$(run status)" "图标加载中"; echo 500 > $T/qtcar
rm $T/showing; ck "no picture" "$(run status)" "amber|等待画面"; echo "x allplayap0: AP-STA-DISCONNECTED" >> $W; ck "left the hotspot" "$(run status)" "没加入热点"; echo "$J" >> $W; echo "x allplayap0: AP-ENABLED" >> $W; ck "hotspot restarted" "$(run status)" "没加入热点"
: > $T/ch-allplayap0; ck "hotspot off" "$(run status)" "amber|热点没打开"; echo qca > $T/bt; ck "Bluetooth switching" "$(run status)" "blue|正在准备蓝牙"; echo bluez-qca > $T/bt
bus true true false > $T/bus; echo "device_bonding_failed() status 5" >> $K; ck "pairing rejected" "$(run status)" "red|需要重新配对"; ck "check, pairing" "$(run check)" "已不认这辆车"; echo "new_link_key_callback()" >> $K; ck "paired again" "$(run status)" "amber|手机被阻止"
echo "device_bonding_failed() status 14" >> $K; ck "ordinary disconnect" "$(run status)" "amber|手机被阻止"; bus true false false > $T/bus; ck "phone away" "$(run status)" "amber|等待手机"; bus false true false > $T/bus; ck "not paired" "$(run status)" "amber|还没配对"
printf 'phone blocked after disconnect\nphone allowed again after disconnect\nphone blocked after disconnect\n' >> $L; ck "check, counts" "$(run check)" "被阻止 2 次，自动恢复 1 次"; echo "ready: /run/x" >> $L; ck "counts since start" "$(run check)" "被阻止 0 次"
touch $T/pb; ck "PlaidBox CarPlay" "$(run status)" "red|有冲突"; ck "start refused" "$(run start)" "没有启动：PlaidBox"; rm $T/pb $T/running
echo '"D"' > $T/gear; ck "stopped in D" "$(run status)" "现在挡位：D 挡"; ck "start in D" "$(run start)" "现在挡位：D 挡"; ck "check in D" "$(run check)" "– 挡位：D 挡"
rm -rf $T/car/tmp/allplay-tesla; ck "check after a reboot" "$(run check)" "车机重启后被清掉了"
rm -rf $T; echo "$((n-fails)) of $n passed"; [ $fails = 0 ]
