#!/system/bin/sh
# Disposable Linux initramfs ONLY. Run as /system/bin/sh /qa.sh (not sourced).
[ -f /FC_INSTALL_GUEST ] || exit 91
PATH=/system/bin:/bin; export PATH
T=/data/adb/modules_update/powerd_freqcap
O=/data/adb/modules/powerd_freqcap
A=/system/bin/app_process
G=/system/bin/getevent
fail() { printf 'FC_FAIL %s: %s\n' "${FC_CASE:-setup}" "$*" >&2; exit 1; }
log_fc() { printf '%s\n' "$*" >> "$FC_LOG"; }
make_tools() {
  cat > "$A" <<'APP' || return 1
#!/system/bin/sh
[ -f /FC_INSTALL_GUEST ] || exit 91
note() { printf '%s\n' "$*" >> "$FC_LOG"; }
bad() { note "BAD app_process $*"; exit 62; }
note "CALL $*"
[ "$1" = /system/bin ] && [ "$2" = top.ktwo.installer.InstallOta ] || bad class
[ -s "${CLASSPATH:-}" ] || bad classpath
[ "$4" = 1501 ] || bad version
[ -d "$5" ] || bad scratch
s=$(realpath "$5") || bad scratch
case "$s" in /tmp/*|/data/*) ;; *) bad directory ;; esac
case "$3" in
  check)
    [ "$#" = 5 ] || bad argc
    [ ! -f "$FC_DIR/checked" ] || bad recursion
    : > "$FC_DIR/checked"; note CHECK
    case "$FC_CASE" in
      latest) echo LATEST ;;
      offline) exit 23 ;;
      *) echo 'NEW 1502 v1.5.2 9232313' ;;
    esac ;;
  stage)
    [ "$#" = 6 ] && [ "$6" = 1502 ] || bad stage_args
    [ -f "$FC_DIR/checked" ] && [ ! -f "$FC_DIR/staged" ] || bad stage_order
    : > "$FC_DIR/staged"; note STAGE
    [ ! -e "$s/next" ] && [ ! -L "$s/next" ] || bad dirty_next
    mkdir "$s/next" || bad mkdir
    if [ "$FC_CASE" = broken ]; then
      cp /upgrade/module.prop /upgrade/service.sh "$s/next/" || bad partial
      note PARTIAL; exit 27
    fi
    cp -a /upgrade/. "$s/next/" || bad copy
    note READY; echo READY ;;
  *) bad operation ;;
esac
APP
  cat > "$G" <<'KEY' || return 1
#!/system/bin/sh
[ -f /FC_INSTALL_GUEST ] || exit 91
note() { printf '%s\n' "$*" >> "$FC_LOG"; }
[ "$#" = 1 ] && [ "$1" = -l ] || { note "BAD getevent $*"; exit 63; }
[ ! -f "$FC_DIR/listened" ] || { note 'BAD repeated listener'; exit 64; }
: > "$FC_DIR/listened"; note LISTEN
key() { printf '/dev/input/event3: EV_KEY       KEY_%-16s %s\n' "$1" "$2"; }
case "$FC_CASE" in
  silent) note SILENT; exec /system/bin/sleep 90 ;;
  eof) exit 0 ;;
  down) wrong=VOLUMEUP; right=VOLUMEDOWN ;;
  *) wrong=VOLUMEDOWN; right=VOLUMEUP ;;
esac
key "$wrong" UP; key "$wrong" REPEAT; key POWER DOWN
# Separate batches: a parser that accepts release/repeat must not pass by chance.
usleep 150000
note "PRESS $right"
if [ "$FC_CASE" = raw ]; then
  printf '/dev/input/event2: 0001 0072 00000000\n/dev/input/event2: 0001 0072 00000002\n/dev/input/event2: 0001 0073 00000001\n'
else key "$right" DOWN; fi
KEY
  chmod 755 "$A" "$G"
}
ui_print() { log_fc "UI $*"; }
abort() { log_fc "ABORT $*"; exit 70; }
# Fail the very last commit step after the service and app have moved.
# A fallback that leaves the new service with the old metadata must fail.
mv() {
  if [ "$FC_CASE" = rollback ] && [ "${2:-}" = "$T/module.prop" ]; then
    case "$1" in
      "$T"/.fc-ota.*/next/module.prop)
        cmp -s "$T/service.sh" /upgrade/service.sh || fail too_early
        log_fc SWAP_FAILED; return 1 ;;
    esac
  fi
  command mv "$@"
}
set_perm_recursive() { log_fc "TREE $*"; }
set_perm() { log_fc "PERM $*"; }
dumpsys() {
  log_fc "DUMP $*"
  [ "$*" = 'package com.ktwo.freqcap' ] || { log_fc 'BAD dumpsys'; return 1; }
  printf '    versionCode=%s minSdk=26 targetSdk=35\n' "$FC_HAVE"
}
pm() {
  log_fc "PM $*"
  [ "$*" = "install -r -d $T/app/freqcap.apk" ] && [ -s "$T/app/freqcap.apk" ] || { log_fc 'BAD pm'; return 1; }
  cmp -s "$T/service.sh" "$FC_REF/service.sh" && cmp -s "$T/module.prop" "$FC_REF/module.prop" || log_fc 'BAD premature pm'
  printf 'Success\n'
}
match_fc() { cmp -s "$1" "$2" || fail "mismatch $1 $2"; }
prop_fc() {
  grep -qxF 'id=powerd_freqcap' "$1/module.prop" && grep -qxF "versionCode=$2" "$1/module.prop" && grep -qxF "version=$3" "$1/module.prop" || fail "module.prop $1"
  grep -qxF 'name=动态智能限频' "$1/module.prop" || fail "module name $1"
  [ "$(tr -d '\r\n ' < "$1/app/version")" = 1501 ] && [ "$(tr -d '\r\n ' < "$1/app/version_name")" = 1.5.1 ] || fail "APK 1501 $1"
  fc_apk=$(sha256sum "$1/app/freqcap.apk") || fail sha256sum
  [ "${fc_apk%% *}" = "$(cat /expected-app.sha)" ] || fail "unexpected APK 1501 $1"
}
# Common Magisk/KernelSU modern boot-mode sequence, not the full managers.
install_fc() (
  BOOTMODE=true; NVBASE=/data/adb; MODID=powerd_freqcap
  MODDIRNAME=modules_update; MODULEROOT=$NVBASE/$MODDIRNAME; MODPATH=$MODULEROOT/$MODID
  ARCH=arm64; IS64BIT=true; API=35; OUTFD=1; TMPDIR=$FC_DIR/tmp
  export TMPDIR
  case "$FC_CASE" in up|offline|broken) KSU=true; KSU_VER_CODE=12000 ;; *) MAGISK_VER_CODE=28000 ;; esac
  mkdir -p "$TMPDIR" "$MODPATH" || fail mkdir
  cd "$TMPDIR" || fail cd
  cp /package/module.prop . && cp /package/customize.sh "$MODPATH/" || fail preextract
  grep -q '^SKIPUNZIP=1$' "$MODPATH/customize.sh" && fail SKIPUNZIP
  cp -a /package/. "$MODPATH/" || fail extract
  log_fc EXTRACT
  set_perm_recursive "$MODPATH" 0 0 0755 0644
  log_fc SOURCE
  . "$MODPATH/customize.sh"
  fc_rc=$?
  log_fc "RETURN $fc_rc"
  [ "$fc_rc" = 0 ] && [ "$MODPATH" = "$T" ] && [ "$MODID" = powerd_freqcap ] || fail hook_return
  [ ! -f "$O/update" ] || fail premature_update
  mkdir -p "$O" && touch "$O/update" && rm -f "$O/remove" "$O/disable" && cp -af "$MODPATH/module.prop" "$O/module.prop" || fail publish
  log_fc PUBLISH
  rm -f "$MODPATH/customize.sh" || fail cleanup
  log_fc CLEAN
)
seed_fc() {
  mkdir -p "$O/run" || fail seed
  printf 'enabled=1\n# saved by user 1416\n' > "$O/powerd.conf"
  printf '# custom\r\norg.example.fc.one\r\norg.example.fc.one\norg.example.fc.two' > "$O/games.txt"
  printf 'org.example.fc.one\tperformance\t1\n' > "$O/app_policies.tsv"
  printf 'sample=57\nlearned=1\n' > "$O/run/smart-model"
  printf 'id=powerd_freqcap\nversionCode=1416\nversion=v1.4.10\n' > "$O/module.prop"
  cp -a "$O" "$FC_DIR/old" || fail snapshot
}
verify_fc() {
  match_fc "$FC_REF/module.prop" "$T/module.prop"
  match_fc "$FC_REF/module.prop" "$O/module.prop"
  [ -f "$O/update" ] && [ ! -e "$T/customize.sh" ] || fail manager_cleanup
  [ ! -e "$T/install.dex" ] && [ ! -e "$T/install.sha256" ] && [ -z "$(find "$T" -name '.fc-ota.*')" ] || fail scratch_cleanup
  [ "$FC_CASE" != rollback ] || grep -qxF SWAP_FAILED "$FC_LOG" || fail missing_fault
  grep -qF "$(sed -n 's/^version=//p' "$FC_REF/module.prop")（ARM64）" "$FC_LOG" || fail final_display
  for f in ABS-LICENSE NOTICE.smart.md service.sh bin/powerd bin/apkicon bin/applabel.dex app/freqcap.apk app/version app/version_name app/api.sh powerd.sh uninstall.sh updatelog.txt; do match_fc "$FC_REF/$f" "$T/$f"; done
  tr -d '\r' < "$FC_REF/games.txt" > "$FC_DIR/games" || fail games
  if [ -d "$FC_DIR/old" ]; then
    for f in app_policies.tsv run/smart-model; do
      match_fc "$FC_DIR/old/$f" "$T/$f"; match_fc "$FC_DIR/old/$f" "$O/$f"
    done
    match_fc "$FC_DIR/old/powerd.conf" "$O/powerd.conf"
    match_fc "$FC_DIR/old/powerd.conf" "$T/powerd.conf.prev"
    grep -qxF 'enabled=1' "$T/powerd.conf" && grep -qxF '# saved by user 1416' "$T/powerd.conf" || fail old_config
    match_fc "$FC_DIR/old/games.txt" "$O/games.txt"
    grep -qxF 'KTU_PROFILE=_generic:balanced' "$T/powerd.conf.bak" || fail stock_backup
    grep -qxF 'CPU_PCT_BIG=75' "$T/powerd.conf.bak" || fail balanced_backup
    printf 'org.example.fc.one\norg.example.fc.two\n' >> "$FC_DIR/games"
  else
    grep -qxF 'GPU_CAP_ENABLED=0' "$T/powerd.conf" || fail gpu_switch
    grep -qxF 'LIMIT_MODE=advanced' "$T/powerd.conf" || fail mode
  fi
  grep -qxF 'KTU_PROFILE=_generic:balanced' "$T/powerd.conf" || fail soc
  grep -qxF 'APP_CAP_MEDIA=57,62,66,76,47' "$T/powerd.conf" || fail media
  grep -qxF 'CPU_PCT_BIG=75' "$T/powerd.conf" || fail big
  grep -qxF 'SCENE_MEDIA_PCT=100' "$T/powerd.conf" || fail scale
  match_fc "$FC_DIR/games" "$T/games.txt"
  grep -q '^UI ' "$FC_LOG" || fail no_ui
  # Allow a two-line legend. A second identical prompt, or a listener
  # before the first instruction, is not a usable single-choice UI.
  awk '
    /^CHECK$/ {checked=1}
    /^UI / && /音量|[Vv][Oo][Ll]|按.*[+＋↑]/ {
      if (!checked || ++shown[$0]>1) bad=1
      hint=1
    }
    /^LISTEN$/ && !hint {bad=1}
    END {exit bad+0}
  ' "$FC_LOG" || fail key_prompt
  grep -qF "PERM $T/service.sh 0 0 0755" "$FC_LOG" || fail service_perm
  grep -qF "PERM $T/bin/powerd 0 0 0755" "$FC_LOG" || fail powerd_perm
  grep -qF "PERM $T/app/freqcap.apk 0 0 0644" "$FC_LOG" || fail apk_perm
  # Strict ordered trace: extra check, prompt listener, stage, install or abort fails.
  awk '/^(EXTRACT|SOURCE|CHECK|LISTEN|SILENT|PRESS|STAGE|READY|PARTIAL|DUMP|PM|RETURN|PUBLISH|CLEAN|BAD|ABORT|CALL)( |$)/{printf "%s ",$1;next} /^TREE / && !seen++{printf "TREE "}' "$FC_LOG" > "$FC_DIR/actual" || fail trace
  fc_pm='DUMP PM'; [ "$FC_HAVE" -lt 1501 ] || fc_pm=DUMP
  fc_check='CALL CHECK '
  # Missing getevent can also be detected before an otherwise useless check.
  if [ "$FC_CASE" = missing ] && ! grep -q '^CALL ' "$FC_LOG"; then fc_check=''; fi
  fc_want="EXTRACT TREE SOURCE ${fc_check}${FC_FLOW}${fc_pm} RETURN PUBLISH CLEAN "
  [ "$(cat "$FC_DIR/actual")" = "$fc_want" ] || fail "expected trace: $fc_want"
}
case_fc() (
  FC_REF=/package; FC_HAVE=133; FC_FLOW=''
  case "$FC_CASE" in
    latest) FC_HAVE=1501 ;;
    offline) FC_HAVE=1502 ;;
    up|raw) FC_REF=/upgrade; FC_FLOW='LISTEN PRESS CALL STAGE READY ' ;;
    rollback) FC_FLOW='LISTEN PRESS CALL STAGE READY ' ;;
    down) FC_HAVE=1500; FC_FLOW='LISTEN PRESS ' ;;
    broken) FC_FLOW='LISTEN PRESS CALL STAGE PARTIAL ' ;;
    silent) FC_FLOW='LISTEN SILENT ' ;;
    eof) FC_FLOW='LISTEN ' ;;
    missing) mv "$G" "$FC_DIR/getevent" || fail hide ;;
    *) fail unknown ;;
  esac
  rm -rf "$T" "$O" || fail reset
  [ "$FC_CASE" = latest ] || seed_fc
  fc_start=$(date +%s)
  install_fc || fail manager
  fc_elapsed=$(( $(date +%s) - fc_start ))
  if [ "$FC_CASE" = silent ]; then
    [ "$fc_elapsed" -lt 60 ] || fail "unbounded key wait ${fc_elapsed}s"
  fi
  verify_fc
  printf 'FC_PASS %s ref=%s previousApp=%s elapsed=%ss\n' "$FC_CASE" "$FC_REF" "$FC_HAVE" "$fc_elapsed"
)
[ -x /system/bin/timeout ] || fail timeout_applet
for fc_file in "$A" "$G"; do
  [ ! -e "$fc_file" ] && [ ! -L "$fc_file" ] || fail "unexpected executable: $fc_file"
done
prop_fc /package 1501 v1.5.1
prop_fc /upgrade 1502 v1.5.2
[ -s /package/customize.sh ] && [ -s /upgrade/customize.sh ] && [ -s /package/service.sh ] && [ -s /upgrade/service.sh ] || fail fixtures
cmp -s /package/service.sh /upgrade/service.sh && fail missing_upgrade_marker
make_tools || fail make_tools
trap 'rm -f /system/bin/app_process /system/bin/getevent' EXIT
fc_failed=0
for FC_CASE in latest offline down up raw broken rollback eof silent missing; do
  FC_DIR=$(mktemp -d /tmp/fc.XXXXXX) || fail mktemp
  FC_LOG=$FC_DIR/trace; export FC_CASE FC_DIR FC_LOG
  : > "$FC_LOG" || fail trace
  if ! case_fc; then
    fc_failed=$((fc_failed+1))
    printf 'FC_TRACE %s\n' "$FC_CASE"; tail -60 "$FC_LOG"
  fi
done
[ "$fc_failed" = 0 ] || fail "$fc_failed cases failed"
printf 'FC_INSTALL_OK 10\n'
exit 0
