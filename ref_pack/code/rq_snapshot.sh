#!/system/bin/sh
# rq_snapshot.sh —— 节点快照 / 校验 / 恢复（一份清单，三种用途）
#
# 用法:
#   rq_snapshot.sh create  <node> [node...]   # 记录当前值到清单
#   rq_snapshot.sh verify                     # 校验全部节点是否回到快照值
#   rq_snapshot.sh restore                    # 写回快照值（幂等）
#   rq_snapshot.sh list                       # 看清单
#
# 清单格式（$RQ_RUN_DIR/snap/manifest，一行一条）:
#   <绝对路径>\t<值>
#
# 说明:
#   - 只允许 /sys/ /proc/sys/ /dev/cpuset/ /dev/cpuctl/ 前缀（白名单，对应 05 第 6 条）
#   - restore 前逐个确认节点可写，失败只跳过该条并记录，不中断整体
#   - verify 返回 0=全部一致，1=有差异（差异打印到 stdout）

MODDIR=${RQ_MODDIR:-/data/adb/modules/powerd_freqcap}
RUN=${RQ_RUN_DIR:-$MODDIR/run}
SNAP="$RUN/snap"
MAN="$SNAP/manifest"
LOG=${RQ_LOG:-$MODDIR/powerd.log}

mkdir -p "$SNAP" 2>/dev/null

say() { printf '%s 信息 -> snap %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >>"$LOG" 2>/dev/null; }

allowed_path() {
    # 仅用于自测：RQ_SNAP_ALLOW_EXTRA 指定一个额外允许的前缀（生产环境不要设置）
    if [ -n "$RQ_SNAP_ALLOW_EXTRA" ]; then
        case "$1" in "$RQ_SNAP_ALLOW_EXTRA"*) return 0 ;; esac
    fi
    case "$1" in
        /sys/devices/system/cpu/*|/sys/class/kgsl/*|/sys/class/devfreq/*) return 0 ;;
        /proc/sys/walt/*|/proc/sys/kernel/sched_boost*) return 0 ;;
        /proc/sys/migt/*) return 0 ;;
        /dev/cpuset/*|/dev/cpuctl/*) return 0 ;;
        *) return 1 ;;
    esac
}

cmd_create() {
    [ $# -ge 1 ] || { echo "usage: $0 create <node>..." >&2; exit 2; }
    [ -f "$MAN" ] || : > "$MAN"
    for n in "$@"; do
        allowed_path "$n" || { echo "SKIP not_allowed:$n"; continue; }
        [ -r "$n" ] || { echo "SKIP unreadable:$n"; continue; }
        v=$(cat "$n" 2>/dev/null)
        [ -n "$v" ] || { echo "SKIP empty:$n"; continue; }
        # 已存在则不覆盖（保留最早的原值）
        if grep -qF "$n	" "$MAN" 2>/dev/null; then
            echo "KEEP $n"
        else
            printf '%s\t%s\n' "$n" "$v" >> "$MAN"
            echo "SNAP $n=$v"
        fi
    done
}

cmd_verify() {
    [ -f "$MAN" ] || { echo "NO_MANIFEST"; exit 0; }
    fail=0
    while IFS='	' read -r n want; do
        [ -n "$n" ] || continue
        now=$(cat "$n" 2>/dev/null)
        if [ "$now" != "$want" ]; then
            printf 'MISMATCH %s want=%s now=%s\n' "$n" "$want" "${now:-<unreadable>}"
            fail=1
        fi
    done < "$MAN"
    [ "$fail" = 0 ] && { echo "RESTORE_OK"; exit 0; } || { echo "RESTORE_FAILED"; exit 1; }
}

cmd_restore() {
    [ -f "$MAN" ] || { echo "NO_MANIFEST"; exit 0; }
    ok=0; bad=0
    while IFS='	' read -r n want; do
        [ -n "$n" ] || continue
        now=$(cat "$n" 2>/dev/null)
        [ "$now" = "$want" ] && { ok=$((ok + 1)); continue; }
        if [ -w "$n" ] && printf '%s\n' "$want" > "$n" 2>/dev/null; then
            ok=$((ok + 1)); say "restore $n=$want (was $now)"
        else
            bad=$((bad + 1)); echo "FAIL $n -> $want (was $now)"
            say "restore_fail $n"
        fi
    done < "$MAN"
    echo "RESTORED ok=$ok fail=$bad"
    [ "$bad" = 0 ]
}

case "${1:-}" in
    create)  shift; cmd_create "$@" ;;
    verify)  cmd_verify ;;
    restore) cmd_restore ;;
    list)    [ -f "$MAN" ] && cat "$MAN" || echo "NO_MANIFEST" ;;
    *) echo "usage: $0 {create|verify|restore|list}" >&2; exit 1 ;;
esac
