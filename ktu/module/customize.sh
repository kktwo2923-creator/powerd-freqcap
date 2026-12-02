#!/system/bin/sh
# Ktune install hook: keep the user's config across upgrades.
SKIPUNZIP=0

ui_print "*******************************"
ui_print " Ktune 智能限频"
ui_print " by Ktwo"
ui_print "*******************************"

OLD_CFG="/data/adb/modules/ktune/etc/config.json"
if [ -f "$OLD_CFG" ]; then
    ui_print "- 保留已有配置"
    cp -f "$OLD_CFG" "$MODPATH/etc/config.json"
fi

set_perm_recursive "$MODPATH/bin" 0 0 0755 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
mkdir -p "$MODPATH/runtime"

ui_print "- 安装完成，重启后生效"
ui_print "- 用 Ktune App 调整模式与游戏列表"
