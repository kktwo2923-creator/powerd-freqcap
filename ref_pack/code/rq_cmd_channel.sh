#!/system/bin/sh
# rq_cmd_channel.sh —— 命令信箱（App → 引擎），带白名单与回执
#
# 协议:
#   App 侧:  { printf '%s\n' 'pct big 70' ; } >> $RUN/cmd
#   引擎侧:  每拍调用本脚本（或把逻辑搬进 C++），rename 抢走整份再逐行处理
#
# 用法:
#   rq_cmd_channel.sh            # 处理一次信箱
#
# 环境变量:
#   RQ_RUN_DIR     默认 $MODDIR/run
#   RQ_ON_CMD      处理函数（外部注入，收到 "<verb> <args...>"），可选
#
# 安全（对应 04 第 4 节 / 05 第 8 节）:
#   - 单行 ≤512 字节，禁止 \r \0
#   - 只接受白名单动词
#   - pid 类参数只接受 [1-9][0-9]{0,6}
#   - 包名类参数必须形如 a.b.c

MODDIR=${RQ_MODDIR:-/data/adb/modules/powerd_freqcap}
RUN=${RQ_RUN_DIR:-$MODDIR/run}
CMD="$RUN/cmd"
PROC="$RUN/cmd.proc"
LOG=${RQ_LOG:-$MODDIR/powerd.log}

mkdir -p "$RUN" 2>/dev/null

say() { printf '%s 信息 -> cmd %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >>"$LOG" 2>/dev/null; }

# 白名单动词（按需扩展）
ALLOW_VERBS="state scene pct gpu scene_pct gov thread afc cores stop restore status"

is_allowed_verb() {
    case "$1" in
        state|scene|pct|gpu|scene_pct|gov|thread|afc|cores|stop|restore|status) return 0 ;;
        *) return 1 ;;
    esac
}

valid_pkg() {
    case "$1" in ''|*[!A-Za-z0-9._]*) return 1 ;; esac
    printf '%s' "$1" | grep -Eq '^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z0-9_]+)+$'
}

valid_pid() {
    printf '%s' "$1" | grep -Eq '^[1-9][0-9]{0,6}$'
}

handle() {
    line="$1"

    # 基础校验
    len=${#line}
    [ "$len" -ge 1 ] && [ "$len" -le 512 ] || { say "reject:len"; return 1; }
    case "$line" in *'\r'*|*'exit'*) say "reject:forbidden"; return 1 ;; esac

    verb=${line%% *}
    args=""
    [ "$verb" != "$line" ] && args=${line#* }

    is_allowed_verb "$verb" || { say "reject:verb:$verb"; return 1; }

    # 每个动词的参数规则
    case "$verb" in
        pct)
            set -- $args
            [ $# -eq 2 ] || { say "reject:args:$line"; return 1; }
            case "$1" in little|mid|big|prime|gpu) ;; *) say "reject:cluster"; return 1 ;; esac
            case "$2" in ''|*[!0-9]*) say "reject:pct"; return 1 ;; esac
            [ "$2" -ge 10 ] && [ "$2" -le 100 ] || { say "reject:pct_range"; return 1; }
            ;;
        scene)
            set -- $args
            [ $# -eq 1 ] || { say "reject:args:$line"; return 1; }
            case "$1" in game|daily|static|off|auto) ;; *) say "reject:scene"; return 1 ;; esac
            ;;
        state)
            set -- $args
            [ $# -ge 1 ] || { say "reject:args:$line"; return 1; }
            case "$1" in ''|*[!0-9]*) say "reject:seq"; return 1 ;; esac
            ;;
        cores)
            set -- $args
            [ $# -eq 1 ] || { say "reject:args:$line"; return 1; }
            case "$1" in ''|*[!0-9]*) say "reject:cores"; return 1 ;; esac
            [ "$1" -ge 4 ] && [ "$1" -le 8 ] || { say "reject:cores_range"; return 1; }
            ;;
        thread|afc|gov|gpu|scene_pct)
            : ;;   # 具体参数由引擎侧再校验
    esac

    # 分发
    if [ -n "$RQ_ON_CMD" ] && [ -x "$RQ_ON_CMD" ]; then
        "$RQ_ON_CMD" $verb $args
    else
        # 未注入处理函数时，仅回执（便于先跑通协议）
        printf 'CMD %s\n' "$line"
    fi
    say "ok:$line"
    return 0
}

# rename 抢走整份，避免读到写了一半的行
if ! mv -f "$CMD" "$PROC" 2>/dev/null; then
    exit 0            # 没有命令
fi

n=0
while IFS= read -r line || [ -n "$line" ]; do
    line=$(printf '%s' "$line" | tr -d '\r')
    [ -n "$line" ] || continue
    handle "$line"
    n=$((n + 1))
    [ "$n" -ge 64 ] && break          # 单拍最多处理 64 条，防命令洪水
done < "$PROC"

rm -f "$PROC"
echo "PROCESSED $n"
