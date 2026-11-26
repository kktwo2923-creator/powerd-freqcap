#!/bin/sh
# 崩溃恢复回归（SIGKILL / 断电场景）。
#
# 守两个历史 bug：
#   1. 账本 <conf>.originals 写完后立刻被当成"上次异常退出残留"读回来再 unlink，
#      于是账本永不落地，异常退出恢复形同虚设，退出时还写回更低值（"越用越低"）。
#   2. run/gov.saved 在写账循环里被 unlink，调速器崩溃恢复是死代码。
#
# 断言：
#   A. 首次启动后账本存在，且记录的是启动时的 scaling_max_freq（900000）
#   B. governor 账本存在
#   C. SIGKILL 后账本仍在
#   D. 重启时按账本还原（日志出现"检测到上次未正常退出"）
#   E. 重启后新账本仍记录 900000（不是被压低的残留值）—— 这是"越用越低"的回归点
#   F. 运行中确实限频到 600000，SIGTERM 退出后恢复 900000
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="${POWERD_BIN:-$ROOT/build/powerd-core}"
[ -x "$BIN" ] || { echo "缺少 $BIN（先在 dore/ 下 cmake --build）"; exit 1; }
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$TMP/mod/run"
for p in policy0 policy3; do
  mkdir -p "$TMP/cpufreq/$p"
  echo "1000000 900000 800000 700000 600000" > "$TMP/cpufreq/$p/scaling_available_frequencies"
  echo "1000000" > "$TMP/cpufreq/$p/cpuinfo_max_freq"
  echo "600000"  > "$TMP/cpufreq/$p/cpuinfo_min_freq"
  echo "900000"  > "$TMP/cpufreq/$p/scaling_max_freq"
  echo "600000"  > "$TMP/cpufreq/$p/scaling_min_freq"
  echo "performance" > "$TMP/cpufreq/$p/scaling_governor"
done
echo "0 1 2 3" > "$TMP/cpufreq/policy0/affected_cpus"
echo "4 5 6 7" > "$TMP/cpufreq/policy3/affected_cpus"

CONF="$TMP/mod/powerd.conf"
cat > "$CONF" <<EOF
CPU_PCT_BIG=60
CPU_PCT_MID=60
CPU_PCT_MID2=60
CPU_PCT_LITTLE=60
CPU_GOVERNOR=schedutil
AUX_ENABLED=0
SCENE_ENABLED=0
AUX_SAMPLE_MS=200
AUX_MIN_DWELL_SEC=0
PROFILE_AUTO=0
EOF
LEDGER="$CONF.originals"
GOVJ="$TMP/mod/run/gov.saved"
# ORIG_FROM_NODE=1：本用例验的是「账本记录/恢复节点原值」的语义；
# 生产默认已改成「原始上限=硬件最高」（防 ratchet，见 main.cpp 注释）。
ARGS="--config $CONF --set POWERD_CPUBUS_ROOT=$TMP/cpufreq --set POWERD_PROC_STAT=$TMP/stat --set ORIG_FROM_NODE=1"

# 被测进程必须是本脚本的直接子进程：用 `PID=$(start ...)` 会让它变成子 shell 的子进程，
# wait 拿不到它，SIGTERM 后立刻读 sysfs 会读到还没恢复的值。
mx() { cat "$TMP/cpufreq/$1/scaling_max_freq"; }

echo "--- 1) 首次启动 ---"
"$BIN" $ARGS >> "$TMP/log1.txt" 2>&1 &
PID=$!
sleep 2
[ -f "$LEDGER" ] || { echo "    FAIL: 账本不存在（旧 bug：写完立刻被删）"; tail -5 "$TMP/log1.txt"; exit 1; }
grep -q "policy0=900000" "$LEDGER" || { echo "    FAIL: 账本应记录启动值 900000"; cat "$LEDGER"; exit 1; }
echo "    账本存在：$(tr '\n' ' ' < "$LEDGER")"
[ -f "$GOVJ" ] || { echo "    FAIL: governor 账本不存在（旧 bug：写账循环里被 unlink）"; exit 1; }
echo "    governor 账本存在：$(tr '\n' ' ' < "$GOVJ")"
[ "$(mx policy0)" = 600000 ] || { echo "    FAIL: 运行中应限频到 600000，实际 $(mx policy0)"; exit 1; }
echo "    运行中 max = $(mx policy0)"

echo "--- 2) SIGKILL（模拟断电/被系统杀） ---"
kill -9 "$PID" 2>/dev/null || true
wait "$PID" 2>/dev/null || true
[ -f "$LEDGER" ] || { echo "    FAIL: SIGKILL 后账本必须仍在"; exit 1; }
echo "    SIGKILL 后账本仍在：$(tr '\n' ' ' < "$LEDGER")"

echo "--- 3) 模拟残留：把 max 压到 700000 后重启 ---"
echo "700000" > "$TMP/cpufreq/policy0/scaling_max_freq"
echo "700000" > "$TMP/cpufreq/policy3/scaling_max_freq"
"$BIN" $ARGS >> "$TMP/log2.txt" 2>&1 &
PID=$!
sleep 2
grep -q "检测到上次未正常退出" "$TMP/log2.txt" || { echo "    FAIL: 重启未按账本还原"; tail -8 "$TMP/log2.txt"; exit 1; }
echo "    已按账本还原（日志命中）"
grep -q "policy0=900000" "$LEDGER" || { echo "    FAIL: 新账本应记录 900000（还原后的值），实际：$(tr '\n' ' ' < "$LEDGER")"; exit 1; }
echo "    新账本仍为 900000（没有越用越低）：$(tr '\n' ' ' < "$LEDGER")"
[ "$(mx policy0)" = 600000 ] || { echo "    FAIL: 重启后应重新限频到 600000，实际 $(mx policy0)"; exit 1; }

echo "--- 4) SIGTERM 优雅退出：恢复 900000，账本保留（作为原始值）---"
kill -TERM "$PID"
wait "$PID" 2>/dev/null || true
[ "$(mx policy0)" = 900000 ] || { echo "    FAIL: 退出后应恢复 900000，实际 $(mx policy0)"; exit 1; }
# v1.3.8 起账本不删：它是「进模块前的原始上限」，删掉下次只能拿当前值重新猜，
# 而当前值可能已经被自己压过 —— 那就是「越用越低」的 ratchet。
[ -f "$LEDGER" ] || { echo "    FAIL: 正常退出后账本应保留（原始值基线）"; exit 1; }
grep -q 'policy0=900000' "$LEDGER" || { echo "    FAIL: 账本应保持原始值 900000，实际 $(tr '\n' ' ' < "$LEDGER")"; exit 1; }
echo "    退出后 max = $(mx policy0)，账本保留原始值：$(tr '\n' ' ' < "$LEDGER")"

echo "crash_recovery: OK"
