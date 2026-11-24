#!/system/bin/sh
# rq_state_writer.sh —— 原子写状态文件（带 stseq 单调递增、end=1 收尾）
#
# 用法:
#   printf 'scene=game\nbigcur=2400000\n' | rq_state_writer.sh
#
# 环境变量:
#   RQ_STATE       状态文件路径，默认 $MODDIR/run/status
#   RQ_SEQ_FILE    序号文件，默认同目录 .stseq
#   RQ_STATE_VER   版本号（可选，会写成 ver=...）
#
# 与 04-状态与命令协议.md 对应：读者必须读到 end=1 才认为快照完整；
# stseq 只增不减，App 通过它判断"状态是否前进"。

MODDIR=${RQ_MODDIR:-/data/adb/modules/powerd_freqcap}
STATE=${RQ_STATE:-$MODDIR/run/status}
SEQ=${RQ_SEQ_FILE:-$(dirname "$STATE")/.stseq}
VER=${RQ_STATE_VER:-}

mkdir -p "$(dirname "$STATE")" 2>/dev/null

# 读上一次的序号
last=0
[ -f "$SEQ" ] && read -r last < "$SEQ" 2>/dev/null
case "$last" in ''|*[!0-9]*) last=0 ;; esac
seq=$((last + 1))
printf '%s\n' "$seq" > "$SEQ" 2>/dev/null

tmp="$STATE.new.$$"

{
    [ -n "$VER" ] && printf 'ver=%s\n' "$VER"
    printf 'ts=%s\n' "$(date +%s)"
    printf 'stseq=%s\n' "$seq"
    printf 'alive=1\n'
    # 主体：过滤掉空行与非法行，避免把半截内容写进去
    while IFS= read -r line || [ -n "$line" ]; do
        line=$(printf '%s' "$line" | tr -d '\r')
        case "$line" in ''|'#'*) continue ;; esac
        case "$line" in *=*) printf '%s\n' "$line" ;; esac
    done
    printf 'end=1\n'
} > "$tmp" 2>/dev/null || { rm -f "$tmp"; echo "ERR write_failed" >&2; exit 1; }

# 原子替换：读者要么看到旧的完整文件，要么看到新的完整文件
mv -f "$tmp" "$STATE" || { rm -f "$tmp"; echo "ERR rename_failed" >&2; exit 2; }

echo "OK stseq=$seq"
exit 0
