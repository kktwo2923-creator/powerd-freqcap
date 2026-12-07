# The core resolves both built-in lists and explicit per-app choices. Keeping
# the reader shared ensures that a save and the daemon agree about precedence.
APP_POLICIES="$MODDIR/app_policies.tsv"

cmd_app_policies_get() {
  "$MODDIR/bin/powerd" --app-policies --config "$CONF" 2>/dev/null || err "无法读取应用策略"
}

cmd_app_policy_set() {
  local pkg="$1" strategy="$2" tmp
  [ "${#pkg}" -le 255 ] || err "包名过长"
  case "$pkg" in
    android) ;;
    *) printf '%s\n' "$pkg" | grep -Eq '^[A-Za-z][A-Za-z0-9_]*(\.[A-Za-z][A-Za-z0-9_]*)+$' || err "包名非法"
       case "$pkg" in *[!A-Za-z0-9._]*) err "包名非法" ;; esac ;;
  esac
  case "$strategy" in default|game|media|music|social|reading|navigation|camera|blacklist) ;; *) err "未知应用策略" ;; esac
  cfg_lock
  [ ! -L "$APP_POLICIES" ] || err "策略文件不是普通文件"
  tmp=$(mktemp "$MODDIR/.app-policies.XXXXXX") || err "无法创建策略临时文件"
  if { [ -e "$APP_POLICIES" ] && { [ ! -f "$APP_POLICIES" ] ||
       ! awk -F '\t' -v p="$pkg" '$1 != p' "$APP_POLICIES" > "$tmp"; }; } ||
     ! printf '%s\t%s\n' "$pkg" "$strategy" >> "$tmp" ||
     ! chmod 0644 "$tmp" || ! mv -f "$tmp" "$APP_POLICIES"; then
    rm -f "$tmp"
    err "无法保存应用策略"
  fi
  cfg_unlock
  echo OK
}
