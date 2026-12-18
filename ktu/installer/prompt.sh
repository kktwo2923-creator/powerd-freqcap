# SPDX-License-Identifier: GPL-3.0-or-later
# Inserted before OLD_DIR, before touching the saved settings or installing the APK.
# No remote shell code, nested installer, polling daemon or changes to ZIPFILE.
fc_ota_choice() (
  [ -x /system/bin/getevent ] && command -v mkfifo >/dev/null 2>&1 || exit 1
  mkfifo "$fc_tmp/events" 2>/dev/null || exit 1
  /system/bin/getevent -l </dev/null >"$fc_tmp/events" 2>/dev/null &
  fc_listener=$!
  trap 'kill "$fc_listener" 2>/dev/null || :; wait "$fc_listener" 2>/dev/null || :' EXIT
  trap 'exit 1' HUP INT TERM
  # Ignore old releases, repeats, touch events and other buttons. The timeout
  # bounds the reader; stop getevent immediately even on a silent input device.
  timeout -k 1 15 awk '
    NF==4 && $1 ~ /^\/dev\/input\/event[0-9]+:$/ {
      if ($2=="EV_KEY" && $4=="DOWN") {
        if ($3=="KEY_VOLUMEUP")   {print "yes"; exit}
        if ($3=="KEY_VOLUMEDOWN") {print "no"; exit}
      }
      if ($2=="0001" && $4=="00000001") {
        if ($3=="0073") {print "yes"; exit}
        if ($3=="0072") {print "no"; exit}
      }
    }' <"$fc_tmp/events" 2>/dev/null
)

fc_ota_java() (
  fc_seconds=$1; shift
  export CLASSPATH="$MODPATH/install.dex"
  timeout -k 2 "$fc_seconds" /system/bin/app_process /system/bin top.ktwo.installer.InstallOta "$@" </dev/null 2>/dev/null
)

fc_ota_swap() (
  # Install-contract v1: swap payload only, with module.prop last. Keep this
  # package's migration code, not the newer copy of customize.sh being read.
  fc_files='app bin ABS-LICENSE NOTICE.smart.md powerd.sh service.sh uninstall.sh powerd.conf games.txt updatelog.txt module.prop'
  fc_old=$fc_tmp/original; fc_new=$fc_tmp/next
  mkdir "$fc_old" || exit 1
  [ -d "$fc_new" ] && [ ! -L "$fc_new" ] || exit 1
  for fc_f in $fc_files; do
    for fc_root in "$MODPATH" "$fc_new"; do
      [ -e "$fc_root/$fc_f" ] && [ ! -L "$fc_root/$fc_f" ] || exit 1
    done
  done
  grep -qxF 'id=powerd_freqcap' "$fc_new/module.prop" &&
    grep -qxF "versionCode=$1" "$fc_new/module.prop" &&
    grep -qxF "version=$2" "$fc_new/module.prop" || exit 1
  fc_rollback() {
    trap '' HUP INT TERM
    for fc_f in $fc_files; do
      [ -e "$fc_old/$fc_f" ] || continue
      if [ -e "$MODPATH/$fc_f" ]; then
        mv "$MODPATH/$fc_f" "$fc_new/$fc_f" || exit 71
      fi
      mv "$fc_old/$fc_f" "$MODPATH/$fc_f" || exit 71
    done
    exit 1
  }
  trap 'fc_rollback' HUP INT TERM
  for fc_f in $fc_files; do
    mv "$MODPATH/$fc_f" "$fc_old/$fc_f" || fc_rollback
    mv "$fc_new/$fc_f" "$MODPATH/$fc_f" || fc_rollback
  done
  trap - HUP INT TERM
  exit 0
)

fc_ota_install() (
  set -f
  umask 077
  fc_code=@FC_CODE@; fc_version=v@FC_VERSION@
  ui_print "- FreqCap 安装包：$fc_version ($fc_code)"
  if [ "${BOOTMODE:-false}" != true ] || [ ! -x /system/bin/app_process ] ||
     ! command -v timeout >/dev/null 2>&1 || [ ! -s "$MODPATH/install.dex" ] ||
     [ -L "$MODPATH/install.dex" ] || ! chmod 0444 "$MODPATH/install.dex"; then
    ui_print '  当前环境无法检查更新，继续安装本地包。'; exit 0
  fi
  fc_tmp=$(mktemp -d "$MODPATH/.fc-ota.XXXXXX" 2>/dev/null) || {
    ui_print '  无法创建临时目录，继续安装本地包。'; exit 0;
  }
  trap 'rm -rf "$fc_tmp"' EXIT
  ui_print '- 正在检查正式模块更新…'
  fc_info=$(fc_ota_java 9 check "$fc_code" "$fc_tmp") || fc_info=''
  if [ "$fc_info" = LATEST ]; then
    ui_print '  云端没有更高版本，继续安装本地包。'; exit 0
  fi
  set -- $fc_info
  if [ "$#" != 4 ] || [ "$1" != NEW ] || ! [ "$2" -gt "$fc_code" ] 2>/dev/null; then
    ui_print '  联网或版本校验失败，继续安装本地包。'; exit 0
  fi
  ui_print "- 发现新版本 $3 ($2)，是否更新后继续安装？"
  ui_print '  音量上键 (+) ：下载并安装新版'
  ui_print '  音量下键 (-) ：跳过更新，安装本地包'
  ui_print '  15 秒未选择将继续安装本地包。'
  fc_key=$(fc_ota_choice) || fc_key=''
  case "$fc_key" in
    yes) ui_print "- 正在下载并校验 $3 ($2)…" ;;
    no) ui_print '  已跳过更新，继续安装本地包。'; exit 0 ;;
    *) ui_print '  未收到有效按键，继续安装本地包。'; exit 0 ;;
  esac
  fc_result=$(fc_ota_java 75 stage "$fc_code" "$fc_tmp" "$2") || fc_result=''
  if [ "$fc_result" != READY ]; then
    ui_print '  下载或完整性检查失败，继续安装本地包。'; exit 0
  fi
  fc_swap_rc=0; fc_ota_swap "$2" "$3" || fc_swap_rc=$?
  case "$fc_swap_rc" in
    0) ui_print "  已选择新版 $3 ($2)，继续安装。" ;;
    1) ui_print '  未能切换新版，继续安装本地包。' ;;
    *) exit 71 ;;
  esac
  exit 0
)
fc_ota_install || abort '安装目录恢复未确认，已中止，防止混装。'
rm -f "$MODPATH/install.dex" "$MODPATH/install.sha256"
# End FreqCap install-time OTA. All paths now enter the same migration once.
