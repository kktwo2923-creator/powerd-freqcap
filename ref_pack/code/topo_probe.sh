#!/system/bin/sh
# topo_probe.sh —— CPU 拓扑验证 + 频点上限定标（P0-1 / P0-2 参考实现）
#
# 这是可以直接粘进 shell/powerd.sh 的实现（也可单独 source）。
# 不依赖 busybox 之外的任何东西：只用 cat / ls / wc / sort / awk。
#
# 用法（独立运行，便于用假 sysfs 测试）：
#   topo_probe.sh probe  <cpufreq_dir> [strict]   # 输出 KEY=VALUE，退出码 0=可接管
#   topo_probe.sh maxf   <policy_dir>             # 输出 "maxf source"
#
# 在 powerd.sh 里这样接：
#   . /path/to/topo_probe.sh
#   if topo_ok=$(topo_probe "$CPUFREQ" "${TOPO_STRICT:-0}"); then CPU_TOPO_OK=1; else CPU_TOPO_OK=0; fi
#
# 判定规则（对应 11-P0改造方案.md §1.2）：
#   1) 必须能枚举到 >=2 个 policy
#   2) 每个 policy 必须有 related_cpus 或 affected_cpus
#   3) 同一个 CPU 不能出现在两个 policy（重叠 = 拓扑不可信）
#   4) 在线 CPU 必须都有归属（遗漏 = 拓扑不完整）
#   5) scaling_available_frequencies 必须可读（可关：TOPO_REQUIRE_TABLE=0）
# 失败时的行为由 strict 决定：
#   strict=0（默认）：只告警，仍允许接管（TOPO_STRICT 灰度用）
#   strict=1        ：直接判定不可接管

CPUFREQ_DEFAULT=/sys/devices/system/cpu/cpufreq

# "0-3,5" -> "0 1 2 3 5"
cpus_expand() {
    printf '%s' "$1" | awk -F, '{
        for (i = 1; i <= NF; i++) {
            n = $i
            if (n ~ /^[0-9]+-[0-9]+$/) {
                split(n, a, "-")
                for (j = a[1]; j <= a[2]; j++) printf "%s ", j
            } else if (n ~ /^[0-9]+$/) printf "%s ", n
        }
    }'
}

# 一个 policy 目录的核列表：优先 related_cpus，回退 affected_cpus
policy_cpus() {
    local d="$1" v=""
    [ -r "$d/related_cpus" ]  && v=$(cat "$d/related_cpus" 2>/dev/null)
    [ -z "$v" ] && [ -r "$d/affected_cpus" ] && v=$(cat "$d/affected_cpus" 2>/dev/null)
    printf '%s' "$v"
}

# 上限：available 的最大值优先（cpuinfo 有时是标称值）
policy_maxf() {
    local d="$1" ci="" av=""
    ci=$(cat "$d/cpuinfo_max_freq" 2>/dev/null)
    case "$ci" in ''|*[!0-9]*) ci=0 ;; esac
    if [ -r "$d/scaling_available_frequencies" ]; then
        av=$(tr ' ' '\n' < "$d/scaling_available_frequencies" 2>/dev/null | grep -E '^[0-9]+$' | sort -n | tail -n1)
    fi
    case "$av" in ''|*[!0-9]*) av=0 ;; esac
    if [ "$av" -gt 0 ] && [ "$av" != "$ci" ]; then
        printf '%s avail\n' "$av"
    elif [ "$ci" -gt 0 ]; then
        printf '%s cpuinfo\n' "$ci"
    else
        printf '0 none\n'
    fi
}

# HW_CAPS 对账：conf 里写的 policy 名/覆盖值是否在本机真实存在
# 用法：hwcaps_audit <cpufreq_dir> "<policy0:3628800 policy6:4608000>"
# 输出：hwcap_ok=0|1、hwcap_miss=... 、hwcap_not_in_table=...
hwcaps_audit() {
    local dir="$1" caps="$2" item pol val d ok=1 av
    for item in $caps; do
        pol=${item%%:*}; val=${item##*:}
        d="$dir/$pol"
        if [ ! -d "$d" ]; then
            echo "hwcap_miss=$pol"
            ok=0
            continue
        fi
        case "$val" in ''|*[!0-9]*) continue ;; esac
        if [ -r "$d/scaling_available_frequencies" ]; then
            av=$(tr ' ' '\n' < "$d/scaling_available_frequencies" | grep -c -x "$val")
            [ "$av" -ge 1 ] || { echo "hwcap_not_in_table=$pol:$val"; ok=0; }
        fi
    done
    echo "hwcap_ok=$ok"
    [ "$ok" = "1" ]
}

# 主校验：输出 KEY=VALUE，全部以 topo_ 前缀
topo_probe() {
    local dir="${1:-$CPUFREQ_DEFAULT}"
    local strict="${2:-0}"
    local require_table="${TOPO_REQUIRE_TABLE:-1}"
    local d pol cpus n=0 ok=1 warn=0 seen="" dup=0 maxpol="" maxf=0

    if [ ! -d "$dir" ]; then
        echo "topo_ok=0"; echo "topo_reason=no_cpufreq_dir"; return 1
    fi

    for d in "$dir"/policy*; do
        [ -d "$d" ] || continue
        pol=${d##*/}
        n=$((n + 1))
        cpus=$(policy_cpus "$d")
        if [ -z "$cpus" ]; then
            echo "topo_note=${pol}:no_cpu_list"
            ok=0
            continue
        fi
        # 重叠检测
        for c in $(cpus_expand "$cpus"); do
            case " $seen " in
                *" $c "*) dup=1; echo "topo_note=cpu${c}_overlap" ;;
                *) seen="$seen $c" ;;
            esac
        done
        # 频点表
        if [ "$require_table" = "1" ] && [ ! -r "$d/scaling_available_frequencies" ]; then
            echo "topo_note=${pol}:no_available_table"
            ok=0
        fi
        # 最高频 policy（用于核数合理性提示）
        m=$(policy_maxf "$d"); m=${m%% *}
        case "$m" in ''|*[!0-9]*) m=0 ;; esac
        if [ "$m" -gt "$maxf" ]; then maxf=$m; maxpol=$pol; fi
    done

    [ "$n" -ge 2 ] || { echo "topo_note=only_${n}_policy"; ok=0; }
    [ "$dup" = "0" ] || ok=0

    # 在线 CPU 必须都有归属（真机路径：$CPUFREQ/../online；测试可用 TOPO_ONLINE_FILE 覆盖）
    online_file="${TOPO_ONLINE_FILE:-$dir/../online}"
    if [ -r "$online_file" ]; then
        for c in $(cpus_expand "$(cat "$online_file" 2>/dev/null)"); do
            case " $seen " in
                *" $c "*) ;;
                *) echo "topo_note=cpu${c}_unassigned"; ok=0 ;;
            esac
        done
    fi

    # 超大核簇核数（仅提示，不判失败）
    if [ -n "$maxpol" ]; then
        mc=$(policy_cpus "$dir/$maxpol" | awk -F, '{n=0; for(i=1;i<=NF;i++){ if($i ~ /^[0-9]+-[0-9]+$/){split($i,a,"-"); n+=a[2]-a[1]+1} else n++ } print n}')
        [ "${mc:-0}" -le 2 ] || { echo "topo_note=${maxpol}:${mc}_cores_maybe_not_prime"; warn=1; }
    fi

    # ok      = 原始校验结果（拓扑是否可信）
    # gate    = 最终是否接管（strict=1 时等于 ok；strict=0 时恒为 1，只告警）
    gate=$ok
    [ "$strict" = "1" ] || gate=1

    echo "topo_valid=$ok"
    echo "topo_ok=$gate"
    echo "topo_policies=$n"
    echo "topo_prime=${maxpol:-none}"
    echo "topo_prime_max=${maxf:-0}"
    echo "topo_warn=$warn"
    echo "topo_strict=$strict"

    [ "$gate" = "1" ]
}

# ---- 独立运行入口（方便用假 sysfs 测试）----
if [ "$(basename "$0")" = "topo_probe.sh" ] && [ $# -gt 0 ]; then
    case "$1" in
        probe) shift; topo_probe "$@"; exit $? ;;
        maxf)  shift; policy_maxf "$1"; exit 0 ;;
        audit) shift; hwcaps_audit "$1" "$2"; exit $? ;;
        *) echo "usage: $0 {probe <cpufreq_dir> [strict] | maxf <policy_dir> | audit <cpufreq_dir> \"caps\"}" >&2; exit 2 ;;
    esac
fi
