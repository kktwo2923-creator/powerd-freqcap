#!/system/bin/sh
# 守护看门狗：powerd 意外退出（被杀 / 崩溃 / 热更新清掉 lock）后自动拉起。
# 用户主动「关闭」限频（LIMIT_MODE=off）、暂停或模块被禁用时不介入。
# 只有连续两次判定未运行才动手，避开「重启守护」那几秒的正常空窗。
MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
CONF="$MODDIR/powerd.conf"
RUN_DIR="$MODDIR/run"
LOG="$MODDIR/powerd.log"
IV=${WATCHDOG_INTERVAL:-20}

mkdir -p "$RUN_DIR" 2>/dev/null
# 单实例：另一个看门狗还活着就别重复挂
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
    case "$_oc" in *watchdog.sh*) exit 0 ;; esac
  fi
  rm -rf "$_WD_LOCK" 2>/dev/null
  mkdir "$_WD_LOCK" 2>/dev/null || exit 0
fi
printf '%s\n' "$$" > "$_WD_LOCK/pid" 2>/dev/null
printf '%s\n' "$$" > "$RUN_DIR/watchdog.pid" 2>/dev/null
trap 'rm -rf "$_WD_LOCK" 2>/dev/null' EXIT INT TERM

_say() {
  printf '%s 信息 -> 看门狗 %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >> "$LOG" 2>/dev/null
}

_alive() {
  local pid="" st="" mt age
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid st < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$pid" in ''|*[!0-9]*) pid="" ;; esac
  if [ -n "$pid" ] && [ -d "/proc/$pid" ]; then
    [ -z "$st" ] && return 0
    [ "$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)" = "$st" ] && return 0
  fi
  pid=$(pidof powerd 2>/dev/null | awk '{print $1}')
  case "$pid" in ''|*[!0-9]*) ;; *) [ -d "/proc/$pid" ] && return 0 ;; esac
  [ -f "$RUN_DIR/status" ] || return 1
  mt=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
  case "$mt" in ''|*[!0-9]*) return 1 ;; esac
  age=$(( $(date +%s) - mt ))
  [ "$age" -ge 0 ] && [ "$age" -le 15 ] && return 0
  return 1
}

_mode() {
  local m=""
  m=$(sed -n 's/^LIMIT_MODE=//p' "$CONF" 2>/dev/null | tr -d ' \r' | tail -1)
  [ -n "$m" ] || m=advanced
  printf '%s' "$m"
}

miss=0
while :; do
  sleep "$IV"
  [ -f "$MODDIR/disable" ] && { miss=0; continue; }
  [ -f "$MODDIR/pause" ] && { miss=0; continue; }
  [ "$(_mode)" = off ] && { miss=0; continue; }
  if _alive; then miss=0; continue; fi
  miss=$(( miss + 1 ))
  [ "$miss" -lt 2 ] && continue
  miss=0
  _say "检测到守护已退出，正在自动拉起"
  if command -v setsid >/dev/null 2>&1; then
    setsid /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
  else
    nohup /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
  fi
  sleep 5
done
