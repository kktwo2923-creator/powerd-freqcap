#!/system/bin/sh
# Native App API; the packager inlines the inventory, telemetry and strategy helpers.
# The script lives at <module>/app/api.sh. All state comes from that module.
_self=$0
case "$_self" in */*) ;; *) _self="$PWD/$_self" ;; esac
_api_dir=$(cd -P "${_self%/*}" && pwd) || exit 1
MODDIR=${_api_dir%/app}
CONF="$MODDIR/powerd.conf"
RUN_DIR="$MODDIR/run"
LOG_FILE="$MODDIR/powerd.log"
ICON_BIN="$MODDIR/bin/apkicon"

err() { printf 'ERR: %s\n' "$*"; exit 1; }
[ "$(id -u 2>/dev/null)" = 0 ] || err '需要 Root 权限'
_core_pid() { "$MODDIR/bin/powerd" --probe 2>/dev/null; }

API_LOG="$RUN_DIR/api.log"
_log_api() {
  local sz
  [ -d "$RUN_DIR" ] || mkdir -p "$RUN_DIR" 2>/dev/null
  sz=$(stat -c '%s' "$API_LOG" 2>/dev/null)
  case "$sz" in ''|*[!0-9]*) sz=0 ;; esac
  [ "$sz" -gt 65536 ] && : > "$API_LOG" 2>/dev/null
  printf '%s %s\n' "$(date +%H:%M:%S)" "$*" >> "$API_LOG" 2>/dev/null
}

jesc() {
  printf '%s' "$1" | LC_ALL=C tr '\001-\037' ' ' | sed 's/\\/\\\\/g; s/"/\\"/g'
}

valid_pkg() {
  [ "${#1}" -le 255 ] || return 1
  case "$1" in ''|[!a-zA-Z]*|*[!a-zA-Z0-9._]*|*.|*.[!a-zA-Z]*) return 1 ;; esac
  return 0
}

cmd_clusters() {
  "$MODDIR/bin/powerd" --clusters --config "$CONF" || err "无法读取 CPU 簇"
}

cmd_ping() { echo OK; }

cmd_log() {
  local n="$1"
  case "$n" in ''|*[!0-9]*|?????*) n=200 ;; esac
  [ "$n" -gt 1000 ] && n=1000
  [ -e "$LOG_FILE" ] || return 0
  [ -f "$LOG_FILE" ] && [ ! -L "$LOG_FILE" ] || err '日志文件不可读'
  timeout 5 tail -n "$n" "$LOG_FILE" 2>/dev/null || err '日志读取失败'
}

_conf_read() {
  [ -f "$CONF" ] || return 1
  awk -v key="$1" '
    function trim(s) { gsub(/^[ \t]+|[ \t\r]+$/, "", s); return s }
    index($0,"=") {
      sep=index($0,"="); k=trim(substr($0,1,sep-1))
      if (k!=key) next
      v=substr($0,sep+1); sub(/#.*/, "", v); v=trim(v)
      q=substr(v,1,1)
      if (length(v)>=2 && (q==sprintf("%c",34) || q==sprintf("%c",39)) && substr(v,length(v),1)==q)
        v=substr(v,2,length(v)-2)
      out=v; found=1
    }
    END { if (found) printf "%s", out; else exit 1 }
  ' "$CONF"
}
CONF_KEYS="LIMIT_MODE INTERVAL CPU_PCT_BIG CPU_PCT_MID2 CPU_PCT_MID CPU_PCT_LITTLE WALT_CAP_ENABLED GPU_CAP_ENABLED GPU_PCT SMART_LEARN SMART_EM SMART_PASSIVE SCENE_ENABLED SCENE_STATIC_PCT SCENE_MEDIA_PCT SCENE_MUSIC_PCT SCENE_SOCIAL_PCT SCENE_READING_PCT SCENE_NAV_PCT SCENE_CAMERA_PCT"

# GET uses one config snapshot and one awk. Keep the fallback keys explicit.
CONF_DEFAULTS='LIMIT_MODE=advanced INTERVAL=3 WALT_CAP_ENABLED=1 GPU_CAP_ENABLED=0 GPU_PCT=70 SMART_LEARN=1 SMART_EM=off SMART_PASSIVE=0 CPU_PCT_BIG=44 CPU_PCT_MID2=50 CPU_PCT_MID=48 CPU_PCT_LITTLE=60 SCENE_ENABLED=0 SCENE_STATIC_PCT=100 SCENE_MEDIA_PCT=60 SCENE_MUSIC_PCT=40 SCENE_SOCIAL_PCT=55 SCENE_READING_PCT=45 SCENE_NAV_PCT=65 SCENE_CAMERA_PCT=80'

SCENE_CAP_KEYS='SCENE_STATIC_CAP SCENE_MEDIA_CAP SCENE_MUSIC_CAP SCENE_SOCIAL_CAP SCENE_READING_CAP SCENE_NAV_CAP SCENE_CAMERA_CAP'
CONF_KEYS="$CONF_KEYS $SCENE_CAP_KEYS"
for key in $SCENE_CAP_KEYS; do CONF_DEFAULTS="$CONF_DEFAULTS $key=0,0,0,0,0"; done
# Read-only inputs for automatic previews. Do not allow conf_set to overwrite
# the SoC defaults or make a saved scene depend on the global CPU slider.
CONF_KEYS="$CONF_KEYS KTU_SOC_LAYOUT"
CONF_DEFAULTS="$CONF_DEFAULTS KTU_SOC_LAYOUT=0"
for kind in MEDIA MUSIC SOCIAL READING NAV CAMERA; do
  CONF_KEYS="$CONF_KEYS APP_CAP_$kind"
  CONF_DEFAULTS="$CONF_DEFAULTS APP_CAP_$kind=0,0,0,0,0"
done

# Serialize config and strategy writes.
CFG_LOCK="$RUN_DIR/.cfg.lock"
cfg_lock() {
  local attempt=0
  mkdir -p "$RUN_DIR" 2>/dev/null || err "无法创建运行目录"
  while ! mkdir "$CFG_LOCK" 2>/dev/null; do
    attempt=$((attempt+1)); [ "$attempt" -lt 60 ] || err "配置正在被使用，请重试"
    sleep 0.1 2>/dev/null || sleep 1
  done
  trap 'cfg_unlock' EXIT
  trap 'exit 1' HUP INT TERM
}
cfg_unlock() { rmdir "$CFG_LOCK" 2>/dev/null || :; trap - EXIT HUP INT TERM; }

cmd_conf_get() {
  local input="$CONF"
  [ -f "$input" ] && [ -r "$input" ] || input=/dev/null
  LC_ALL=C awk -v keys="$CONF_KEYS" -v defaults="$CONF_DEFAULTS" '
    function trim(s) { gsub(/^[ \t]+|[ \t\r]+$/, "", s); return s }
    function j(s,    i,c,out) {
      gsub(/[\001-\037]/," ",s)
      for (i=1;i<=length(s);i++) {
        c=substr(s,i,1); if (c=="\"" || c=="\\") out=out "\\"; out=out c
      }
      return out
    }
    BEGIN {
      n=split(keys,key," "); m=split(defaults,def," ")
      for (i=1;i<=m;i++) { split(def[i],a,"="); value[a[1]]=a[2] }
    }
    index($0,"=") {
      sep=index($0,"="); k=trim(substr($0,1,sep-1)); if (!(k in value)) next
      v=substr($0,sep+1); sub(/#.*/,"",v); v=trim(v); q=substr(v,1,1)
      if (length(v)>=2 && (q=="\"" || q==sprintf("%c",39)) && substr(v,length(v),1)==q) v=substr(v,2,length(v)-2)
      value[k]=v
    }
    END {
      printf "{"
      for (i=1;i<=n;i++) {
        k=key[i]; v=value[k]
        if (k=="LIMIT_MODE" && v=="scene") v="advanced"
        if (k=="SMART_EM" && v !~ /^(observe|apply|compat|auto)$/) v="off"
        if (k=="GPU_PCT" && (v !~ /^[0-9]+$/ || length(v)>3 || v+0<1 || v+0>100)) v="70"
        if ((k=="GPU_CAP_ENABLED" || k=="SMART_PASSIVE") && v !~ /^1$/) v="0"
        printf "%s\"%s\":\"%s\"", (i>1?",":""), k, j(v)
      }
      print "}"
    }' "$input"
}

# Caller holds the configuration lock throughout the transaction.
_write_conf_locked() {
  local k="$1" v="$2" tmp
  [ -f "$CONF" ] || err "配置文件不存在"
  tmp=$(mktemp "$MODDIR/.powerd.conf.XXXXXX") || err "无法创建配置临时文件"
  if ! awk -v k="$k" -v v="$v" '
      { key=$0; if (index(key,"=")) { sub(/=.*/,"",key); gsub(/^[ \t]+|[ \t]+$/,"",key); if (key==k) next } print }
      END { print k "=" v }
    ' "$CONF" > "$tmp" || ! chmod 0644 "$tmp" || ! mv -f "$tmp" "$CONF"; then
    rm -f "$tmp"; err "写入失败"
  fi
}

cmd_conf_set() {
  local k="$1" v="$2" num=0 min=1 max=100
  case "$k" in
    LIMIT_MODE) case "$v" in basic|advanced|smart|off) ;; *) err "模式非法（basic|advanced|smart|off）" ;; esac ;;
    SMART_EM) case "$v" in off|observe|apply|compat|auto) ;; *) err '能效策略非法（off/observe/apply/compat/auto）' ;; esac ;;
    WALT_CAP_ENABLED|GPU_CAP_ENABLED|SCENE_ENABLED|SMART_LEARN|SMART_PASSIVE) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    INTERVAL) num=1; min=1; max=60 ;;
    SCENE_*_CAP)
      case "$k" in *[!A-Z_]*) err 'KTU 不支持此设置' ;; esac
      case " $SCENE_CAP_KEYS " in *" $k "*) ;; *) err 'KTU 不支持此设置' ;; esac
      case "$v" in ''|*[!0-9,]*|,*|*,|*,,*) err '需要五列非负整数' ;; esac
      [ "${#v}" -le 54 ] && LC_ALL=C awk -v row="$v" 'BEGIN {
        if (split(row,col,",")!=5) exit 1
        for (i=1;i<=5;i++) if (length(col[i])>10) exit 1
      }' || err '需要五列非负整数，每列最多十位' ;;
    CPU_PCT_BIG|CPU_PCT_MID2|CPU_PCT_MID|CPU_PCT_LITTLE|GPU_PCT|SCENE_*_PCT)
      case " $CONF_KEYS " in *" $k "*) num=1 ;; *) err "KTU 不支持此设置" ;; esac ;;
    *) err "KTU 不支持此设置" ;;
  esac
  if [ "$num" = 1 ]; then
    case "$v" in ''|*[!0-9]*) err "需要数字" ;; esac
    [ "${#v}" -le 3 ] || err "数值过长"
    [ "$v" -ge "$min" ] && [ "$v" -le "$max" ] || err "有效范围：$min–$max"
  fi
  cfg_lock
  _write_conf_locked "$k" "$v"
  cfg_unlock
  echo OK
}

# @KTU_INVENTORY@

# Icon helpers: bounded compressed payloads for the native list.
icon_candidates() {
  local listing="$1" dens
  for dens in xhdpi hdpi xxhdpi xxxhdpi mdpi; do
    printf '%s\n' "$listing" | grep -i "mipmap-${dens}" | grep -iE 'launcher|icon' | grep -vi 'round'
    printf '%s\n' "$listing" | grep -i "mipmap-${dens}" | grep -iE 'launcher|icon'
  done
  printf '%s\n' "$listing" | grep -iE 'mipmap|drawable' | grep -iE 'launcher|icon' | grep -vi 'round'
  printf '%s\n' "$listing" | grep -iE 'mipmap|drawable' | grep -iE 'launcher|icon'
  printf '%s\n' "$listing" | grep -iE 'ic_launcher_background\.(png|webp|jpg|jpeg)$'
  printf '%s\n' "$listing" | grep -iE '(^|/)(ic_launcher|app_icon|appicon)[^/]*\.(png|webp|jpg|jpeg)$'
}

# 取单个应用图标（data URI）：先用 bin/apkicon 解析 manifest+arsc（支持资源混淆/自适应图标），
# 失败再按文件名找 launcher/icon；结果缓存 7 天，单张 base64 限 120KB。
cmd_app_icon() {
  local p="$1" apk entry mime b64 listing dir f miss mt now cands fallback fb_mime cand
  valid_pkg "$p" || return 1
  command -v unzip >/dev/null 2>&1 || return 1
  dir="$RUN_DIR/icons"
  mkdir -p "$dir" 2>/dev/null
  f="$dir/$p.b64"
  miss="$dir/$p.miss"
  now=$(date +%s)
  # 命中正缓存（图标几乎不变，7 天）
  if [ -s "$f" ]; then
    mt=$(stat -c '%Y' "$f" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) ;; *) [ $((now - mt)) -lt 604800 ] && { cat "$f"; return 0; } ;; esac
  fi
  # 命中负缓存（5 分钟）：0 字节标记原来要压 1 小时，换版本时残留的标记
  # 会让已安装应用一直显示首字母，这里改成 5 分钟自动重试。
  if [ -f "$miss" ]; then
    mt=$(stat -c '%Y' "$miss" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) ;; *) [ $((now - mt)) -lt 300 ] && return 0 ;; esac
    rm -f "$miss" 2>/dev/null
  fi
  for apk in $(timeout 5 pm path "$p" 2>/dev/null | sed 's/^package://'); do
    [ -f "$apk" ] || continue
    cands=""
    if [ -x "$ICON_BIN" ]; then
      # apkicon 是闭源二进制：损坏 APK / 超大 resources.arsc 时可能长时间不返回
      entry=$(timeout 8 "$ICON_BIN" icon "$apk" 2>/dev/null)
      case "$entry" in
        *.xml)
          for cand in $(timeout 8 "$ICON_BIN" refs "$apk" "$entry" 2>/dev/null); do
            entry=$(timeout 8 "$ICON_BIN" id "$apk" "$cand" 2>/dev/null)
            case "$entry" in
              *.png|*.webp|*.jpg|*.jpeg) break ;;
              *) entry="" ;;
            esac
          done
          ;;
      esac
      case "$entry" in
        *.png|*.webp|*.jpg|*.jpeg) cands="$entry" ;;
      esac
    fi
    listing=$(timeout 10 unzip -l "$apk" 2>/dev/null | grep -iE '\.(png|webp|jpg|jpeg)$' | sed -E 's/^ *[^ ]+ +[^ ]+ +[^ ]+ +//')
    [ -n "$listing" ] && cands="$cands
$(icon_candidates "$listing")"
    cands=$(printf '%s\n' "$cands" | awk 'NF && !seen[$0]++')
    [ -n "$cands" ] || continue
    printf '%s\n' "$cands" > "$dir/.cand.$$" 2>/dev/null
    b64=""; fallback=""; fb_mime=""
    while IFS= read -r entry; do
      [ -n "$entry" ] || continue
      case "$entry" in
        *.webp|*.WEBP) mime="image/webp" ;;
        *.jpg|*.jpeg|*.JPG|*.JPEG) mime="image/jpeg" ;;
        *) mime="image/png" ;;
      esac
      b64=$(timeout 10 unzip -p "$apk" "$entry" 2>/dev/null | base64 2>/dev/null | tr -d '\n')
      [ -n "$b64" ] || continue
      [ ${#b64} -le 120000 ] && break
      [ -n "$fallback" ] || { fallback="$b64"; fb_mime="$mime"; }
      b64=""
    done < "$dir/.cand.$$"
    rm -f "$dir/.cand.$$" 2>/dev/null
    [ -n "$b64" ] || { b64="$fallback"; mime="$fb_mime"; }
    [ -n "$b64" ] || continue
    printf 'data:%s;base64,%s' "$mime" "$b64" > "$f" 2>/dev/null
    rm -f "$miss" 2>/dev/null
    cat "$f"
    return 0
  done
  # 取不到：写 5 分钟负缓存，下次自动重试（不再压 1 小时）
  : > "$miss" 2>/dev/null
  return 0
}

cmd_conf_restore() {
  local bak="$MODDIR/powerd.conf.bak" tmp
  [ -f "$bak" ] || err "没有 powerd.conf.bak"
  cfg_lock
  tmp=$(mktemp "$MODDIR/.powerd.conf.XXXXXX") || { cfg_unlock; err "无法创建配置临时文件"; }
  if ! cp -f "$bak" "$tmp" || ! chmod 0644 "$tmp" ||
     { [ -f "$CONF" ] && ! cp -f "$CONF" "$MODDIR/powerd.conf.prev"; } || ! mv -f "$tmp" "$CONF"; then
    rm -f "$tmp"; cfg_unlock; err "还原失败"
  fi
  cfg_unlock
  echo OK
}

cmd_conf_bak() {
  [ -f "$MODDIR/powerd.conf.bak" ] && echo yes || echo no
}

_queue_core() {
  if command -v setsid >/dev/null 2>&1; then
    setsid "$MODDIR/bin/powerd" "$1" --config "$CONF" </dev/null >/dev/null 2>&1 &
  else
    nohup "$MODDIR/bin/powerd" "$1" --config "$CONF" </dev/null >/dev/null 2>&1 &
  fi
}

cmd_restart() {
  local before pid i=0
  cfg_lock
  case "$(_mode_read)" in
    off) "$MODDIR/bin/powerd" --stop --config "$CONF" >/dev/null || err "关闭限频后未能确认恢复"; cfg_unlock; echo OK; return ;;
  esac
  before=$(_core_pid) || before=
  rm -f "$MODDIR/pause"
  _queue_core --restart
  while [ "$i" -lt 22 ]; do
    sleep 1; i=$((i + 1))
    pid=$(_core_pid) || continue
    if [ "$pid" != "$before" ]; then cfg_unlock; echo "OK pid=$pid"; return 0; fi
  done
  err "重启未确认，请查看 powerd.log"
}
_daemon_alive() { _core_pid >/dev/null; }

_mode_read() {
  local m
  m=$(_conf_read LIMIT_MODE 2>/dev/null)
  case "$m" in basic|advanced|smart|off) printf '%s' "$m" ;; scene) printf advanced ;; *) printf advanced ;; esac
}

cmd_mode_set() {
  local m="$1"
  case "$m" in basic|advanced|smart|off) ;; *) err "模式非法（basic|advanced|smart|off）" ;; esac
  cfg_lock
  _write_conf_locked LIMIT_MODE "$m"
  rm -f "$MODDIR/pause"
  case "$m" in
    off)
      # Never leave a delayed stop that can terminate a newly enabled daemon.
      "$MODDIR/bin/powerd" --stop --config "$CONF" >/dev/null || err "限频关闭，恢复尚未确认" ;;
    *) _daemon_alive || _queue_core --daemon ;;
  esac
  cfg_unlock
  echo OK
}


cmd_about() {
  echo "---PROP---"
  cat "$MODDIR/module.prop" 2>/dev/null
  echo "---CHANGELOG---"
  cat "$MODDIR/updatelog.txt" 2>/dev/null
  return 0
}

# @KTU_STRATEGY@

# @KTU_TELEMETRY@

# @KTU_SOC@
# @KTU_CAPS@
# @KTU_PROFILE_API@

case "${1:-}" in
  saver)
    shift
    # @KTU_SAVER@
    saver_main "$@"
    exit $? ;;
  soc_profile) ktu_soc_profile "${2:-balanced}" ;;
  soc_apply) ktu_write_profile "${2:-balanced}" manual ;;
  soc_migrate) ktu_write_profile balanced migrate ;;
  status) cmd_status ;;
  energy_plan)
    "$MODDIR/bin/powerd" --help | grep -q -F -e '--energy-plan' || err '核心不支持能量模型预览'
    "$MODDIR/bin/powerd" --energy-plan --config "$CONF" || err '无法读取能量模型' ;;
  ping) cmd_ping ;;
  version) printf '2\n' ;;
  *)
    _log_api "$1"
    case "$1" in
      log) cmd_log "${2:-}" ;;
      conf_get) cmd_conf_get ;;
      conf_set) cmd_conf_set "${2:-}" "${3:-}" ;;
      conf_restore) cmd_conf_restore ;;
      conf_bak) cmd_conf_bak ;;
      apps_scan_job) apps_scan ;;
      apps_all) cmd_apps_all "${2:-}" ;;
      app_icon) [ "$#" = 2 ] && cmd_app_icon "$2" || err '应用图标未读取' ;;
      clusters) cmd_clusters ;;
      app_policies_get) cmd_app_policies_get ;;
      app_policy_set) cmd_app_policy_set "${2:-}" "${3:-}" ;;
      restart) cmd_restart ;;
      mode_get) cmd_mode_get ;;
      mode_set) cmd_mode_set "${2:-}" ;;
      about) cmd_about ;;
      *) err '未知命令' ;;
    esac ;;
esac
