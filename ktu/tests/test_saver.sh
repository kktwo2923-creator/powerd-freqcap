#!/system/bin/sh
# Android shell integration test. Run as root with an unpacked app/api.sh.
# Only mock runtime files and commands are used. No settings/overlay calls escape.
set -eu
[ "$(id -u)" = 0 ] || exit 1
T=$(mktemp -d /data/local/tmp/ktu-sv-XXXXXX)
export T
mkdir "$T/app" "$T/bin" "$T/run" "$T/powerd.lock" "$T/state"
A="$T/app/api.sh"
mkdir -p "$T/ps/battery" "$T/ps/usb" "$T/ps/wireless" "$T/chg"
echo Discharging >"$T/ps/battery/status"; echo 0 >"$T/ps/usb/online"; echo 0 >"$T/ps/wireless/online"
echo 1 >"$T/chg/mmi_charging_enable"; echo 0 >"$T/chg/battery_notify_code"
sed -e 's|^sv_dir=/data/adb/ktu_saver$|sv_dir=$MODDIR/state|' -e 's|^sv_power=/sys/class/power_supply$|sv_power=$MODDIR/ps|' -e 's|^sv_oplus=/sys/class/oplus_chg/battery$|sv_oplus=$MODDIR/chg|' "$1" > "$A"
grep -qF 'sv_power=$MODDIR/ps' "$A" && grep -qF 'sv_oplus=$MODDIR/chg' "$A" || exit 1
grep -qF 'sv_dir=$MODDIR/state' "$A" && ! grep -qF 'sv_dir=/data/adb/ktu_saver' "$A" || exit 1
cat > "$T/bin/powerd" <<'END'
#!/system/bin/sh
[ "$1" = --probe-detail ] && echo '1222 123456'
END
cat > "$T/bin/cmd" <<'END'
#!/system/bin/sh
case "$*" in
 'activity get-current-user') cat "$T/user" ;;
 'settings --user 0 get global low_power') cat "$T/lp" ;;
 'settings --user 0 get system display_power_percent') cat "$T/percent" ;;
 'settings --user 0 put system display_power_percent '*)
  if [ "$7" = 1 ] && [ -e "$T/fail_restore_once" ]; then rm "$T/fail_restore_once"; exit 1; fi
  echo "$7" >> "$T/percent.log"; echo "$7" > "$T/percent" ;;
 'settings --user 0 get system screen_off_timeout') cat "$T/to" ;;
 'settings --user 0 get system powersave_backup_screenoff_time') cat "$T/bk" ;;
 'settings --user 0 get system powersave_backup_user') echo 0 ;;
 'settings --user 0 put system screen_off_timeout '*) echo "$7" > "$T/to" ;;
 'power set-mode '*)
  [ ! -e "$T/reject" ] || exit 1
  echo "$3" >> "$T/modes"; echo "$3" > "$T/lp"
  if [ "$3" = 1 ]; then cp "$T/to" "$T/bk"; echo 15000 > "$T/to"; else cp "$T/bk" "$T/to"; fi ;;
 'overlay list '*) if [ -e "$T/ov" ]; then echo '[x] com.android.shell:ktu_saver_pill'; fi ;;
 'overlay lookup '*) cat "$T/color" ;;
 'overlay fabricate '*) for i in "$@"; do :; done; echo "#${i#0x}" > "$T/color" ;;
 'overlay enable '*) touch "$T/ov" ;;
 'overlay disable '*) rm -f "$T/ov" ;;
 *) echo "$*" >> "$T/unexpected"; exit 1 ;;
esac
END
cat > "$T/bin/dumpsys" <<'END'
#!/system/bin/sh
case "$1" in
  battery) echo "AC powered: $(cat "$T/plug")" ;;
  activity)
    [ "$*" = 'activity service com.android.systemui/.SystemUIService DarkIconDispatcherImpl' ] || exit 2
    [ ! -e "$T/fail_reader" ] || exit 1
    printf '   mIconTint: %s\n   mTintAreas: %s\n' "$(cat "$T/tint")" "$(cat "$T/areas")" ;;
  window) echo '  DisplayFrames w=1272 h=2772 r=0' ;;
  *) exit 3 ;;
esac
END
echo 0xe6000000 > "$T/tint"; echo '[]' > "$T/areas"
echo 1 > "$T/percent"; : > "$T/percent.log"
chmod 700 "$T"/bin/*
PATH="$T/bin:/system/bin"; export PATH
[ "$(command -v cmd)" = "$T/bin/cmd" ] || exit 1
echo 1 > "$T/lp"; echo 15000 > "$T/to"; echo 90000 > "$T/bk"; echo 0 > "$T/user"; echo false > "$T/plug"; : > "$T/modes"
echo '1222 123456' > "$T/powerd.lock/pid"
read -r boot </proc/sys/kernel/random/boot_id
sample(){
 read -r t rest < /proc/uptime; stamp=$((${t%%.*}*1000)); st=running; scene=media; pkg=''
 if [ "$1" = game ]; then st=game; scene=game; pkg=com.ktwo.fixture; fi
 cat > "$T/run/next" <<END
status_schema=2
writer_pid=${3:-1222}
writer_start=123456
writer_boot_id=$boot
sampled_at_boottime_ms=${2:-$stamp}
sample_interval_sec=1
screen=on
limit_mode=smart
state=$st
scene=$scene
game_pkg=$pkg
END
 mv "$T/run/next" "$T/run/status"
}
api(){ sh "$A" saver "$@"; }
check(){ local s; s=$(api status); for k in "$@"; do case "$s" in *"$k"*) : ;; *) echo "FAIL expected $k got $s"; exit 1;; esac; done; echo "OK $*"; }
flush(){ api on | grep -qx OK; }
cleanup(){ set +e; api off >/dev/null; for j in 1 2 3 4; do [ -f "$T/state/worker" ] || break; sleep 1; done; [ -f "$T/state/worker" ] || rm -rf "$T"; }
trap cleanup EXIT
sample normal
check '"state":0' '"watcher":0'
api on; check '"state":1' '"watcher":1' '"fresh":1' '"overlay":1' '"timeout":90000'
first=$(cat "$T/state/worker"); api boot; api on; [ "$first" = "$(cat "$T/state/worker")" ]
if api game 0 || api game 1 || api timeout 0 || api color xyz; then exit 1; fi
charge(){
  echo "$1" >"$T/ps/battery/status"; echo "$2" >"$T/ps/usb/online"; echo "$3" >"$T/chg/fast_charge"; echo "$4" >"$T/ps/battery/current_now"
  flush; check "\"charging\":$5" '"pill_color":"0xe6000000"' '"overlay":1'
  if [ "$5" = 1 ]; then expected='#ff00bd13';else expected='#e6000000';fi
  [ "$(cat "$T/color")" = "$expected" ] && grep -qxF 'PILL_COLOR=0xe6000000' "$T/state/config.conf" || exit 15
}
charge Charging 1 0 -501 1
charge 'Not charging' 1 1 -3488 1
charge 'Not charging' 1 1 0 0
charge 'Not charging' 1 1 189 0
charge 'Not charging' 1 0 -932 0
charge 'Not charging' 0 1 -910 0
charge Full 1 1 -30 0
charge Discharging 1 1 -131 0
echo 0 > "$T/chg/mmi_charging_enable";charge 'Not charging' 1 1 -922 0
echo 1 > "$T/chg/mmi_charging_enable";echo 4 > "$T/chg/battery_notify_code";charge Charging 1 0 -213 0
echo 0 > "$T/chg/battery_notify_code";echo 1 >"$T/ps/wireless/online";charge Charging 0 0 -210 1
echo 0 >"$T/ps/wireless/online";charge Discharging 0 0 221 0
[ ! -s "$T/modes" ] && [ "$(cat "$T/to")" = 90000 ] || exit 16
echo 'PASS 12 charging/pause/unplug scenarios'
# No API refresh: observe just the background worker, including its one-minute check.
echo 1 > "$T/ps/usb/online"; echo 1 > "$T/chg/fast_charge"; echo -2210 > "$T/ps/battery/current_now"; echo 'Not charging' > "$T/ps/battery/status"
waitcolor(){ local j=0; while [ "$(cat "$T/color")" != "$1" ]; do j=$((j+1)); [ $j -lt 20 ] || exit 17; sleep 0.4; done; }
waitcolor '#ff00bd13'; echo 0 > "$T/ps/usb/online"; echo Discharging > "$T/ps/battery/status"; waitcolor '#e6000000'
[ "$(cat "$T/state/worker")" = "$first" ] && [ ! -s "$T/modes" ] || exit 18
echo 'PASS autonomous charge/unplug one worker; untouched power mode'
sample normal
echo 0xccffffff > "$T/tint"; waitcolor '#ccffffff'; check '"overlay":1' '"target_color":"0xccffffff"' '"pill_color":"0xe6000000"'
echo 0xe6000000 > "$T/tint"; waitcolor '#e6000000'; check '"target_color":"0xe6000000"'
echo '[Rect(0, 0 - 620, 2772)]' > "$T/areas"; flush; waitcolor '#ccffffff'
echo '[Rect(0, 0 - 620, 2772), Rect(630, 0 - 1272, 2772)]' > "$T/areas";flush;waitcolor '#e6000000'
echo 0xccffffff > "$T/tint";echo '[]' > "$T/areas";touch "$T/fail_reader";flush;waitcolor '#e6000000';rm "$T/fail_reader"
charge 'Not charging' 1 1 -2311 1
echo Discharging > "$T/ps/battery/status";echo 0 > "$T/ps/usb/online";waitcolor '#ccffffff'
echo 0xe6000000 > "$T/tint"; waitcolor '#e6000000'
[ "$(cat "$T/state/worker")" = "$first" ] && [ ! -s "$T/modes" ] && grep -qx 'PILL_COLOR=0xe6000000' "$T/state/config.conf" || exit 19
echo 'PASS adaptive white/dark/partial/multi/failed reader/charging priority/unplug; no config writes'
check '"overlay":1'
[ "$(cat "$T/percent")" = 1 ] && [ ! -e "$T/state/percent.pending" ] || exit 20
: > "$T/percent.log";sample normal;flush;flush;[ ! -s "$T/percent.log" ] || exit 21
for n in 0 2; do
 echo "$n" > "$T/percent"; echo 0xccffffff > "$T/tint";flush;echo 0xe6000000 > "$T/tint";flush
 [ "$(cat "$T/percent")" = "$n" ] && [ ! -s "$T/percent.log" ] || exit 22
done
echo 1 > "$T/percent";touch "$T/fail_restore_once";echo 0xccffffff > "$T/tint";flush
[ ! -e "$T/fail_restore_once" ] && [ ! -e "$T/state/percent.pending" ] && [ "$(cat "$T/percent")" = 1 ] || exit 23
[ "$(tr -d '\n' < "$T/percent.log")" = 01 ] || exit 24
echo 0xe6000000 > "$T/tint";flush;[ "$(tr -d '\n' < "$T/percent.log")" = 0101 ] || exit 25
echo 'PASS percent restored, 0/2 preserved, idle no-op, transient restore failure retried'
sample normal
printf 'STATE=1\nGAME_OFF=0\nKEEP_TIMEOUT=0\nTIMEOUT_TARGET=1800000\n' > "$T/state/config.conf"
echo 15000 > "$T/to"; flush; check '"game_off":1' '"timeout_target":90000' '"timeout":90000'
sample game 4000; flush 1; check '"game":0' '"fresh":0' '"saver":1'
sample game '' 1000; flush 1; check '"game":0' '"fresh":0' '"saver":1'
sample game; flush 1; check '"game":1' '"effective":0' '"saver":0' '"owned":1'
flush 1; sample normal; flush 1; check '"effective":1' '"saver":1' '"owned":0' '"timeout":90000'
[ "$(tr -d '\n' < "$T/modes")" = 01 ]
echo 0 > "$T/lp"; sample game; flush 1; sample normal; flush 1; check '"saver":0' '"owned":0'
[ "$(tr -d '\n' < "$T/modes")" = 01 ]
echo 1 > "$T/lp"; sample game; flush; check '"owned":1' '"saver":0'
echo 1 > "$T/lp"; flush 1; check '"owned":0' '"saver":1'; echo 0 > "$T/lp"; sample normal; flush 1; check '"saver":0'
echo 1 > "$T/lp"; sample game; flush 1; echo true > "$T/plug"; sample normal; flush 1; check '"saver":0' '"owned":0'
echo false > "$T/plug"; echo 1 > "$T/lp"; sample game; flush; sample normal; flush; check '"saver":1' '"owned":0'
api off; check '"state":0' '"overlay":0'; sample normal; api on; check '"watcher":1' '"state":1'
api color ff202020; check '"pill_color":"0xff202020"' '"overlay":1'
sample game; flush 1; api off; check '"state":0' '"saver":1' '"overlay":0'
for ms in 15000 30000 45000 60000 120000 600000 1800000; do
  sample normal; echo 0 > "$T/lp"; echo "$ms" > "$T/to"; echo 720000 > "$T/bk"
  api on; check "\"timeout_target\":$ms"; echo 1 > "$T/lp"; echo 15000 > "$T/to"; flush
  check "\"timeout\":$ms"; api off
done
# No OEM backup and no known snapshot: do not guess a long timeout.
echo null > "$T/bk"; echo 15000 > "$T/to"; api on; check '"timeout_target":0' '"timeout":15000'; api off
[ ! -f "$T/unexpected" ] || exit 1
echo 'PASS standalone mock saver'
