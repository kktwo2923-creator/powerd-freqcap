# BEGIN legacy-sleep-recovery
# Inline in customize.sh/service.sh; no install-time Android writes.

_ktu_sleep_valid_boot() {
  # Treat boot IDs as opaque ASCII tokens; no empty or multiline values.
  case "$1" in ''|*[!0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_-]*) return 1 ;; esac
  [ "${#1}" -le 64 ]
}

_ktu_sleep_boot_id() (
  [ -f "$1" ] && [ ! -L "$1" ] || return 0
  value=$(head -c 66 "$1" 2>/dev/null) || return 0
  if _ktu_sleep_valid_boot "$value"; then printf '%s' "$value"; fi
)

_ktu_sleep_safe_snapshot() (
  [ -f "$1" ] && [ ! -L "$1" ] && [ -r "$1" ] && [ -s "$1" ] || return 1
  size=$(head -c 65537 "$1" | wc -c)
  [ "$size" -gt 0 ] && [ "$size" -le 65536 ] || return 1
  # Some shells drop NULs while reading lines. Never repair a package name.
  [ "$(LC_ALL=C tr -cd '\000' < "$1" | wc -c)" -eq 0 ]
)

# Save the legacy boot ID *before* service.sh overwrites powerd.boot_id.
# Also save the installer boot ID to defer live cleanup even if the old ID is missing.
ktu_stage_sleep_recovery() (
  old=${1:-}; mod=${2:-}
  [ -n "$old" ] && [ -n "$mod" ] || return 0
  [ ! -L "$old" ] && [ ! -L "$old/run" ] || return 0
  snap=$old/run/ds_snap.conf
  _ktu_sleep_safe_snapshot "$snap" || return 0

  run=$mod/run
  recovery=$run/legacy-sleep-recovery
  [ ! -L "$mod" ] && [ ! -L "$run" ] && [ ! -L "$recovery" ] || return 1
  if [ -e "$recovery" ]; then _ktu_sleep_safe_snapshot "$recovery"; return "$?"; fi
  staged_boot=$(_ktu_sleep_boot_id /proc/sys/kernel/random/boot_id)
  _ktu_sleep_valid_boot "$staged_boot" || return 1
  umask 077
  mkdir -p "$run" || return 1
  tmp=$(mktemp "$run/.legacy-sleep-recovery.XXXXXX") || return 1
  trap 'rm -f "$tmp"' EXIT
  {
    printf 'old_boot=%s\nstaged_boot=%s\n' \
      "$(_ktu_sleep_boot_id "$old/run/powerd.boot_id")" "$staged_boot" &&
      head -c 65537 "$snap"
  } > "$tmp" || return 1
  _ktu_sleep_safe_snapshot "$tmp" || return 1
  mv -f "$tmp" "$recovery"
)

# Restart-only recovery: the legacy daemon has no SIGTERM trap and can still
# own/update this state on its boot. After reboot force-idle no longer persists,
# so dozed=1 is deliberately NOT replayed as unforce (even with a missing ID).
# Returns 1 if any removal failed; only failed entries are kept for the next boot.
ktu_retire_sleep() (
  mod=${1:-}; boot=${2:-}
  [ -n "$mod" ] && _ktu_sleep_valid_boot "$boot" || return 0
  run=$mod/run
  recovery=$run/legacy-sleep-recovery
  [ ! -L "$mod" ] && [ ! -L "$run" ] || return 0
  _ktu_sleep_safe_snapshot "$recovery" || return 0
  [ "$(getprop sys.boot_completed 2>/dev/null)" = 1 ] || return 0

  exec 3< "$recovery" || return 1
  IFS= read -r old_line <&3 && IFS= read -r staged_line <&3 || return 1
  case "$old_line" in old_boot=*) ;; *) return 1 ;; esac
  case "$staged_line" in staged_boot=*) ;; *) return 1 ;; esac
  _ktu_sleep_valid_boot "${staged_line#staged_boot=}" || return 1
  if [ "$old_line" != old_boot= ]; then _ktu_sleep_valid_boot "${old_line#old_boot=}" || return 1; fi
  [ "$old_line" != "old_boot=$boot" ] && [ "$staged_line" != "staged_boot=$boot" ] || return 0

  umask 077
  tmp=$(mktemp "$run/.legacy-sleep-recovery.XXXXXX") || return 1
  trap 'rm -f "$tmp"' EXIT
  printf '%s\n%s\n' "$old_line" "$staged_line" > "$tmp" || return 1
  export LC_ALL=C
  seen=' '; failed=0
  while IFS= read -r line <&3 || [ -n "$line" ]; do
    case "$line" in added=*) pkg=${line#added=} ;; *) continue ;; esac
    # Complete Android app ID: two or more dot-separated ASCII identifier segments.
    case "$pkg" in
      *[!A-Za-z0-9_.]*|[!A-Za-z]*|.*|*.|*.[!A-Za-z]* ) continue ;;
      *.*) ;; *) continue ;;
    esac
    [ "${#pkg}" -le 255 ] || continue
    case "$seen" in *" $pkg "*) continue ;; esac
    seen="$seen$pkg "
    if ! timeout -k 1 2 cmd deviceidle whitelist "-$pkg" </dev/null >/dev/null 2>&1 3<&-; then
      printf 'added=%s\n' "$pkg" >> "$tmp" || return 1
      failed=1
    fi
  done
  exec 3<&-
  if [ "$failed" -eq 0 ]; then
    rm -f "$recovery"
  else
    mv -f "$tmp" "$recovery"
    return 1
  fi
)
# END legacy-sleep-recovery
