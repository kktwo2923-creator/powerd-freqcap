#!/bin/sh
# 端到端功能验证：用假的 cpufreq 目录与假的 /proc/stat 驱动 powerd-core
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="${POWERD_BIN:-$ROOT/build/powerd-core}"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# 假 sysfs：policy0(0-3) / policy3(4-7)
for p in policy0 policy3; do
  mkdir -p "$TMP/cpufreq/$p"
  echo "1000000 900000 800000 700000 600000" > "$TMP/cpufreq/$p/scaling_available_frequencies"
  echo "1000000" > "$TMP/cpufreq/$p/cpuinfo_max_freq"
  echo "600000"  > "$TMP/cpufreq/$p/cpuinfo_min_freq"
  # 初始 max 故意低于硬件 max，验证退出恢复的是启动快照而非硬件上限
  echo "900000" > "$TMP/cpufreq/$p/scaling_max_freq"
  echo "600000"  > "$TMP/cpufreq/$p/scaling_min_freq"
  echo "schedutil" > "$TMP/cpufreq/$p/scaling_governor"
done
echo "0 1 2 3" > "$TMP/cpufreq/policy0/affected_cpus"
echo "4 5 6 7" > "$TMP/cpufreq/policy3/affected_cpus"

# 假 /proc/stat：第一份为基线，第二份模拟高负载
cat > "$TMP/stat_a" <<EOF
cpu0 100 0 100 900 0 0 0 0
cpu1 100 0 100 900 0 0 0 0
cpu2 100 0 100 900 0 0 0 0
cpu3 100 0 100 900 0 0 0 0
cpu4 100 0 100 900 0 0 0 0
cpu5 100 0 100 900 0 0 0 0
cpu6 100 0 100 900 0 0 0 0
cpu7 100 0 100 900 0 0 0 0
EOF
cat > "$TMP/stat_b" <<EOF
cpu0 500 0 400 900 0 0 0 0
cpu1 500 0 400 900 0 0 0 0
cpu2 500 0 400 900 0 0 0 0
cpu3 500 0 400 900 0 0 0 0
cpu4 500 0 400 900 0 0 0 0
cpu5 500 0 400 900 0 0 0 0
cpu6 500 0 400 900 0 0 0 0
cpu7 500 0 400 900 0 0 0 0
EOF

# 用一个小 python 包装，让 /proc/stat 路径随读取次数切换
cat > "$TMP/fake_stat.py" <<'PYEOF'
import sys, os
src = sys.argv[1]; dst = sys.argv[2]
count_file = dst + ".n"
n = 0
if os.path.exists(count_file):
    n = int(open(count_file).read().strip() or "0")
open(count_file, "w").write(str(n + 1))
# 前 1 次给基线，之后给高负载
use = src if n == 0 else sys.argv[3]
open(dst, "w").write(open(use).read())
PYEOF

echo "--- 1) 加载配置 + dry-run 单次 ---"
"$BIN" --config "$ROOT/powerd.conf" --dry-run --once \
  --set POWERD_CPUBUS_ROOT="$TMP/cpufreq" \
  --set POWERD_PROC_STAT="$TMP/stat_a" --set ORIG_FROM_NODE=1 \
  --set AUX_MIN_DWELL_SEC=0 --set AUX_SAMPLE_MS=100 \
  --log-level debug 2>&1 | sed 's/^/    /'

echo "--- 2) 真实写入（非 dry-run）到假 sysfs ---"
"$BIN" --config "$ROOT/powerd.conf" --once \
  --set POWERD_CPUBUS_ROOT="$TMP/cpufreq" \
  --set POWERD_PROC_STAT="$TMP/stat_a" --set ORIG_FROM_NODE=1 \
  --set AUX_MIN_DWELL_SEC=0 --set ORIG_LEDGER="$TMP/ledger_step2" 2>&1 | sed 's/^/    /'
echo "    policy0/scaling_max_freq = $(cat "$TMP/cpufreq/policy0/scaling_max_freq")"
echo "    policy3/scaling_max_freq = $(cat "$TMP/cpufreq/policy3/scaling_max_freq")"
[ "$(cat "$TMP/cpufreq/policy0/scaling_max_freq")" = 900000 ]
[ "$(cat "$TMP/cpufreq/policy3/scaling_max_freq")" = 900000 ]
echo "    初始 current_max 已在一次运行退出后恢复"

echo "--- 3) SIGTERM 优雅退出 ---"
"$BIN" --config "$ROOT/powerd.conf" \
  --set POWERD_CPUBUS_ROOT="$TMP/cpufreq" \
  --set POWERD_PROC_STAT="$TMP/stat_a" --set ORIG_FROM_NODE=1 \
  --set AUX_SAMPLE_MS=200 > "$TMP/log.txt" 2>&1 &
PID=$!
# 等真正启动（固定 sleep 1 在慢盘/慢机器上会 kill 在启动前，后面变成假通过）
i=0
while [ "$i" -lt 60 ]; do
  grep -q "powerd 启动" "$TMP/log.txt" 2>/dev/null && break
  sleep 0.1; i=$((i + 1))
done
kill -TERM $PID
wait $PID && echo "    exit code = 0 (正常退出)" || echo "    exit code = $?"
tail -3 "$TMP/log.txt" | sed 's/^/    /'

echo "--- 4) SIGTERM 退出后必须恢复初始 max（非硬件 max） ---"
[ "$(cat "$TMP/cpufreq/policy0/scaling_max_freq")" = 900000 ] || {
  echo "    FAIL: policy0 退出后 = $(cat "$TMP/cpufreq/policy0/scaling_max_freq")，期望 900000"; exit 1; }
[ "$(cat "$TMP/cpufreq/policy3/scaling_max_freq")" = 900000 ] || {
  echo "    FAIL: policy3 退出后 = $(cat "$TMP/cpufreq/policy3/scaling_max_freq")，期望 900000"; exit 1; }
echo "    policy0/scaling_max_freq = $(cat "$TMP/cpufreq/policy0/scaling_max_freq") (初始值)"
echo "    policy3/scaling_max_freq = $(cat "$TMP/cpufreq/policy3/scaling_max_freq") (初始值)"

echo "--- 5) 回归：运行中确实写入了限频值（证明上面的恢复不是空操作） ---"
echo "900000" > "$TMP/cpufreq/policy0/scaling_max_freq"
echo "900000" > "$TMP/cpufreq/policy3/scaling_max_freq"
"$BIN" --config "$ROOT/powerd.conf" \
  --set POWERD_CPUBUS_ROOT="$TMP/cpufreq" \
  --set POWERD_PROC_STAT="$TMP/stat_a" --set ORIG_FROM_NODE=1 \
  --set AUX_FLOOR=30 --set AUX_MIN_DWELL_SEC=0 --set AUX_SAMPLE_MS=200 \
  --set CPU_PCT_BIG=30 --set CPU_PCT_MID=30 --set CPU_PCT_MID2=30 --set CPU_PCT_LITTLE=30 \
  --set ORIG_LEDGER="$TMP/ledger_step5" > "$TMP/log2.txt" 2>&1 &
PID=$!
# 轮询等首轮写入完成（不再用固定 sleep：慢环境下会读在写入之前，假红）
MID=900000
i=0
while [ "$i" -lt 80 ]; do
  MID=$(cat "$TMP/cpufreq/policy0/scaling_max_freq")
  [ "$MID" != 900000 ] && break
  sleep 0.1; i=$((i + 1))
done
echo "    运行中 policy0/scaling_max_freq = $MID"
kill -TERM $PID
wait $PID || true
AFTER=$(cat "$TMP/cpufreq/policy0/scaling_max_freq")
echo "    退出后 policy0/scaling_max_freq = $AFTER"
[ "$MID" != 900000 ] || { echo "    FAIL: 运行中未发生限频写入，无法验证恢复路径"; exit 1; }
[ "$AFTER" = 900000 ] || { echo "    FAIL: 退出后未恢复初始 max (得到 $AFTER)"; exit 1; }
echo "    OK: 运行中被限频到 $MID，退出后恢复为 900000"

echo "--- 6) 只写 max：全程不得改 scaling_min_freq ---"
# 把下限抬到目标上限之上：旧版（v1.3.3）会把 min 一起压到 600000，现在必须原样不动
echo "900000" > "$TMP/cpufreq/policy0/scaling_min_freq"
echo "900000" > "$TMP/cpufreq/policy3/scaling_min_freq"
echo "900000" > "$TMP/cpufreq/policy0/scaling_max_freq"
echo "900000" > "$TMP/cpufreq/policy3/scaling_max_freq"
"$BIN" --config "$ROOT/powerd.conf" \
  --set POWERD_CPUBUS_ROOT="$TMP/cpufreq" \
  --set POWERD_PROC_STAT="$TMP/stat_a" --set ORIG_FROM_NODE=1 \
  --set AUX_SAMPLE_MS=200 > "$TMP/log3.txt" 2>&1 &
PID=$!
i=0
while [ "$i" -lt 60 ]; do
  grep -q "powerd 启动" "$TMP/log3.txt" 2>/dev/null && break
  sleep 0.1; i=$((i + 1))
done
MIN_RUN=$(cat "$TMP/cpufreq/policy0/scaling_min_freq")
MAX_RUN=$(cat "$TMP/cpufreq/policy0/scaling_max_freq")
kill -TERM $PID
wait $PID || true
MIN_END=$(cat "$TMP/cpufreq/policy0/scaling_min_freq")
echo "    运行中 min=$MIN_RUN max=$MAX_RUN，退出后 min=$MIN_END"
[ "$MIN_RUN" = 900000 ] || { echo "    FAIL: 运行中 scaling_min_freq 被改成 $MIN_RUN（只允许写 max）"; exit 1; }
[ "$MIN_END" = 900000 ] || { echo "    FAIL: 退出后 scaling_min_freq 被改成 $MIN_END（只允许写 max）"; exit 1; }
[ "$MAX_RUN" = 900000 ] || { echo "    FAIL: 下限高于目标时应跳过写入，max 却被改成 $MAX_RUN"; exit 1; }
echo "    OK: min 全程 900000 未被修改，下限高于目标时按策略跳过"
