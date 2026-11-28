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

# 兜底恢复：守护已被 SIGKILL/来不及退出时，powerd.sh stop 无法还原。
# 1) max：<conf>.originals 是进模块前的原始上限（账本现在会保留）。
_ledger="$MODDIR/powerd.conf.originals"
if [ -f "$_ledger" ]; then
  while IFS='=' read -r _pol _val; do
    case "$_pol" in
      policy*) [ -n "$_val" ] && echo "$_val" > "/sys/devices/system/cpu/cpufreq/$_pol/scaling_max_freq" 2>/dev/null ;;
    esac
  done < "$_ledger"
fi
# 2) min：run/*.saved 记 "policy 写入值 还原值"，只在当前值仍是我们写入值时还原。
for _f in "$MODDIR/run/aux_min.saved" "$MODDIR/run/fas_min.saved" "$MODDIR/run/takeover_min.saved"; do
  [ -f "$_f" ] || continue
  while read -r _pol _written _restore; do
    [ -n "$_restore" ] || continue
    _cur=$(cat "/sys/devices/system/cpu/cpufreq/$_pol/scaling_min_freq" 2>/dev/null)
    [ "$_cur" = "$_written" ] && echo "$_restore" > "/sys/devices/system/cpu/cpufreq/$_pol/scaling_min_freq" 2>/dev/null
  done < "$_f"
done

# 3) 游戏放权账本：<path> <octal_mode> <uid>:<gid>
# 路径白名单仅 /sys/*；测试可用 POWERD_UNINSTALL_ALLOW_PREFIX 放宽。
_allow_prefix="${POWERD_UNINSTALL_ALLOW_PREFIX:-}"
_game_perms="$MODDIR/run/game_perms.saved"
if [ -f "$_game_perms" ]; then
  while read -r _path _mode _ug; do
    [ -n "$_path" ] || continue
    _ok=0
    case "$_path" in
      /sys/*) _ok=1 ;;
      *)
        if [ -n "$_allow_prefix" ]; then
          case "$_path" in
            "$_allow_prefix"*) _ok=1 ;;
          esac
        fi
        ;;
    esac
    [ "$_ok" = 1 ] || continue
    [ -e "$_path" ] || continue
    case "$_mode" in ''|*[!0-7]*) continue ;; esac
    chmod "$_mode" "$_path" 2>/dev/null
    if [ -n "$_ug" ]; then
      chown "$_ug" "$_path" 2>/dev/null
    fi
  done < "$_game_perms"
  rm -f "$_game_perms"
fi
exit 0
