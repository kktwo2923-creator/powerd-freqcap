#!/system/bin/sh
# p1_limits.sh —— P1 三件事的参考实现（提议-取最小 / 写后回读与单点回滚 / 厂商改写纠回）
#
# 设计目标：能直接搬进 shell/powerd.sh，也能用假 sysfs 单独跑通。
# 不依赖 bash：POSIX sh + busybox（cat/awk/date/sleep）。
#
# 三个能力：
#   1) propose/combine : 每个 limiter 出一个 kHz，最终取 min（含 cap 上限）
#   2) apply_cap       : 写前留底 → 写 → 回读 → 接受 clamped / 否则单点回滚
#   3) patrol          : 外部把值改回去时纠回，失败按指数退避，超过上限就停手并标记
#
# 独立运行：
#   sh p1_limits.sh selftest      # 用假 sysfs 跑全部用例
#
# 在 powerd.sh 里：
#   . "$MODDIR/code/p1_limits.sh"
#   P1_RUN=/data/adb/modules/powerd_freqcap/run

P1_RUN=${P1_RUN:-/data/adb/modules/powerd_freqcap/run}
P1_JOURNAL=${P1_JOURNAL:-$P1_RUN/caps.journal}
P1_RWSTATE=${P1_RWSTATE:-$P1_RUN/rw.state}
P1_APPLIED=${P1_APPLIED:-$P1_RUN/applied.state}

NODE_PUT_HOOK=${NODE_PUT_HOOK:-}     # 测试用：模拟"节点写不进去"
P1_MAX_FAILS=${P1_MAX_FAILS:-5}      # 连续失败多少次就停手
P1_BACKOFF_MAX=${P1_BACKOFF_MAX:-30} # 退避上限（秒）

log() { printf '%s p1 %s\n' "$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null)" "$*" >> "$P1_LOG" 2>/dev/null; }

# ---------- 节点访问（HOOOK 便于测试） ----------
_node_put() {
    if [ -n "$NODE_PUT_HOOK" ]; then "$NODE_PUT_HOOK" "$1" "$2"; return $?; fi
    printf '%s\n' "$2" > "$1" 2>/dev/null
}
_node_get() { cat "$1" 2>/dev/null; }

_p1_init() { mkdir -p "$P1_RUN" 2>/dev/null; :; }

# ---------- 1) 提议 → 取最小 ----------
# 用法：propose <名字> <khz>；combine <cap_khz>  → 输出 "<khz> <名字>"
PROPOSALS=""
propose() {
    case "$2" in ''|*[!0-9]*) return 1 ;; esac
    [ "$2" -gt 0 ] || return 1
    PROPOSALS="$PROPOSALS $1:$2"
    return 0
}

combine() {
    local cap="$1" item name khz best="" bestname="cap"
    for item in $PROPOSALS; do
        name=${item%%:*}; khz=${item##*:}
        if [ -z "$best" ] || [ "$khz" -lt "$best" ]; then best=$khz; bestname=$name; fi
    done
    if [ -n "$cap" ] && { [ -z "$best" ] || [ "$cap" -lt "$best" ]; }; then
        best=$cap; bestname="mode_cap"
    fi
    [ -n "$best" ] || return 1
    printf '%s %s\n' "$best" "$bestname"
}

# ---------- 2) 写前留底 + 回读 + 单点回滚 ----------
# 用法：apply_cap <node> <khz> [why]
# 返回：0=生效（含被内核 clamp 得更低）；1=失败并已回滚
apply_cap() {
    local node="$1" want="$2" why="${3:-}" orig mode got
    [ -e "$node" ] || return 1
    _p1_init

    # 留底（只记第一次）
    orig=$(awk -v n="$node" '$1==n{print $2; exit}' "$P1_JOURNAL" 2>/dev/null)
    if [ -z "$orig" ]; then
        orig=$(_node_get "$node")
        mode=$(stat -c '%a' "$node" 2>/dev/null); case "$mode" in ''|*[!0-7]*) mode=644 ;; esac
        printf '%s %s %s\n' "$node" "$orig" "$mode" >> "$P1_JOURNAL" 2>/dev/null
        [ -w "$node" ] || chmod 644 "$node" 2>/dev/null
    fi

    _node_put "$node" "$want"
    got=$(_node_get "$node")
    case "$got" in ''|*[!0-9]*)
        log "apply FAIL 回读异常 node=$node want=$want got=$got"
        _node_put "$node" "$orig"; return 1 ;;
    esac

    if [ "$got" = "$want" ]; then
        printf '%s %s %s\n' "$node" "$got" "$why" > "$P1_APPLIED.tmp" 2>/dev/null
        _applied_set "$node" "$got" "$why"
        log "apply OK node=$node val=$want why=${why:-none}"
        return 0
    fi
    if [ "$got" -lt "$want" ]; then          # 内核就近取档/被别的策略压得更低：接受
        _applied_set "$node" "$got" "$why"
        log "apply OK(clamped) node=$node want=$want got=$got why=${why:-none}"
        return 0
    fi
    # 回读比目标高 = 写入被拒 → 只回滚这一个节点
    _node_put "$node" "$orig"
    log "apply FAIL 被拒 node=$node want=$want got=$got 已回滚到 $orig"
    return 1
}

_applied_set() {
    local node="$1" val="$2" why="$3" f="$P1_APPLIED"
    [ -f "$f" ] || : > "$f"
    if grep -qF "$node " "$f" 2>/dev/null; then
        awk -v n="$node" -v v="$val" -v w="$why" '$1==n{print n, v, w; next} {print}' "$f" > "$f.tmp" 2>/dev/null &&
            mv -f "$f.tmp" "$f"
    else
        printf '%s %s %s\n' "$node" "$val" "$why" >> "$f"
    fi
}

# ---------- 3) 厂商改写纠回（退避 + 停手） ----------
_rw_get() { awk -v n="$1" '$1==n{print $2, $3; exit}' "$P1_RWSTATE" 2>/dev/null; }
_rw_set() {
    local node="$1" fails="$2" next="$3" f="$P1_RWSTATE"
    [ -f "$f" ] || : > "$f"
    if grep -qF "$node " "$f" 2>/dev/null; then
        awk -v n="$node" -v ff="$fails" -v nx="$next" '$1==n{print n, ff, nx; next} {print}' "$f" > "$f.tmp" 2>/dev/null &&
            mv -f "$f.tmp" "$f"
    else
        printf '%s %s %s\n' "$node" "$fails" "$next" >> "$f"
    fi
}
_rw_del() { [ -f "$P1_RWSTATE" ] && awk -v n="$1" '$1!=n' "$P1_RWSTATE" > "$P1_RWSTATE.tmp" 2>/dev/null && mv -f "$P1_RWSTATE.tmp" "$P1_RWSTATE"; }

# 用法：patrol <node> <期望值> [why]
# 返回：0=一致或纠回成功；1=本次纠回失败；2=已停手（被判为 rewritten）
patrol() {
    local node="$1" want="$2" why="${3:-patrol}" cur fails next now
    cur=$(_node_get "$node")
    case "$cur" in ''|*[!0-9]*) return 1 ;; esac

    if [ "$cur" = "$want" ]; then
        _rw_del "$node"          # 一致了就清掉退避状态
        return 0
    fi
    # 只有"比目标高"才纠回；被压得更低不管（那是别的策略更严格）
    [ "$cur" -gt "$want" ] || return 0

    set -- $(_rw_get "$node"); fails=${1:-0}; next=${2:-0}
    now=$(date +%s 2>/dev/null); case "$now" in ''|*[!0-9]*) now=0 ;; esac
    case "$fails" in ''|*[!0-9]*) fails=0 ;; esac
    case "$next" in ''|*[!0-9]*) next=0 ;; esac

    if [ "$fails" -ge "$P1_MAX_FAILS" ]; then
        log "patrol 停手 node=$node 连续失败=$fails（判定被厂商持续改写）"
        return 2
    fi
    if [ "$now" -lt "$next" ]; then
        return 1                 # 还在退避期
    fi

    if apply_cap "$node" "$want" "$why"; then
        _rw_set "$node" 0 0
        return 0
    fi

    fails=$((fails + 1))
    next=$((now + (1 << fails)))
    [ "$next" -gt $((now + P1_BACKOFF_MAX)) ] && next=$((now + P1_BACKOFF_MAX))
    _rw_set "$node" "$fails" "$next"
    log "patrol 失败 node=$node 第${fails}次，${P1_BACKOFF_MAX}s 内退避"
    return 1
}

# ---------- 自测 ----------
_selftest() {
    local T=/tmp/p1_test pass=0 fail=0
    rm -rf "$T"; mkdir -p "$T"
    P1_RUN="$T/run"; P1_JOURNAL="$P1_RUN/caps.journal"; P1_RWSTATE="$T/run/rw.state"; P1_APPLIED="$T/run/applied.state"
    P1_LOG="$T/log"; mkdir -p "$P1_RUN"

    _ck() { # name expect got
        if [ "$3" = "$2" ]; then pass=$((pass+1)); echo "PASS  $1"
        else fail=$((fail+1)); echo "FAIL  $1 期望[$2] 实际[$3]"; fi
    }

    # --- 1) combine ---
    PROPOSALS=""; propose cold 2400000; propose ladder 1800000; propose follow 2600000
    r=$(combine 2800000); _ck "combine 取最小" "1800000 ladder" "$r"
    r=$(combine 1500000); _ck "combine 受 mode_cap 限制" "1500000 mode_cap" "$r"
    PROPOSALS=""; r=$(combine 2000000); _ck "combine 无提议" "2000000 mode_cap" "$r"

    # --- 2) apply_cap 正常 ---
    n="$T/max0"; printf '3000000\n' > "$n"
    apply_cap "$n" 2400000 cold >/dev/null 2>&1; rc=$?
    _ck "apply 正常返回" 0 "$rc"
    _ck "apply 写入生效" 2400000 "$(_node_get "$n")"
    _ck "apply 留底原值" "3000000" "$(awk '{print $2}' "$P1_JOURNAL")"

    # --- 3) 被内核 clamp（写 2500000 实际落 2400000）---
    n="$T/clamp"; printf '3000000\n' > "$n"
    _clamp_hook() { printf '%s\n' 2400000 > "$1"; }   # 无论写什么都落 2400000
    NODE_PUT_HOOK=_clamp_hook apply_cap "$n" 2500000 ladder >/dev/null 2>&1; rc=$?
    NODE_PUT_HOOK=""
    _ck "apply 接受 clamped" 0 "$rc"

    # --- 4) 写入被拒 → 单点回滚 ---
    n="$T/deny"; printf '3000000\n' > "$n"
    _deny_hook() { :; }                               # 吞掉写入
    NODE_PUT_HOOK=_deny_hook apply_cap "$n" 2000000 follow >/dev/null 2>&1; rc=$?
    NODE_PUT_HOOK=""
    _ck "apply 被拒返回失败" 1 "$rc"
    _ck "apply 被拒已回滚" 3000000 "$(_node_get "$n")"

    # --- 5) patrol：厂商改成更高的值 → 纠回 ---
    n="$T/patrol"; printf '3000000\n' > "$n"; apply_cap "$n" 2000000 base >/dev/null 2>&1
    printf '2800000\n' > "$n"                          # 模拟厂商改写
    patrol "$n" 2000000 vendor >/dev/null 2>&1; rc=$?
    _ck "patrol 纠回成功" 0 "$rc"
    _ck "patrol 纠回后值" 2000000 "$(_node_get "$n")"

    # --- 6) patrol：一直被拒 → 退避到停手 ---
    n="$T/stop"; printf '3000000\n' > "$n"; apply_cap "$n" 2000000 base >/dev/null 2>&1
    printf '2800000\n' > "$n"
    _deny2() { :; }
    NODE_PUT_HOOK=_deny2
    P1_MAX_FAILS=3
    i=0; lastrc=0
    while [ $i -lt 4 ]; do
        # 跳过退避期：把 next 清零
        _rw_set "$n" "$i" 0
        patrol "$n" 2000000 vendor >/dev/null 2>&1; lastrc=$?
        i=$((i+1))
    done
    NODE_PUT_HOOK=""
    _ck "patrol 超限停手" 2 "$lastrc"
    _ck "patrol 原始值保留" 3000000 "$(awk '$1=="'"$n"'"{print $2}' "$P1_JOURNAL")"

    echo "----"
    echo "通过 $pass 项，失败 $fail 项"
    [ "$fail" = 0 ]
}

case "${1:-}" in
    selftest) _selftest ;;
    "") : ;;
    *) echo "usage: $0 [selftest]" >&2; exit 2 ;;
esac
