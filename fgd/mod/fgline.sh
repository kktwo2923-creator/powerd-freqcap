#!/system/bin/sh
# 给 powerd 的 activity 检测提供 App/守护写好的前台包名。
# app_fg: epoch pkg sleeping（4 秒内有效）；否则回退原始 dumpsys。
F=/data/adb/modules/powerd_freqcap/run/app_fg
if [ -s "$F" ]; then
  read ts pkg sl < "$F" 2>/dev/null
  case "$ts" in ''|*[!0-9]*) ts=0;; esac
  case "$pkg" in ''|*[!A-Za-z0-9._]*) pkg="";; esac
  now=$(date +%s)
  if [ -n "$pkg" ] && [ $((now - ts)) -le 4 ]; then
    printf 'mResumedActivity: ActivityRecord{0 u0 %s/.Fg t0}\n' "$pkg"
    exit 0
  fi
fi
/system/bin/timeout 4 /system/bin/dumpsys activity activities 2>/dev/null | /system/bin/grep -m3 -E 'mResumedActivity|mFocusedApp'
