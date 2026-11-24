#!/system/bin/sh
# rq_cpuset_guard.sh —— cpuset 安全写入（带最小核数保护 + 原值恢复）
#
# 用法:
#   rq_cpuset_guard.sh get   <group>          # 读当前 cpus，并在首次调用时保存原值
#   rq_cpuset_guard.sh set   <group> <cpus>   # 校验后写入
#   rq_cpuset_guard.sh restore <group>        # 写回原值
#   rq_cpuset_guard.sh restore-all            # 恢复全部有快照的组
#
# group: top-app | foreground | system | background
#
# 保护规则（对应 05-稳定性清单 第 4 条）:
#   top-app / foreground : 至少 4 个核，且必须包含 CPU0
#   system               : 至少 2 个核，且必须包含 CPU0
#   background           : 至少 1 个核
#   任何组都不允许空集
#
# 快照目录: $RQ_RUN_DIR/cpuset （默认 /data/adb/modules/powerd_freqcap/run/cpuset）

MODDIR=${RQ_MODDIR:-/data/adb/modules/powerd_freqcap}
RUN=${RQ_RUN_DIR:-$MODDIR/run}
SNAP="$RUN/cpuset"
BASE=${RQ_CPUSET_BASE:-/dev/cpuset}

mkdir -p "$SNAP" 2>/dev/null

count_cpus() {
    # 支持 "0-3,5" 这种格式
    printf '%s' "$1" | awk -F, '{
        n = 0
        for (i = 1; i <= NF; i++) {
            if ($i ~ /^[0-9]+-[0-9]+$/) {
                split($i, a, "-"); n += (a[2] - a[1] + 1)
            } else if ($i ~ /^[0-9]+$/) n += 1
        }
        print n
    }'
}

has_cpu() {
    printf '%s' "$2" | awk -F, -v want="$1" '{
        for (i = 1; i <= NF; i++) {
            if ($i ~ /^[0-9]+-[0-9]+$/) {
                split($i, a, "-"); if (want >= a[1] && want <= a[2]) { print "1"; exit }
            } else if ($i == want) { print "1"; exit }
        }
        print "0"
    }'
}

min_cores() {
    case "$1" in
        top-app|foreground) echo 4 ;;
        system) echo 2 ;;
        background) echo 1 ;;
        *) echo 1 ;;
    esac
}

validate() { # $1=group $2=cpus
    local g="$1" c="$2" n
    [ -n "$c" ] || { echo "REJECT empty"; return 1; }
    case "$c" in *[!0-9,-]*) echo "REJECT bad_chars"; return 1 ;; esac

    n=$(count_cpus "$c")
    [ "$n" -ge "$(min_cores "$g")" ] || { echo "REJECT too_few:$n"; return 1; }

    case "$g" in
        top-app|foreground|system)
            [ "$(has_cpu 0 "$c")" = "1" ] || { echo "REJECT no_cpu0"; return 1; } ;;
    esac
    return 0
}

case "${1:-}" in
    get)
        g="${2:?group}"
        f="$BASE/$g/cpus"
        [ -r "$f" ] || { echo "ERR no_cpuset:$g"; exit 2; }
        cur=$(cat "$f" 2>/dev/null)
        if [ ! -f "$SNAP/$g" ]; then printf '%s\n' "$cur" > "$SNAP/$g"; fi
        printf '%s\n' "$cur"
        ;;

    set)
        g="${2:?group}"; c="${3:?cpus}"
        f="$BASE/$g/cpus"
        [ -w "$f" ] || { echo "ERR not_writable:$g"; exit 2; }
        if ! validate "$g" "$c"; then exit 3; fi

        # 首次写之前保存原值
        if [ ! -f "$SNAP/$g" ]; then cat "$f" > "$SNAP/$g" 2>/dev/null; fi

        printf '%s\n' "$c" > "$f" 2>/dev/null || { echo "ERR write_failed"; exit 4; }
        now=$(cat "$f" 2>/dev/null)
        if [ "$now" != "$c" ]; then
            echo "ERR readback_mismatch:$now"
            # 单点回滚
            [ -f "$SNAP/$g" ] && cat "$SNAP/$g" > "$f" 2>/dev/null
            exit 5
        fi
        echo "OK $g=$c"
        ;;

    restore)
        g="${2:?group}"
        [ -f "$SNAP/$g" ] || { echo "SKIP no_snapshot:$g"; exit 0; }
        printf '%s\n' "$(cat "$SNAP/$g")" > "$BASE/$g/cpus" 2>/dev/null \
            && echo "RESTORED $g=$(cat "$SNAP/$g")" \
            || { echo "ERR restore_failed:$g"; exit 6; }
        ;;

    restore-all)
        rc=0
        for f in "$SNAP"/*; do
            [ -f "$f" ] || continue
            g=${f##*/}
            sh "$0" restore "$g" || rc=1
        done
        [ "$rc" = 0 ] && echo "RESTORE_ALL_OK" || echo "RESTORE_ALL_FAILED"
        exit "$rc"
        ;;

    *)
        echo "usage: $0 {get|set|restore|restore-all} [group] [cpus]" >&2
        exit 1 ;;
esac
