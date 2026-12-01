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

_num() { case "$1" in ''|*[!0-9]*) return 1 ;; esac; return 0; }
# 路径白名单：默认只认 /sys/*；测试可用 POWERD_UNINSTALL_ALLOW_PREFIX 放宽
_allow_prefix="${POWERD_UNINSTALL_ALLOW_PREFIX:-}"
_path_ok() {
  case "$1" in
    /sys/*) return 0 ;;
  esac
  if [ -n "$_allow_prefix" ]; then
    case "$1" in
      "$_allow_prefix"*) return 0 ;;
    esac
  fi
  return 1
}

# cpufreq 根：允许配置覆盖（测试/特殊 ROM），默认标准路径
_cpufreq_root=/sys/devices/system/cpu/cpufreq
_conf="$MODDIR/powerd.conf"
if [ -r "$_conf" ]; then
  _r=$(sed -n 's/^POWERD_CPUBUS_ROOT=//p' "$_conf" 2>/dev/null | tr -d ' \r' | tail -1)
  case "$_r" in /*) _cpufreq_root="$_r" ;; esac
fi

# 兜底恢复：守护已被 SIGKILL/来不及退出时，powerd.sh stop 无法还原。
# 1) max：<conf>.originals 是进模块前的原始上限（账本现在会保留）。
#    min 高于目标时内核会拒绝写 max：先把 min 压到目标，稍后按 min 账本还原。
_lowered=""
if [ -f "$MODDIR/powerd.conf.originals" ]; then
  while IFS='=' read -r _pol _val; do
    case "$_pol" in policy*) ;; *) continue ;; esac
    _num "$_val" || continue
    _dir="$_cpufreq_root/$_pol"
    [ -d "$_dir" ] || continue
    _min=$(cat "$_dir/scaling_min_freq" 2>/dev/null)
    _num "$_min" || _min=0
    if [ "$_min" -gt 0 ] && [ "$_min" -gt "$_val" ]; then
      echo "$_val" > "$_dir/scaling_min_freq" 2>/dev/null && _lowered="$_lowered $_pol"
    fi
    echo "$_val" > "$_dir/scaling_max_freq" 2>/dev/null
  done < "$MODDIR/powerd.conf.originals"
fi

# 2) min：run/*.saved 记 "policy 写入值 还原值"。
#    正常只还原「当前值仍是我们写入值」的项；为写 max 临时压低过的 policy 强制还原。
for _f in "$MODDIR/run/aux_min.saved" "$MODDIR/run/fas_min.saved" "$MODDIR/run/takeover_min.saved"; do
  [ -f "$_f" ] || continue
  while read -r _pol _written _restore; do
    [ -n "$_restore" ] || continue
    case "$_pol" in policy*) ;; *) continue ;; esac
    _node="$_cpufreq_root/$_pol/scaling_min_freq"
    [ -f "$_node" ] || continue
    _cur=$(cat "$_node" 2>/dev/null)
    _force=0
    case " $_lowered " in *" $_pol "*) _force=1 ;; esac
    if [ "$_force" = 1 ] || [ "$_cur" = "$_written" ]; then
      echo "$_restore" > "$_node" 2>/dev/null
    fi
  done < "$_f"
done

# 3) 调速器：run/gov.saved 记 "policy 原值 目标值"，只在当前仍是我们切换的目标值时还原
if [ -f "$MODDIR/run/gov.saved" ]; then
  while read -r _pol _orig _want; do
    [ -n "$_pol" ] && [ -n "$_orig" ] || continue
    _node="$_cpufreq_root/$_pol/scaling_governor"
    [ -f "$_node" ] || continue
    [ "$(cat "$_node" 2>/dev/null)" = "$_want" ] && echo "$_orig" > "$_node" 2>/dev/null
  done < "$MODDIR/run/gov.saved"
fi

# 4) 调速器参数：TAB 分隔 "path<TAB>value"（value 可能含空格，如 target_loads）
for _j in "$MODDIR/run/gov_param.saved" "$MODDIR/run/gov_tune.saved"; do
  [ -f "$_j" ] || continue
  while IFS="$(printf '\t')" read -r _path _val; do
    [ -n "$_path" ] && [ -n "$_val" ] || continue
    _path_ok "$_path" || continue
    [ -e "$_path" ] || continue
    printf '%s\n' "$_val" > "$_path" 2>/dev/null
  done < "$_j"
done

# 5) GPU：run/gpu.saved 记 "kind<TAB>path<TAB>raw"。
#    顺序：档位 → min（必要时临时压低）→ max → min 原值；否则 min>max 会被内核拒绝。
if [ -f "$MODDIR/run/gpu.saved" ]; then
  _gmax_p=""; _gmax_v=0; _gmin_p=""; _gmin_v=0; _gpwr_p=""; _gpwr_v=-1
  while IFS="$(printf '\t')" read -r _k _p _v; do
    case "$_k" in
      max) _gmax_p=$_p; _gmax_v=$_v ;;
      min) _gmin_p=$_p; _gmin_v=$_v ;;
      pwrlevel) _gpwr_p=$_p; _gpwr_v=$_v ;;
    esac
  done < "$MODDIR/run/gpu.saved"
  _path_ok "$_gpwr_p" && _num "$_gpwr_v" && printf '%s\n' "$_gpwr_v" > "$_gpwr_p" 2>/dev/null
  if [ -n "$_gmax_p" ] && _num "$_gmax_v" && [ "$_gmax_v" -gt 0 ]; then
    if [ -n "$_gmin_p" ]; then
      _gcur=$(cat "$_gmin_p" 2>/dev/null)
      _num "$_gcur" || _gcur=0
      [ "$_gcur" -gt "$_gmax_v" ] && printf '%s\n' "$_gmax_v" > "$_gmin_p" 2>/dev/null
    fi
    printf '%s\n' "$_gmax_v" > "$_gmax_p" 2>/dev/null
  fi
  _path_ok "$_gmin_p" && _num "$_gmin_v" && [ "$_gmin_v" -gt 0 ] && printf '%s\n' "$_gmin_v" > "$_gmin_p" 2>/dev/null
fi

# 6) 前台检测组件（本模块自带的无障碍服务）
if command -v pm >/dev/null 2>&1; then
  pm uninstall com.ktwo.freqcap.a11y >/dev/null 2>&1
fi
rm -f /sdcard/Android/FreqCap/topapp.txt /sdcard/Android/FreqCap/topapp.txt.tmp 2>/dev/null
rmdir /sdcard/Android/FreqCap 2>/dev/null

# 7) 游戏放权账本：<path> <octal_mode> <uid>:<gid>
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
