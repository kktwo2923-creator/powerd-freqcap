#!/system/bin/sh
# Restore the backup made by backup-before-install.sh.
set -eu
P=/data/local/tmp/powerd_freqcap.backup.path; [ -f "$P" ] || { echo 'backup path missing' >&2; exit 1; }; B=$(cat "$P"); BASE=/data/adb/modules/powerd_freqcap; [ -d "$B" ] || exit 1; cp -af "$B/module.prop" "$B/powerd.conf" "$B/games.txt" "$BASE/" 2>/dev/null || true; [ -d "$B/run" ] && cp -a "$B/run" "$BASE/"; echo rollback-ok
