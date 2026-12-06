# The installed set always comes from PackageManager. This cache is for labels
# only: an old or partial label scan must never add/drop a package in the list.
APPS_CACHE="$RUN_DIR/apps.cache"
APPS_LOCK="$RUN_DIR/apps.lock"
APPS_LABEL_ATTEMPT="$RUN_DIR/apps.labels.attempt"

apps_scan() (
  local raw clean
  raw=$(mktemp "$RUN_DIR/.labels.raw.XXXXXX") || { rmdir "$APPS_LOCK" 2>/dev/null; exit 1; }
  clean="$raw.clean"
  trap 'rm -f "$raw" "$clean"; rmdir "$APPS_LOCK" 2>/dev/null || :' EXIT
  trap 'exit 1' HUP INT TERM
  [ -f "$MODDIR/bin/applabel.dex" ] || exit 0
  # A nonzero exit (especially timeout) is not a complete label snapshot.
  CLASSPATH="$MODDIR/bin/applabel.dex" timeout 40 /system/bin/app_process /system/bin AppLabel > "$raw" 2>/dev/null || exit 1
  awk -F '\t' '
    $1 ~ /^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)*$/ && length($1)<=255 && NF>1 {
      p=$1; label=substr($0,index($0,"\t")+1); gsub(/[[:cntrl:]]/," ",label)
      if (label!="" && label!=p) print p "\t" label
    }
  ' "$raw" > "$clean" || exit 1
  if [ -s "$clean" ]; then mv -f "$clean" "$APPS_CACHE" || exit 1; fi
)

apps_scan_bg() {
  local force="$1" mt now lock_age
  [ -f "$MODDIR/bin/applabel.dex" ] || return 0
  now=$(date +%s)
  if [ "$force" != force ] && [ -s "$APPS_CACHE" ]; then
    mt=$(stat -c '%Y' "$APPS_CACHE" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) ;; *) [ $((now-mt)) -ge 900 ] || return 0 ;; esac
  fi
  # Multiple pickers can request inventory. Bound the label work, even on a
  # ROM where the optional helper cannot return labels.
  mt=$(stat -c '%Y' "$APPS_LABEL_ATTEMPT" 2>/dev/null)
  case "$mt" in ''|*[!0-9]*) ;; *) [ $((now-mt)) -ge 45 ] || return 0 ;; esac
  if ! mkdir "$APPS_LOCK" 2>/dev/null; then
    mt=$(stat -c '%Y' "$APPS_LOCK" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) return 0 ;; esac
    lock_age=$((now-mt))
    [ "$lock_age" -ge 90 ] || return 0
    rmdir "$APPS_LOCK" 2>/dev/null && mkdir "$APPS_LOCK" 2>/dev/null || return 0
  fi
  : > "$APPS_LABEL_ATTEMPT"
  if command -v setsid >/dev/null 2>&1; then
    setsid sh "$0" apps_scan_job </dev/null >/dev/null 2>&1 &
  else
    ( apps_scan ) </dev/null >/dev/null 2>&1 &
  fi
}

apps_packages() {
  # On some ROMs cmd package rejects Binder replies if stdout is a regular
  # file under /data/adb (Failed transaction), even though a pipe works.
  # Capture the *complete successful* command first; never accept a timeout
  # prefix, a PackageManager error, or old cached packages as installed.
  local seconds="$1" raw="$2" target="$3" output
  shift 3
  output=$(timeout "$seconds" pm list packages "$@" 2>/dev/null) || return 1
  printf '%s\n' "$output" > "$raw" || return 1
  awk '
    /^package:/ {
      sub(/^package:/, ""); sub(/\r$/, "")
      if ($0 ~ /^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)*$/ && length($0)<=255) print
    }
  ' "$raw" > "$target"
}

cmd_apps_all() (
  local scratch current user started left labels request="${1:-}"
  mkdir -p "$RUN_DIR" || err "无法创建应用列表目录"
  scratch=$(mktemp -d "$RUN_DIR/.apps.list.XXXXXX") || err "无法创建应用列表临时目录"
  trap 'rm -f "$scratch/raw" "$scratch/main" "$scratch/profile" "$scratch/merged" "$scratch/sorted" "$scratch/users"; rmdir "$scratch" 2>/dev/null || :' EXIT
  trap 'exit 1' HUP INT TERM
  started=$(date +%s)
  current=$(timeout 2 am get-current-user 2>/dev/null)
  case "$current" in ''|*[!0-9]*) current= ;; esac
  set --
  [ -z "$current" ] || set -- --user "$current"
  if ! apps_packages 5 "$scratch/raw" "$scratch/main" "$@" || [ ! -s "$scratch/main" ]; then
    err "无法读取当前用户的应用列表，请重试"
  fi
  cp "$scratch/main" "$scratch/merged" || err "无法保存应用列表"

  # Include clone/work profiles or secondary users that PackageManager lets
  # this root shell read. Settings still identify an application by package.
  local users_output
  if users_output=$(timeout 2 pm list users 2>/dev/null); then
    printf '%s\n' "$users_output" > "$scratch/raw" || err "无法保存用户清单"
    awk '/UserInfo\{[0-9]+:/ { sub(/^.*UserInfo\{/,""); sub(/:.*/,""); print }' "$scratch/raw" > "$scratch/users"
    while IFS= read -r user; do
      case "$user" in ''|*[!0-9]*) continue ;; esac
      [ "$user" != "${current:-0}" ] || continue
      left=$((started + 12 - $(date +%s)))
      [ "$left" -gt 0 ] || break
      [ "$left" -le 3 ] || left=3
      if apps_packages "$left" "$scratch/raw" "$scratch/profile" --user "$user"; then
        cat "$scratch/profile" >> "$scratch/merged" || err "无法合并分身应用列表"
      fi
    done < "$scratch/users"
  fi

  LC_ALL=C sort -u "$scratch/merged" > "$scratch/sorted" || err "无法整理应用列表"
  labels=/dev/null
  [ ! -r "$APPS_CACHE" ] || labels="$APPS_CACHE"
  awk -F '\t' '
    FILENAME==ARGV[1] {
      l=substr($0,index($0,"\t")+1); gsub(/[[:cntrl:]]/," ",l)
      if (NF>1 && l!="" && l!=$1) tag[$1]=l
      next
    }
    { print $0 "\t" (($0 in tag) ? tag[$0] : $0) }
  ' "$labels" "$scratch/sorted" || err "无法输出应用列表"
  apps_scan_bg "$request"
  exit 0
)
