#!/system/bin/sh
# 开机拉起独立前台检测守护（无 App、无无障碍）
M=/data/adb/modules/powerd_freqcap
[ -x "$M/fgd" ] || exit 0
pidof fgd >/dev/null 2>&1 && exit 0
setsid "$M/fgd" >>"$M/run/fgd.boot.log" 2>&1 &
