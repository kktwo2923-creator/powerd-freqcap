#!/bin/sh
# 频率接管（LIMIT_MODE=scene）端到端：
#   1) TAKEOVER_WRITE_MIN=1 时每簇 min 与 max 都被接管（min 抬到窗口底板、max 压到日用封顶）
#   2) 退出后两个节点都还原成进入前的值（账本 run/takeover_min.saved）
#   3) powersave 调速器下 min 一个字都不写（改 min 等于钉死频率）
set -e
ROOT=$(cd "$(dirname "$0")/.." && pwd)
BIN="$POWERD_BIN"
[ -n "$BIN" ] || BIN="$ROOT/build/powerd-core"
TMP=$(mktemp -d)
DPID=""
cleanup() { [ -n "$DPID" ] && kill "$DPID" 2>/dev/null || true; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM
fail() { echo "FAIL: $1"; exit 1; }

mk_policy() {   # $1=policy $2=cpuinfo_max $3=freq table $4=governor
  mkdir -p "$TMP/cpufreq/$1"
  echo "$3" > "$TMP/cpufreq/$1/scaling_available_frequencies"
  echo "$2" > "$TMP/cpufreq/$1/cpuinfo_max_freq"
  echo 300000 > "$TMP/cpufreq/$1/cpuinfo_min_freq"
  echo "$2" > "$TMP/cpufreq/$1/scaling_max_freq"
  echo 300000 > "$TMP/cpufreq/$1/scaling_min_freq"
  echo "$2" > "$TMP/cpufreq/$1/scaling_cur_freq"
  gov=$4
  [ -n "$gov" ] || gov=schedutil
  echo "$gov" > "$TMP/cpufreq/$1/scaling_governor"
}
mk_policy policy0 2000000 "2000000 1800000 1500000 1200000 900000 600000 300000"
mk_policy policy3 3000000 "3000000 2800000 2400000 1800000 1200000 600000 300000"
echo "0 1 2 3" > "$TMP/cpufreq/policy0/affected_cpus"
echo "4 5 6 7" > "$TMP/cpufreq/policy3/affected_cpus"

: > "$TMP/stat"
for c in 0 1 2 3 4 5 6 7; do echo "cpu$c 100 0 0 1000 0 0 0 0"; done > "$TMP/stat"

cat > "$TMP/powerd.conf" <<CONF
POWERD_DRY_RUN=0
POWERD_CPUBUS_ROOT=$TMP/cpufreq
POWERD_PROC_STAT=$TMP/stat
LIMIT_MODE=scene
GAME_TAKEOVER=auto
GAMES_FILE=$TMP/games.txt
CPU_PCT_BIG=60
CPU_PCT_MID2=60
CPU_PCT_MID=60
CPU_PCT_LITTLE=60
PROFILE_AUTO=0
AUX_ENABLED=0
SCENE_ENABLED=0
FAS_CONTROL_ENABLED=0
TAKEOVER_MIN_PCT=40
TAKEOVER_WRITE_MIN=1
TAKEOVER_MIN_DWELL_SEC=0
TAKEOVER_MIN_STEP_PCT=1
INTERVAL=1
CONF
: > "$TMP/games.txt"

# ── 1) 正常接管 ─────────────────────────────────────────────
POWERD_FOREGROUND_PACKAGE=com.android.settings "$BIN" --config "$TMP/powerd.conf" \
  --log-level info > "$TMP/out" 2>&1 &
DPID=$!
sleep 3
grep -q "频率接管已开启" "$TMP/out" || { cat "$TMP/out"; fail "启动日志没有「频率接管已开启」"; }
grep -q "频率接管 policy" "$TMP/out" || { cat "$TMP/out"; fail "没有写入接管窗口（窗口日志缺失）"; }

for p in policy0 policy3; do
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  [ "$mn" -gt 300000 ] || fail "$p 的 min 没有被接管（$mn）"
  [ "$mn" -le "$mx" ] || fail "$p min($mn) > max($mx)"
done
p0min=$(cat "$TMP/cpufreq/policy0/scaling_min_freq")
p0max=$(cat "$TMP/cpufreq/policy0/scaling_max_freq")
p3min=$(cat "$TMP/cpufreq/policy3/scaling_min_freq")
p3max=$(cat "$TMP/cpufreq/policy3/scaling_max_freq")
# TAKEOVER_MIN_PCT=40 + TAKEOVER_WRITE_MIN=1 → min = hw*40%；CPU_PCT_*=60 → max = hw*60% 向下吸附
[ "$p0min" = 800000 ]  || fail "policy0 min 应为 800000（40%），实际 $p0min"
[ "$p0max" = 1200000 ] || fail "policy0 max 应为 1200000（60%），实际 $p0max"
[ "$p3min" = 1200000 ] || fail "policy3 min 应为 1200000（40%），实际 $p3min"
[ "$p3max" = 1800000 ] || fail "policy3 max 应为 1800000（60%），实际 $p3max"

kill -TERM "$DPID" 2>/dev/null || true
wait "$DPID" 2>/dev/null || true
DPID=""
for p in policy0 policy3; do
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  [ "$mn" = 300000 ] || fail "退出后 $p min 应回 300000，实际 $mn"
done
[ "$(cat "$TMP/cpufreq/policy0/scaling_max_freq")" = 2000000 ] || fail "退出后 policy0 max 未还原"
[ "$(cat "$TMP/cpufreq/policy3/scaling_max_freq")" = 3000000 ] || fail "退出后 policy3 max 未还原"

# ── 2) powersave：min 一个字都不写 ──────────────────────────
for p in policy0 policy3; do
  echo 300000 > "$TMP/cpufreq/$p/scaling_min_freq"
  echo powersave > "$TMP/cpufreq/$p/scaling_governor"
done
POWERD_FOREGROUND_PACKAGE=com.android.settings "$BIN" --config "$TMP/powerd.conf" \
  --log-level info > "$TMP/out2" 2>&1 &
DPID=$!
sleep 3
for p in policy0 policy3; do
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  [ "$mn" = 300000 ] || { kill -TERM "$DPID" 2>/dev/null || true; fail "powersave 下 $p min 被改成 $mn"; }
done
grep -q "max-only(gov)" "$TMP/out2" || { cat "$TMP/out2"; fail "powersave 下应只写 max（日志没有 max-only(gov)）"; }
kill -TERM "$DPID" 2>/dev/null || true
wait "$DPID" 2>/dev/null || true
DPID=""

# ── 3) 默认行为：只写 max，min 一个字都不动 ─────────────────
for p in policy0 policy3; do
  echo 300000 > "$TMP/cpufreq/$p/scaling_min_freq"
  echo "$p" > /dev/null
  echo schedutil > "$TMP/cpufreq/$p/scaling_governor"
done
sed -i 's/^TAKEOVER_WRITE_MIN=.*/TAKEOVER_WRITE_MIN=0/' "$TMP/powerd.conf" 2>/dev/null ||   printf 'TAKEOVER_WRITE_MIN=0\n' >> "$TMP/powerd.conf"
POWERD_FOREGROUND_PACKAGE=com.android.settings "$BIN" --config "$TMP/powerd.conf" \
  --log-level info > "$TMP/out3" 2>&1 &
DPID=$!
sleep 3
for p in policy0 policy3; do
  mn=$(cat "$TMP/cpufreq/$p/scaling_min_freq")
  mx=$(cat "$TMP/cpufreq/$p/scaling_max_freq")
  [ "$mn" = 300000 ] || { cat "$TMP/out3"; fail "TAKEOVER_WRITE_MIN=0 时 $p 的 min 被改成 $mn"; }
  [ "$mx" -lt 3000000 ] || [ "$mx" -lt 2000000 ] || fail "max-only 模式下 $p 上限没压（$mx）"
done
grep -q "只接管每簇上限，min 交回系统" "$TMP/out3" || { cat "$TMP/out3"; fail "启动日志没有声明 max-only 语义"; }
kill -TERM "$DPID" 2>/dev/null || true
wait "$DPID" 2>/dev/null || true
DPID=""

echo "takeover_e2e: OK"
