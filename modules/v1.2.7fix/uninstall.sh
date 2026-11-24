#!/system/bin/sh
# uninstall hook: stop powerd and let it restore original scaling_max_freq
MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
# 深度睡眠守护：先停（它会自己 unforce + 撤销临时白名单）
_dspid=""
[ -f "$MODDIR/run/dsleep.pid" ] && read -r _dspid < "$MODDIR/run/dsleep.pid" 2>/dev/null
case "$_dspid" in ''|*[!0-9]*) _dspid="" ;; esac
[ -n "$_dspid" ] && kill "$_dspid" 2>/dev/null
if [ -f "$MODDIR/run/ds_snap.conf" ]; then
  while IFS='=' read -r _k _v; do
    case "$_k" in
      added) [ -n "$_v" ] && timeout 2 dumpsys deviceidle whitelist "-$_v" >/dev/null 2>&1 ;;
      dozed) [ "$_v" = "1" ] && timeout 2 dumpsys deviceidle unforce >/dev/null 2>&1 ;;
    esac
  done < "$MODDIR/run/ds_snap.conf"
  rm -f "$MODDIR/run/ds_snap.conf"
fi

# 看门狗：先停掉，否则它会一直把刚停掉的守护再拉起来
_wd=""
[ -f "$MODDIR/run/watchdog.pid" ] && read -r _wd < "$MODDIR/run/watchdog.pid" 2>/dev/null
case "$_wd" in ''|*[!0-9]*) _wd="" ;; esac
[ -n "$_wd" ] && kill "$_wd" 2>/dev/null
rm -f "$MODDIR/run/watchdog.pid" 2>/dev/null
sh "$MODDIR/powerd.sh" stop >/dev/null 2>&1
i=0
while [ "$i" -lt 5 ] && [ -f "$MODDIR/powerd.lock/pid" ]; do sleep 1; i=$((i+1)); done
rm -rf "$MODDIR/powerd.lock" "$MODDIR/pause" 2>/dev/null
rm -f "$MODDIR/state" "$MODDIR/run/status" 2>/dev/null
exit 0
