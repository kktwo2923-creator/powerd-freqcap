# Compatible with older OTA images: feature-test the actual installed payload.
# Do not overwrite a user's old CPU/GPU configuration on upgrade. Generate a
# fully adapted restore point before legacy migration and retain manual edits.
if [ -f "$MODPATH/app/api.sh" ] && grep -q '^ktu_write_profile()' "$MODPATH/app/api.sh"; then
  if _ktu_chosen=$(sh "$MODPATH/app/api.sh" soc_apply balanced); then
    ui_print "  KTU 全局均衡 + 独立应用档：$_ktu_chosen"
    rm -f "$MODPATH/powerd.conf.prev"
  else
    ui_print '  机型适配未完成，保留原始默认值'
  fi
fi
