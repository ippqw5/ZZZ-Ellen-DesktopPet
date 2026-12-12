#!/system/bin/sh
set -eu
pkg=io.github.zzzellen.desktop.pet
cd /data/local/tmp
if [ "$(getprop ro.build.version.sdk)" = 33 ]; then
    # Android 13 lacks cmd battery get current_now. Read CURRENT_NOW (2).
    read_current() {
        hex=$(service call batteryproperties 1 i32 2 | awk '$1=="0x00000000:" && $2=="00000000" && $3=="00000000" && $4=="00000001" {print $5}')
        [ "${#hex}" = 8 ] || exit 1
        echo $((0x$hex))
    }
    read_status() { cmd battery get status; }
else
    read_current() { cmd battery get -f current_now; }
    read_status() { cmd battery get -f status; }
fi
echo waiting
for i in $(seq 1 900); do
    [ "$(read_status)" = 3 ] && break
    sleep 1
done
[ "$(cmd battery get status)" = 3 ] || exit 1
am force-stop "$pkg"
input keyevent KEYCODE_HOME
sleep 10
echo phase,uptime_s,current_uA,voltage_mV > ellen-power.csv
for phase in home 30 0; do
    echo "$phase"
    if [ "$phase" != home ]; then
        am force-stop "$pkg"
        am start -W -n "$pkg/.PerformanceBenchmarkActivity" --es suite render \
            --es run_id "$(cat /proc/sys/kernel/random/uuid | tr -d -)" \
            --ei repeats 1 --ei sample_ms 10000 --ei frame_cap "$phase"
        sleep 3
    fi
    start=$SECONDS
    while [ $((SECONDS-start)) -lt 40 ]; do
        current=$(read_current)
        [ "$(cmd battery get status)" = 3 ] || exit 1
        echo "$phase,$(cut -d' ' -f1 /proc/uptime),$current,$(dumpsys battery | awk '$1=="voltage:" {print $2;exit}')" >> ellen-power.csv
        sleep 1
    done
    if [ "$phase" != home ]; then sleep 5; fi
done
echo done
