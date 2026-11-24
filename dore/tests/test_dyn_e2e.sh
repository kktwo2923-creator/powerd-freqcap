#!/bin/sh
# P5 端到端：日用/自适配限频的动态 min/max 联动。
#
# 覆盖：AUX 高负载保持在日用封顶 -> 写 scaling_min_freq（= 上限 × 簇比例）
#       -> 退出时 min 回硬件最低、max 回启动快照。
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="$POWERD_BIN"
[ -n "$BIN" ] || BIN="$ROOT/build/powerd-core"
TMP=$(mktemp -d)
DPID=""
cleanup() { [ -n "$DPID" ] && kill "$DPID" 2>/dev/null || true; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM
fail() { echo "FAIL: $1"; exit 1; }

for p in policy0 policy7; do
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
echo "4 5 6 7" > "$TMP/cpufreq/policy7/affected_cpus"

# 高负载的 /proc/stat（每轮 busy 都在涨，AUX 会稳在日用封顶）
: > "$TMP/stat"
n=0
write_stat() {
  {
    for c in 0 1 2 3 4 5 6 7; do
      echo "cpu$c $1 0 0 $2 0 0 0 0"
    done
  } > "$TMP/stat.tmp"
  mv "$TMP/stat.tmp" "$TMP/stat"
}
write_stat 100 1000

cat > "$TMP/powerd.conf" <<CONF
POWERD_DRY_RUN=0
POWERD_CPUBUS_ROOT=$TMP/cpufreq
POWERD_PROC_STAT=$TMP/stat
LIMIT_MODE=advanced
GAME_TAKEOVER=auto
GAMES_FILE=$TMP/games.txt
CPU_PCT_BIG=100
CPU_PCT_MID2=100
CPU_PCT_MID=100
CPU_PCT_LITTLE=100
PROFILE_AUTO=0
AUX_ENABLED=1
AUX_UP=70
AUX_DOWN=40
AUX_DYNAMIC=1
AUX_MIN_DWELL_SEC=0
AUX_SAMPLE_MS=1000
AUX_TEMP_C=0
AUX_DYN_MIN=1
AUX_MIN_RATIO_LITTLE=70
AUX_MIN_RATIO_PRIME=50
AUX_RAMP_UP_MHZ=1000
AUX_RAMP_DOWN_MHZ=1000
SCENE_ENABLED=0
FAS_CONTROL_ENABLED=0
CONF
: > "$TMP/games.txt"

POWERD_FOREGROUND_PACKAGE=com.android.settings "$BIN" --config "$TMP/powerd.conf" \
  --log-level info > "$TMP/out" 2>&1 &
DPID=$!

i=0
seen_min=0
while [ "$i" -lt 12 ]; do
  i=$((i + 1))
  n=$((n + 1))
  write_stat $((100 + i * 500)) 1000
  grep -q "AUX 动态下限" "$TMP/out" 2>/dev/null && seen_min=1
  sleep 1
done

OUT="$TMP/out"
[ "$seen_min" = 1 ] || { cat "$OUT"; fail "没有写 AUX 动态下限（min 未联动）"; }

ok=0
for p in policy0 policy7; do
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  [ "$mn" -le "$mx" ] || fail "$p 的 min($mn) 不能大于 max($mx)"
  [ "$mn" -gt 600000 ] && ok=1
done
[ "$ok" = 1 ] || { cat "$OUT"; fail "没有 policy 被写入高于硬件最低的 min"; }

kill -TERM "$DPID" 2>/dev/null || true
wait "$DPID" 2>/dev/null || true
DPID=""
for p in policy0 policy7; do
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  [ "$mn" = 600000 ] || fail "退出后 $p min 应回 600000，实际 $mn"
  [ "$mx" = 2000000 ] || fail "退出后 $p max 应回 2000000，实际 $mx"
done

echo "aux_min_e2e: OK"
