#!/system/bin/sh
# rq_freq_align.sh —— 把"目标频率"向上对齐到本机真实频点
#
# 用法:
#   rq_freq_align.sh <policy_dir> <target_khz>
#   rq_freq_align.sh /sys/devices/system/cpu/cpufreq/policy4 2400000
#
# 输出（stdout，一行）:
#   <aligned_khz> <source>
#   source: avail=来自 scaling_available_frequencies
#           caps =来自 cpuinfo_min/max_freq 的比例近似（无法保证是真实频点）
#           none =读不到任何信息（调用方应放弃本次调节）
#
# 说明:
#   - 若晴 V11.14 的规则是「向上对齐本簇可用频点」：目标 2400 而本机档位是 1708/2112/2500，
#     则取 2500（宁可高一档，不要因为取低一档导致压不住）。
#   - 对齐后仍需由调用方 clamp 到 [min, cap]，本脚本不负责夹取。

POLICY="$1"
TARGET="$2"

case "$TARGET" in ''|*[!0-9]*) echo "0 none"; exit 2 ;; esac
[ -d "$POLICY" ] || { echo "0 none"; exit 2; }

AVAIL="$POLICY/scaling_available_frequencies"

if [ -r "$AVAIL" ]; then
    # 从小到大取第一个 >= TARGET 的
    BEST=$(tr ' ' '\n' < "$AVAIL" | grep -E '^[0-9]+$' | sort -n | awk -v t="$TARGET" '
        $1 >= t { print $1; exit }
    ')
    if [ -n "$BEST" ]; then
        echo "$BEST avail"
        exit 0
    fi
    # 目标超过最高档 → 取最高档
    MAX=$(tr ' ' '\n' < "$AVAIL" | grep -E '^[0-9]+$' | sort -n | tail -n1)
    if [ -n "$MAX" ]; then
        echo "$MAX avail"
        exit 0
    fi
fi

# 没有档位表：用 max 的比例近似（不保证真实存在，调用方要标记 aligned=0）
MAXF=$(cat "$POLICY/cpuinfo_max_freq" 2>/dev/null)
case "$MAXF" in ''|*[!0-9]*) echo "0 none"; exit 3 ;; esac

# 粗对齐到 100 MHz 网格，且不超过 max
ALIGNED=$(( (TARGET + 99999) / 100000 * 100000 ))
[ "$ALIGNED" -gt "$MAXF" ] && ALIGNED="$MAXF"
echo "$ALIGNED caps"
exit 0
