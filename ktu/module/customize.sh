#!/system/bin/sh
# KTU install hook: keep the existing powerd_freqcap configuration.
SKIPUNZIP=0
ui_print "*******************************"
ui_print " 自适应动态限频 KTU 核心"
ui_print " FreqCap 自有前台与场景策略"
ui_print "*******************************"

OLD_DIR=""
for d in /data/adb/modules/ktune /data/adb/modules_update/ktune \
         /data/adb/modules/powerd_freqcap /data/adb/modules_update/powerd_freqcap; do
  if [ -d "$d" ] && [ "$d" != "$MODPATH" ]; then OLD_DIR="$d"; break; fi
done
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/powerd.conf" ]; then
  cp -f "$OLD_DIR/powerd.conf" "$MODPATH/powerd.conf"
  ui_print "- 保留已有 powerd.conf"
fi
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/games.txt" ]; then
  cp -f "$OLD_DIR/games.txt" "$MODPATH/games.txt"
  ui_print "- 保留已有 games.txt"
fi
if [ -n "$OLD_DIR" ] && [ -f "$OLD_DIR/powerd.walt-ledger" ]; then
  cp -f "$OLD_DIR/powerd.walt-ledger" "$MODPATH/powerd.walt-ledger"
  ui_print "- 保留 WALT cap 账本"
fi

set_perm_recursive "$MODPATH/bin" 0 0 0755 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
set_perm "$MODPATH/powerd.conf" 0 0 0644
[ -f "$MODPATH/games.txt" ] && set_perm "$MODPATH/games.txt" 0 0 0644
mkdir -p "$MODPATH/run"
ui_print "- 仅写 scaling_max_freq；不写 min/governor"
ui_print "- 系统/温控修改上限后 KTU 自动让步"
