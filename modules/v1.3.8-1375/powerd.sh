#!/system/bin/sh
# 统一入口 / 引擎分发器 + 看门狗
#
#   powerd.sh start|stop|restart|status|probe   控制守护进程
#   powerd.sh watchdog                          常驻看门狗（原 watchdog.sh）
#
# 保留「powerd.sh」这个文件名当分发器：service.sh / api.sh / uninstall.sh
# 都是 sh powerd.sh <start|stop|restart>，入口不变，上层零改动。

MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
CONF="$MODDIR/powerd.conf"

_kin_mod_active() {
  _d="${POWERD_KIN_MODULE_DIR:-/data/adb/modules/Kin}"
  [ -d "$_d" ] || return 1
  [ -f "$_d/disable" ] && return 1
  [ -f "$_d/remove" ] && return 1
  return 0
}

# ── 看门狗 ────────────────────────────────────────────────────────────────
# 守护意外退出（被杀 / 崩溃 / 热更新清了 lock）后自动拉起。
# 用户主动「关闭」限频（LIMIT_MODE=off）、存在 pause、模块被 disable 时不介入；
# 只有连续两次判定未运行才动手，避开「重启守护」那几秒的正常空窗。
if [ "${1:-}" = "watchdog" ]; then
  RUN_DIR="$MODDIR/run"
  LOG="$MODDIR/powerd.log"
  IV=${WATCHDOG_INTERVAL:-20}
  mkdir -p "$RUN_DIR" 2>/dev/null
  # 单实例：mkdir 是原子操作，配合 cmdline 校验。
  # 只判 /proc/<旧pid> 存在会把「PID 已被别的进程复用」误判成「已有看门狗」，
  # 于是一个都不起 —— 表现就是守护被杀了没人拉起。
  _WD_LOCK="$RUN_DIR/watchdog.lock"
  if ! mkdir "$_WD_LOCK" 2>/dev/null; then
    _old=""
    [ -f "$_WD_LOCK/pid" ] && read -r _old < "$_WD_LOCK/pid" 2>/dev/null
    case "$_old" in ''|*[!0-9]*) _old="" ;; esac
    if [ -n "$_old" ] && [ -d "/proc/$_old" ]; then
      _oc=$(tr '\0' ' ' < "/proc/$_old/cmdline" 2>/dev/null)
      case "$_oc" in *powerd.sh*watchdog*) exit 0 ;; esac
    fi
    rm -rf "$_WD_LOCK" 2>/dev/null
    mkdir "$_WD_LOCK" 2>/dev/null || exit 0
  fi
  printf '%s\n' "$$" > "$_WD_LOCK/pid" 2>/dev/null
  printf '%s\n' "$$" > "$RUN_DIR/watchdog.pid" 2>/dev/null
  trap 'rm -rf "$_WD_LOCK" 2>/dev/null' EXIT INT TERM

  _wd_say() {
    printf '%s 信息 -> 看门狗 %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >> "$LOG" 2>/dev/null
  }

  _wd_alive() {
    local pid="" st="" mt age
    [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid st < "$MODDIR/powerd.lock/pid" 2>/dev/null
    case "$pid" in ''|*[!0-9]*) pid="" ;; esac
    if [ -n "$pid" ] && [ -d "/proc/$pid" ]; then
      [ -z "$st" ] && return 0
      [ "$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)" = "$st" ] && return 0
    fi
    # 兜底：只认「本模块绝对路径 + --daemon/--restart」的进程。
    # 旧实现用 pidof powerd：系统里任何同名进程都会让看门狗误判「还在跑」，
    # 本模块崩溃后反而永远不拉起。
    for _p in /proc/[0-9]*; do
      [ -r "$_p/cmdline" ] || continue
      _c=$(tr '\0' ' ' < "$_p/cmdline" 2>/dev/null)
      case "$_c" in
        *"$MODDIR/bin/powerd"*--daemon*|*"$MODDIR/bin/powerd"*--restart*) return 0 ;;
      esac
    done
    [ -f "$RUN_DIR/status" ] || return 1
    mt=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) return 1 ;; esac
    age=$(( $(date +%s) - mt ))
    [ "$age" -ge 0 ] && [ "$age" -le 15 ] && return 0
    return 1
  }

  _wd_mode() {
    local m=""
    m=$(sed -n 's/^LIMIT_MODE=//p' "$CONF" 2>/dev/null | tr -d ' \r' | tail -1)
    [ -n "$m" ] || m=advanced
    printf '%s' "$m"
  }

  miss=0
  _kin_logged=0
  while :; do
    sleep "$IV"
    [ -f "$MODDIR/disable" ] && { miss=0; continue; }
    [ -f "$MODDIR/pause" ] && { miss=0; continue; }
    [ "$(_wd_mode)" = off ] && { miss=0; continue; }
    if _kin_mod_active; then
      miss=0
      if [ "$_kin_logged" != 1 ]; then
        _wd_say "检测到已启用的 Kin 调度模块，为避免频率争写不拉起守护"
        _kin_logged=1
      fi
      continue
    fi
    _kin_logged=0
    if _wd_alive; then miss=0; continue; fi
    miss=$(( miss + 1 ))
    [ "$miss" -lt 2 ] && continue
    miss=0
    _wd_say "检测到守护已退出，正在自动拉起"
    if command -v setsid >/dev/null 2>&1; then
      setsid /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
    else
      nohup /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
    fi
    sleep 5
  done
  exit 0
fi

# 静态 musl 二进制在 Android 上没有 /usr/share/zoneinfo，TZ=Asia/Shanghai 会退回 UTC；
# 用 POSIX 偏移写法（中国 = UTC+8 → CST-8）
export TZ=CST-8

case "${1:-start}" in
  stop)    set -- --stop ;;
  restart) set -- --restart ;;
  start|"") set -- --daemon ;;
  status)  set -- --status ;;
  probe)   set -- --probe ;;
esac
# start / restart 在拉起前再检一次（--daemon / --restart）
case " $* " in
  *" --daemon "*|*" --restart "*)
    if _kin_mod_active; then
      printf '%s 错误 -> 检测到已启用的 Kin 调度模块，为避免频率争写拒绝启动\n' "$(date '+%Y-%m-%d %H:%M:%S')" >> "$MODDIR/powerd.log" 2>/dev/null
      exit 1
    fi
    ;;
esac
case " $* " in
  *" --config "*) exec "$MODDIR/bin/powerd" "$@" ;;
  *) exec "$MODDIR/bin/powerd" "$@" --config "$CONF" ;;
esac
