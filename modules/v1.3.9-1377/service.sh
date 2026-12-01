#!/system/bin/sh
# Magisk/KernelSU 开机入口：只负责拉起 C++ 核心。
# 每次系统启动首次进入时清理 powerd.log；同一系统内重启守护不清理。
MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
RUN_DIR="$MODDIR/run"
mkdir -p "$RUN_DIR" 2>/dev/null
BOOT_ID=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
BOOT_MARK="$RUN_DIR/powerd.boot_id"
OLD_BOOT=$(cat "$BOOT_MARK" 2>/dev/null)
# 每次开机首次启动清空日志；同一系统内重启守护保留（便于排查重启问题）
if [ -n "$BOOT_ID" ] && [ "$BOOT_ID" != "$OLD_BOOT" ]; then
  : > "$MODDIR/powerd.log"
  : > "$RUN_DIR/api.log"
  printf '%s\n' "$BOOT_ID" > "$BOOT_MARK"
  chmod 0644 "$MODDIR/powerd.log" "$RUN_DIR/api.log" "$BOOT_MARK" 2>/dev/null
fi
# 兜底：日志超过 1MB 时只保留最后 256KB（C++ 内部也会做，这里防 service.sh 早期日志堆积）
_sz=$(wc -c < "$MODDIR/powerd.log" 2>/dev/null)
case "$_sz" in ''|*[!0-9]*) _sz=0 ;; esac
if [ "$_sz" -gt 1048576 ]; then
  tail -c 262144 "$MODDIR/powerd.log" > "$MODDIR/powerd.log.tmp" 2>/dev/null && \
    mv -f "$MODDIR/powerd.log.tmp" "$MODDIR/powerd.log"
fi
chmod 0755 "$MODDIR/bin/powerd" "$MODDIR/powerd.sh" "$MODDIR/webroot/api.sh" 2>/dev/null

i=0
while [ "$(getprop sys.boot_completed 2>/dev/null)" != "1" ] && [ "$i" -lt 60 ]; do
  sleep 2
  i=$((i + 1))
done
sleep 5

# 模块被禁用时不启动守护进程。
[ -f "$MODDIR/disable" ] && exit 0

# 与 Kin 互斥：开机拒绝启动（不改动对方模块）
_kin_dir="${POWERD_KIN_MODULE_DIR:-/data/adb/modules/Kin}"
if [ -d "$_kin_dir" ] && [ ! -f "$_kin_dir/disable" ] && [ ! -f "$_kin_dir/remove" ]; then
  printf '%s 错误 -> 检测到已启用的 Kin 调度模块，为避免频率争写拒绝启动\n' "$(date '+%Y-%m-%d %H:%M:%S')" >> "$MODDIR/powerd.log"
  mkdir -p "$RUN_DIR" 2>/dev/null
  printf 'state=conflict\n' > "$RUN_DIR/status"
  exit 0
fi

# 深度睡眠守护不再常驻：由 powerd 在"熄屏满 60 秒"时按需拉起，亮屏即停
# 内置 APP 兜底安装：未装或版本落后时后台补装（不阻塞守护启动）
_ensure_app() {
  _apk="$MODDIR/app/freqcap.apk"
  [ -f "$_apk" ] || return 0
  _want=$(tr -d '\r\n ' < "$MODDIR/app/version" 2>/dev/null)
  case "$_want" in ''|*[!0-9]*) _want=0 ;; esac
  [ "$_want" -gt 0 ] || return 0
  _have=$(dumpsys package com.ktwo.freqcap 2>/dev/null | sed -n 's/.*versionCode=\([0-9]*\).*/\1/p' | head -1)
  case "$_have" in ''|*[!0-9]*) _have=0 ;; esac
  [ "$_have" -ge "$_want" ] && return 0
  command -v pm >/dev/null 2>&1 || return 0
  pm install -r -d "$_apk" >/dev/null 2>&1
}
( _ensure_app ) &


# ── 看门狗：powerd 意外退出（被杀 / 崩溃 / 热更新清了 lock）后自动拉起 ─────────
# 尊重用户意图：LIMIT_MODE=off（主动关闭）、存在 pause、模块被 disable 时不动手。
if command -v setsid >/dev/null 2>&1; then
  setsid /system/bin/sh "$MODDIR/powerd.sh" watchdog </dev/null >/dev/null 2>&1 &
else
  nohup /system/bin/sh "$MODDIR/powerd.sh" watchdog </dev/null >/dev/null 2>&1 &
fi
# 校验看门狗真的起来了：管理器清理会话 / setsid 异常时它会静默失败，
# 结果守护被杀了也没人拉起（WebUI 显示未运行、要手动点重启才恢复）。
sleep 1
_wd=""
[ -f "$RUN_DIR/watchdog.pid" ] && read -r _wd < "$RUN_DIR/watchdog.pid" 2>/dev/null
case "$_wd" in ''|*[!0-9]*) _wd="" ;; esac
_wd_ok=0
if [ -n "$_wd" ] && [ -d "/proc/$_wd" ]; then
  # 不能只看 /proc 存在：PID 会被复用，误判成「看门狗在跑」就再也不会补起了
  case "$(tr '\0' ' ' < "/proc/$_wd/cmdline" 2>/dev/null)" in
    *powerd.sh*watchdog*) _wd_ok=1 ;;
  esac
fi
if [ "$_wd_ok" = "0" ]; then
  nohup /system/bin/sh "$MODDIR/powerd.sh" watchdog </dev/null >/dev/null 2>&1 &
fi

# ── 启动守护 ────────────────────────────────────────────────────────────────
# 必须 setsid 脱离 boot 脚本的会话/进程组：不少管理器在 service.sh 结束后会
# 按会话清理残留进程，旧写法（依赖二进制自己 fork）会把守护一起带走，表现为
# 「开机后 WebUI 一直是未运行，手动点重启守护才正常」。
# 用与 API 里「重启守护」完全相同的入口（powerd.sh start），保证两条路径行为一致。
if command -v setsid >/dev/null 2>&1; then
  setsid /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
else
  nohup /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
fi
# 前台检测组件：开机补装一次（刷入时 pm 不可用 / 用户重装系统后）
A11Y_APK="$MODDIR/app/freqcap-a11y.apk"
if [ -f "$A11Y_APK" ] && command -v pm >/dev/null 2>&1; then
  pm list packages 2>/dev/null | grep -q '^package:com.ktwo.freqcap.a11y$' \
    || pm install -r -d "$A11Y_APK" >/dev/null 2>&1
fi

# 给守护留出写 lock 的时间，然后交给看门狗长期看护
sleep 3
exit 0
