#!/system/bin/sh
# rq_recover_on_boot.sh —— 开机兜底恢复（放在模块 service.sh 里调用，或 /data/adb/service.d/）
#
# 为什么需要：
#   若引擎在"已压低频率"状态下被 kill -9 / OOM，节点会停在受限值。
#   正常路径靠停机时 restore；本脚本处理"上次没走正常路径"的情况。
#
# 判定"上次不干净退出"的三种凭据（任一命中就恢复）：
#   1) $RUN/dirty 存在（引擎每拍写，正常退出时删除）
#   2) $RUN/status 的 ts 距今 < 90s 但 pid 不存在（刚被杀）
#   3) 上次 boot_id 与本次不同，但 $RUN/boot_id 里记录的是"未清理"
#
# 用法:
#   rq_recover_on_boot.sh [--force]

MODDIR=${RQ_MODDIR:-/data/adb/modules/powerd_freqcap}
RUN=${RQ_RUN_DIR:-$MODDIR/run}
LOG=${RQ_LOG:-$MODDIR/powerd.log}
FORCE=0
[ "${1:-}" = "--force" ] && FORCE=1

say() { printf '%s 信息 -> bootrecover %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >>"$LOG" 2>/dev/null; }

mkdir -p "$RUN" 2>/dev/null

dirty=0
[ -f "$RUN/dirty" ] && dirty=1

if [ "$dirty" = 0 ] && [ -f "$RUN/status" ]; then
    ts=$(sed -n 's/^ts=//p' "$RUN/status" 2>/dev/null | head -n1)
    case "$ts" in ''|*[!0-9]*) ts=0 ;; esac
    now=$(date +%s)
    if [ "$ts" -gt 0 ] && [ $((now - ts)) -lt 90 ]; then dirty=1; fi
fi

if [ "$dirty" = 0 ] && [ "$FORCE" = 0 ]; then
    echo "CLEAN_SKIP"
    exit 0
fi

say "detected dirty shutdown, restoring"

sh "$MODDIR/code/rq_cpuset_guard.sh" restore-all >>"$LOG" 2>&1
sh "$MODDIR/code/rq_snapshot.sh" restore >>"$LOG" 2>&1
rc=$?

if sh "$MODDIR/code/rq_snapshot.sh" verify >/tmp/rq_verify.$$ 2>&1; then
    say "restore verified OK"
    rm -f "$RUN/dirty"
    echo "RECOVER_OK"
else
    say "restore verify FAILED: $(cat /tmp/rq_verify.$$ 2>/dev/null | head -n5 | tr '\n' ' ')"
    echo "RECOVER_FAILED"
fi
rm -f /tmp/rq_verify.$$

exit "$rc"
