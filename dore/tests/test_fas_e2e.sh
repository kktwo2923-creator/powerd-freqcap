#!/bin/sh
# FAS 帧时间闭环端到端验证（假 cpufreq + 假 fas-rs + 假"游戏进程"）。
#
# 覆盖链路：前台识别 → 游戏态(kGameFas) → 帧率观测 → 控制律 → planner → sysfs
#           → 关键簇 min=max（Scene 的动态 min/max 写入）→ 退出时 min/max 还原。
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="$POWERD_BIN"
[ -n "$BIN" ] || BIN="$ROOT/build/powerd-core"
TMP=$(mktemp -d)
PIDS=""
cleanup() {
  for p in $PIDS; do kill "$p" 2>/dev/null || true; done
  rm -rf "$TMP"
}
trap cleanup EXIT INT TERM
fail() { echo "FAIL: $1"; exit 1; }

# ---- 假 cpufreq：policy0(0-3) / policy3(4-7)，6 档 ----
for p in policy0 policy3; do
  mkdir -p "$TMP/cpufreq/$p"
  echo "2000000 1800000 1600000 1400000 1200000 600000" > "$TMP/cpufreq/$p/scaling_available_frequencies"
  echo 2000000 > "$TMP/cpufreq/$p/cpuinfo_max_freq"
  echo 600000  > "$TMP/cpufreq/$p/cpuinfo_min_freq"
  echo 2000000 > "$TMP/cpufreq/$p/scaling_max_freq"
  echo 600000  > "$TMP/cpufreq/$p/scaling_min_freq"
  echo 1400000 > "$TMP/cpufreq/$p/scaling_cur_freq"
  echo schedutil > "$TMP/cpufreq/$p/scaling_governor"
done
echo "0 1 2 3" > "$TMP/cpufreq/policy0/affected_cpus"
echo "4 5 6 7" > "$TMP/cpufreq/policy3/affected_cpus"

# ---- 假 /proc/stat（静态；闭环不依赖簇负载）----
: > "$TMP/stat"
for c in 0 1 2 3 4 5 6 7; do
  echo "cpu$c 100 0 100 800 0 0 0 0" >> "$TMP/stat"
done

# ---- 假 fas-rs：持续刷新 fps / last_frame_ms（120fps，目标是 60 → 必须降档）----
mkdir -p "$TMP/run"
cat > "$TMP/fas-rs" <<'FAKE'
#!/bin/sh
# dore 的 now_ms 是 steady_clock(CLOCK_MONOTONIC)：时间戳必须同源（不能给墙钟）。
# 容器里 /proc/uptime 可能不可读，那就用 python 的 monotonic。
# 写文件必须 tmp+mv：dore 随时在读，直接 > 截断会让它读到空内容判成 stale。
RUN=$(dirname "$2")
now_ms() {
  if [ -r /proc/uptime ]; then
    awk '{printf "%d", $1*1000}' /proc/uptime
  else
    python3 -c 'import time; print(int(time.monotonic()*1000))'
  fi
}
while :; do
  now_ms > "$RUN/last_frame_ms.tmp" && mv "$RUN/last_frame_ms.tmp" "$RUN/last_frame_ms"
  echo 120 > "$RUN/fps.tmp" && mv "$RUN/fps.tmp" "$RUN/fps"
  sleep 0.2
done
FAKE
chmod +x "$TMP/fas-rs"

# ---- 假"游戏"进程：cmdline = com.test.game ----
# 不能用 `cp /bin/sleep`：在 Alpine(busybox) / Android(toybox) 上 sleep 是多合一
# 二进制的符号链接，改名后 argv[0] 认不出 applet，进程立刻退出
# （日志里就是 "com.test.game: applet not found"）→ find_app_pid 找不到 →
# hottest_cpu=-1 → 关键簇 min=max 永远不锁，测试假红。
mkdir -p "$TMP/bin"
GAME_BIN="$TMP/bin/com.test.game"
cat > "$TMP/game.c" <<'CEOF'
#include <unistd.h>
int main(void) { for (;;) pause(); return 0; }
CEOF
if command -v cc >/dev/null 2>&1 && cc -O0 -o "$GAME_BIN" "$TMP/game.c" 2>/dev/null; then
  :
elif [ -x /usr/bin/sleep ] && [ ! -L /usr/bin/sleep ]; then
  cp /usr/bin/sleep "$GAME_BIN"      # GNU coreutils：独立 ELF，改名可执行
else
  echo "SKIP: 没有可改名的独立 sleep 二进制，也无法编译假进程（busybox/toybox 环境）"
  exit 0
fi
"$GAME_BIN" 120 &
PIDS="$PIDS $!"
echo com.test.game > "$TMP/games.txt"

cat > "$TMP/powerd.conf" <<CONF
POWERD_DRY_RUN=0
POWERD_CPUBUS_ROOT=$TMP/cpufreq
POWERD_PROC_STAT=$TMP/stat
LIMIT_MODE=advanced
GAME_TAKEOVER=fas
GAMES_FILE=$TMP/games.txt
FAS_DRY_RUN=0
FAS_BIN=$TMP/fas-rs
FAS_RUN_DIR=$TMP/run
# 日用封顶设 100%：FAS 的目标受 CPU_PCT_* 硬约束（见 test_fas_law 第 17 组），
# 这里要测的是闭环本身，不能让默认的 44~60% 把档位钉住。
CPU_PCT_BIG=100
CPU_PCT_MID2=100
CPU_PCT_MID=100
CPU_PCT_LITTLE=100
PROFILE_AUTO=0
FAS_CONTROL_ENABLED=1
FAS_TARGET_FPS=60
FAS_MARGIN_BASE=1
FAS_SAMPLE_MS=1000
AUX_SAMPLE_MS=1000
AUX_ENABLED=0
SCENE_ENABLED=0
FAS_LOCK_MIN_MAX=1
CONF

POWERD_FOREGROUND_PACKAGE=com.test.game "$BIN" --config "$TMP/powerd.conf" --log-level info \
  > "$TMP/stdout" 2>&1 &
DPID=$!
PIDS="$PIDS $DPID"

OUT="$TMP/stdout"
seen_journal=0
i=0
while [ "$i" -lt 14 ]; do
  [ -f "$TMP/run/fas_min.saved" ] && seen_journal=1
  i=$((i + 1))
  sleep 1
done

[ -s "$OUT" ] || fail "没有日志输出"
grep -q "min=max 锁定" "$OUT" || { cat "$OUT"; fail "未进入关键簇 min=max 锁定"; }
grep -q "FAS policy.*control=" "$OUT" || { cat "$OUT"; fail "没有 FAS 闭环日志（控制律未运行）"; }
[ "$seen_journal" = 1 ] || fail "应写 min 锁定账本 fas_min.saved（崩溃恢复用）"

hit=0
for p in policy0 policy3; do
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  if [ "$mx" = "$mn" ] && [ "$mx" -lt 2000000 ]; then hit=1; fi
done
[ "$hit" = 1 ] || { cat "$OUT"; fail "没有簇满足 min=max 且 max<2000000"; }

grep -q "FAS policy[03] 0 -> 1" "$OUT" || { cat "$OUT"; fail "帧率富余没有降档"; }

# ---- 退出：min 回硬件最低，max 回启动快照 ----
kill -TERM "$DPID" 2>/dev/null || true
wait "$DPID" 2>/dev/null || true
for p in policy0 policy3; do
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  [ "$mn" = 600000 ] || { tail -20 "$OUT"; fail "退出后 $p min 应回 600000，实际 $mn"; }
  [ "$mx" = 2000000 ] || fail "退出后 $p max 应回启动快照 2000000，实际 $mx"
done

echo "fas_e2e: OK"
