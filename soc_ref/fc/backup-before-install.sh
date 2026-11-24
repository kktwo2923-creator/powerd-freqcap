#!/system/bin/sh
# Run on-device before installing; never invoked by build/tests.
set -eu
MODID=powerd_freqcap; BASE=/data/adb/modules/$MODID; B=/data/local/tmp/${MODID}.backup.$(date +%s)
mkdir -p "$B"; [ -d "$BASE" ] || { echo "no existing module"; exit 0; }; cp -a "$BASE/module.prop" "$BASE/powerd.conf" "$BASE/games.txt" "$B/" 2>/dev/null || true; [ -d "$BASE/run" ] && cp -a "$BASE/run" "$B/run"; echo "$B" > /data/local/tmp/${MODID}.backup.path; echo "$B"
