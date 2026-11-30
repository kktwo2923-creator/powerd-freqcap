#!/system/bin/sh
# 模块维护小工具（原 backup-before-install.sh / rollback.sh 合并）
#
#   tools.sh backup    备份现有模块的 module.prop / powerd.conf / games.txt / run
#   tools.sh rollback  用最近一次备份还原上述文件
#
# 备份路径记在 /data/local/tmp/powerd_freqcap.backup.path
set -eu
MODID=powerd_freqcap
BASE=/data/adb/modules/$MODID
PTR=/data/local/tmp/$MODID.backup.path

case "${1:-}" in
  backup)
    B=/data/local/tmp/${MODID}.backup.$(date +%s)
    mkdir -p "$B"
    [ -d "$BASE" ] || { echo "no existing module"; exit 0; }
    cp -a "$BASE/module.prop" "$BASE/powerd.conf" "$BASE/games.txt" "$B/" 2>/dev/null || true
    [ -d "$BASE/run" ] && cp -a "$BASE/run" "$B/run"
    echo "$B" > "$PTR"
    echo "$B"
    ;;
  rollback)
    [ -f "$PTR" ] || { echo 'backup path missing' >&2; exit 1; }
    B=$(cat "$PTR")
    [ -d "$B" ] || exit 1
    mkdir -p "$BASE"
    cp -af "$B/module.prop" "$B/powerd.conf" "$B/games.txt" "$BASE/" 2>/dev/null || true
    [ -d "$B/run" ] && cp -a "$B/run" "$BASE/"
    echo rollback-ok
    ;;
  *)
    echo "用法: sh $0 backup|rollback" >&2
    exit 2
    ;;
esac
