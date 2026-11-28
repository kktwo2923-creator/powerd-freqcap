#!/bin/sh
# 运行中 TAKEOVER_WRITE_MIN=1 -> 0 必须立即还原 min 并清账本。
set -eu
BIN=${POWERD_BIN:-$(pwd)/build/powerd-core}
TMP=$(mktemp -d)
PID=""
cleanup() { [ -z "$PID" ] || kill "$PID" 2>/dev/null || true; rm -rf "$TMP"; }
trap cleanup EXIT INT TERM
fail() { echo "FAIL: $1"; exit 1; }

mk_policy() {
  p=$1; max=$2; cpus=$3
  mkdir -p "$TMP/cpufreq/$p"
  echo "$max 1800000 1500000 1200000 900000 600000 300000" > "$TMP/cpufreq/$p/scaling_available_frequencies"
  echo "$max" > "$TMP/cpufreq/$p/cpuinfo_max_freq"
  echo 300000 > "$TMP/cpufreq/$p/cpuinfo_min_freq"
  echo "$max" > "$TMP/cpufreq/$p/scaling_max_freq"
  echo "$max" > "$TMP/cpufreq/$p/scaling_cur_freq"
  echo 300000 > "$TMP/cpufreq/$p/scaling_min_freq"
  echo schedutil > "$TMP/cpufreq/$p/scaling_governor"
  echo "$cpus" > "$TMP/cpufreq/$p/affected_cpus"
}
mk_policy policy0 2000000 "0 1 2 3"
mk_policy policy3 3000000 "4 5 6 7"
: > "$TMP/stat"
for c in 0 1 2 3 4 5 6 7; do echo "cpu$c 100 0 0 1000 0 0 0 0"; done > "$TMP/stat"
: > "$TMP/games.txt"
cat > "$TMP/powerd.conf" <<CONF
POWERD_DRY_RUN=0
POWERD_CPUBUS_ROOT=$TMP/cpufreq
POWERD_PROC_STAT=$TMP/stat
LIMIT_MODE=scene
GAME_TAKEOVER=system
GAMES_FILE=$TMP/games.txt
CPU_PCT_BIG=60
CPU_PCT_MID2=60
CPU_PCT_MID=60
CPU_PCT_LITTLE=60
PROFILE_AUTO=0
PROFILE_GOV_PARAMS=0
AUX_ENABLED=0
SCENE_ENABLED=0
FAS_CONTROL_ENABLED=0
TAKEOVER_MIN_PCT=40
TAKEOVER_WRITE_MIN=1
TAKEOVER_MIN_DWELL_SEC=0
TAKEOVER_MIN_STEP_PCT=1
CONF
POWERD_FOREGROUND_PACKAGE=com.android.settings "$BIN" --config "$TMP/powerd.conf" --log-level info > "$TMP/out" 2>&1 &
PID=$!
sleep 3
before=$(cat "$TMP/cpufreq/policy0/scaling_min_freq")
[ "$before" = 800000 ] || fail "启动后 policy0 min 应为 800000，实际 $before"
sed -i 's/^TAKEOVER_WRITE_MIN=.*/TAKEOVER_WRITE_MIN=0/' "$TMP/powerd.conf"
kill -HUP "$PID"
sleep 3
after=$(cat "$TMP/cpufreq/policy0/scaling_min_freq")
[ "$after" = 300000 ] || fail "切 max-only 后 policy0 min 应还原 300000，实际 $after"
[ ! -f "$TMP/run/takeover_min.saved" ] || fail "切 max-only 后账本应删除"
grep -q "频率接管已切为 max-only" "$TMP/out" || fail "缺少切换日志"
echo "takeover_reload_e2e: OK"
