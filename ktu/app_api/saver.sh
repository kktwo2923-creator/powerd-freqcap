# SPDX-License-Identifier: GPL-3.0-or-later
# Inlined by package.py only in the `saver` command. No second KSU module.
# Keep user configuration separate from per-boot ownership of system saver.
sv_dir=/data/adb/ktu_saver
sv_cfg=$sv_dir/config.conf
sv_id=com.android.shell:ktu_saver_pill
sv_res=com.android.systemui:color/battery_progress_bar_color_save_mode
sv_boot=
sv_miss=0
sv_num_ms() { valid_dec "$1" 10 && [ "$1" -ge 1000 ] && [ "$1" -le 2147483647 ]; }
sv_color_ok() {
  case "$1" in 0x????????) ;; *) return 1 ;; esac
  case "${1#0x}" in *[!0-9a-fA-F]*) return 1 ;; esac
}
sv_init() {
  umask 077
  [ ! -L "$sv_dir" ] && mkdir -p "$sv_dir" && chmod 700 "$sv_dir" || err '无法读取省电配置'
  read -r sv_boot < /proc/sys/kernel/random/boot_id || err '缺少启动标识'
  [ -n "$sv_boot" ] || err '启动标识无效'
  # Android mksh marks nonstandard descriptors close-on-exec; pass explicitly to flock.
  exec 8>"$sv_dir/state.lock" || err '省电锁不可用'
}
sv_lock() {
  local n=0
  while ! flock -n 8 8>&8 2>/dev/null; do
    n=$((n+1)); [ "$n" -lt 35 ] || return 1
    sleep 0.1
  done
}
sv_unlock() { flock -u 8 8>&8; }
sv_load() {
  local k v b p
  sv_on=0 sv_color=0xe6000000 sv_target=0 sv_phase=idle
  # v2 always follows the user's timeout and handles games automatically.
  # Ignore legacy GAME_OFF=0 / KEEP_TIMEOUT=0 rather than perpetuating a hidden switch.
  if [ -f "$sv_cfg" ] && [ ! -L "$sv_cfg" ]; then
    while IFS='=' read -r k v || [ -n "$k" ]; do
      case "$k:$v" in
        STATE:0|STATE:1) sv_on=$v ;;
        ORIGINAL_TIMEOUT:*) sv_num_ms "$v" && sv_target=$v ;;
        PILL_COLOR:*) sv_color_ok "$v" && sv_color=$v ;;
      esac
    done < "$sv_cfg"
  fi
  if [ -f "$sv_dir/session" ] && read -r b p < "$sv_dir/session" && [ "$b" = "$sv_boot" ]; then
    case "$p" in owned|skip) sv_phase=$p ;; esac
  fi
  return 0
}
sv_save() {
  printf 'STATE=%s\nPILL_COLOR=%s\nORIGINAL_TIMEOUT=%s\n' \
    "$sv_on" "$sv_color" "$sv_target" > "$sv_cfg.new" && mv -f "$sv_cfg.new" "$sv_cfg"
}
sv_phase_to() {
  [ "$1" = "$sv_phase" ] && return 0
  printf '%s %s\n' "$sv_boot" "$1" > "$sv_dir/session.new" && mv -f "$sv_dir/session.new" "$sv_dir/session" || return 1
  sv_phase=$1
}
sv_alive() {
  local boot pid
  [ -f "$sv_dir/leader" ] && [ -f "$sv_dir/worker" ] && read -r boot pid < "$sv_dir/worker" &&
    [ "$boot" = "$sv_boot" ] && valid_dec "$pid" 9 && [ "$pid" -gt 1 ] && kill -0 "$pid" 2>/dev/null &&
    ! flock -n 0 < "$sv_dir/leader" 2>/dev/null
}
sv_game_read() {
  local up rest sec age
  sv_game=0 sv_fresh=0
  read_runtime_sample
  [ "$_runtime" = current ] && [ "${#_sample_ms}" -gt 3 ] || return 0
  read -r up rest < /proc/uptime || return 0
  sec=${_sample_ms%???}; age=$((${up%%.*} - sec))
  [ "$age" -ge 0 ] && [ "$age" -le $((_interval*2+2)) ] || return 0
  sv_fresh=1
  if [ "$_state" = game ] && [ "$_scene" = game ] && [ "$_screen" = on ] && valid_pkg "$_game"; then
    sv_game=1
  fi
}
sv_setting() { timeout 2 cmd settings --user 0 "$@" 2>/dev/null; }
sv_low() { sv_setting get global low_power; }
sv_owner_user() { [ "$(timeout 2 cmd activity get-current-user 2>/dev/null)" = 0 ]; }
sv_unplugged() {
  local report
  report=$(timeout 2 dumpsys battery 2>/dev/null) || return 1
  case "$report" in *'powered: true'*) return 1 ;; *'powered: false'*) return 0 ;; *) return 1 ;; esac
}
sv_overlay_ok() {
  local c
  timeout 3 cmd overlay list --user 0 com.android.systemui 2>/dev/null | grep -Fxq "[x] $sv_id" || return 1
  c=$(timeout 3 cmd overlay lookup --user 0 com.android.systemui "$sv_res" 2>/dev/null) || return 1
  [ "${c##*#}" = "${sv_color#0x}" ]
}
sv_overlay() {
  if [ "$sv_on" != 1 ]; then
    if timeout 3 cmd overlay list --user 0 com.android.systemui 2>/dev/null | grep -Fxq "[x] $sv_id"; then
      timeout 3 cmd overlay disable --user 0 "$sv_id" >/dev/null 2>&1 || return 1
    fi
    return 0
  fi
  sv_overlay_ok && return 0
  timeout 3 cmd overlay fabricate --target com.android.systemui --name ktu_saver_pill "$sv_res" 0x1c "$sv_color" >/dev/null 2>&1 &&
    timeout 3 cmd overlay enable --user 0 "$sv_id" >/dev/null 2>&1 && sv_overlay_ok
}

# Only change Android's real saver on game edges. No UI kill, refresh-rate or
# thermal edits. Keep the overlay registered while gaming: it is inert with saver off.
sv_mode() {
  local i=0
  timeout 3 cmd power set-mode "$1" >/dev/null 2>&1 || return 1
  while [ "$i" -lt 6 ]; do
    sv_lp=$(sv_low)
    [ "$sv_lp" = "$1" ] && return 0
    i=$((i+1)); sleep 0.12
  done
  return 1
}
sv_record_target() {
  local prior=$sv_target
  sv_num_ms "$1" && [ "$1" != "$sv_target" ] || return 0
  sv_target=$1
  sv_save || { sv_target=$prior; return 1; }
}
sv_capture() {
  # Capture at opt-in (also once when upgrading). A live normal-mode selection
  # wins. When already saving, use the ROM's pre-saver snapshot for user 0.
  local cur backup owner
  sv_owner_user || return 1
  cur=$(sv_setting get system screen_off_timeout)
  if [ "$sv_lp" = 0 ]; then
    sv_num_ms "$cur" && sv_target=$cur
  elif [ "$sv_lp" = 1 ]; then
    owner=$(sv_setting get system powersave_backup_user)
    backup=$(sv_setting get system powersave_backup_screenoff_time)
    if [ "$owner" = 0 ] && sv_num_ms "$backup"; then sv_target=$backup
    elif sv_num_ms "$cur" && [ "$cur" != 15000 ]; then sv_target=$cur; fi
  fi
  return 0
}
sv_timeout() {
  local cur
  [ "$sv_on" = 1 ] || return 0
  if [ "$sv_target" = 0 ]; then
    sv_capture || return 0
    [ "$sv_target" != 0 ] || return 0
    sv_save || return 1
  fi
  cur=$(sv_setting get system screen_off_timeout)
  sv_num_ms "$cur" || return 0
  if [ "$sv_lp" = 0 ]; then
    # Update only from two matching, non-game samples chosen in normal mode.
    # Even 15s is a valid user setting. Never learn the transient saver clamp.
    if [ "$cur" = "${sv_last_normal:-}" ]; then sv_record_target "$cur"; fi
    sv_last_normal=$cur
  elif [ "$sv_lp" = 1 ]; then
    sv_last_normal=
    # During saver, never replace the baseline with the shortened value, a
    # temporary game value, or a stale ROM backup. Leave manual increases alone.
    if [ "$cur" -lt "$sv_target" ] && [ "$(sv_low)" = 1 ] &&
       [ "$(sv_setting get system screen_off_timeout)" = "$cur" ]; then
      sv_setting put system screen_off_timeout "$sv_target" >/dev/null || return 1
    fi
  fi
}
sv_release() {
  if [ "$sv_phase" = owned ]; then
    case "$sv_lp" in
      0)
        # A charging transition or Android user switch takes precedence.
        if sv_unplugged && sv_owner_user && [ "$(sv_low)" = 0 ]; then
          sv_mode 1 || return 1
        fi ;;
      1) : ;;
      *) return 1 ;;
    esac
  fi
  sv_phase_to idle
}
sv_tick() {
  local pause=0
  sv_lp=$(sv_low)
  case "$sv_lp" in 0|1) ;; *) return 1 ;; esac
  if [ "$sv_on" = 1 ]; then
    sv_game_read
    if [ "$sv_fresh" = 1 ]; then
      sv_miss=0; pause=$sv_game
    elif [ "$sv_phase" != idle ]; then
      # Ignore a brief daemon restart; never enter on a missing or expired sample.
      sv_miss=$((sv_miss+1)); [ "$sv_miss" -lt 3 ] && return 0
    fi
  fi
  if [ "$pause" = 1 ]; then
    if [ "$sv_phase" = idle ]; then
      # If already off on entry do not turn it on at the end. If the user switches
      # it back on during play, surrender this session rather than fighting them.
      sv_phase_to skip || return 1
      if [ "$sv_lp" = 1 ] && sv_owner_user && sv_unplugged && [ "$(sv_low)" = 1 ]; then
        sv_mode 0 || return 1
        sv_phase_to owned || { sv_mode 1 || :; return 1; }
      fi
    elif [ "$sv_phase" = owned ]; then
      if [ "$sv_lp" != 0 ] || ! sv_unplugged || ! sv_owner_user; then sv_phase_to skip; fi
    fi
    sv_last_normal=
    return 0
  fi
  sv_release || return 1
  if sv_owner_user; then sv_timeout; fi
}
sv_disabled() { [ ! -d "$MODDIR" ] || [ -f "$MODDIR/disable" ] || [ -f "$MODDIR/remove" ]; }
sv_stop() {
  sv_lp=$(sv_low); sv_release || return 1
  sv_on=0; sv_overlay
}
sv_finish() {
  trap - EXIT HUP INT TERM
  sv_unlock 2>/dev/null || :
  if sv_lock; then
    sv_load; sv_stop || :
    rm -f "$sv_dir/worker"; sv_unlock
  fi
}
sv_worker() {
  exec 9>"$sv_dir/leader" || return 1
  flock -n 9 9>&9 || return 0
  trap 'exit 0' HUP INT TERM
  trap sv_finish EXIT
  printf '%s %s\n' "$sv_boot" "$$" > "$sv_dir/worker"
  local i=0 prev='' failed=0
  while :; do
    if sv_lock; then
      sv_load
      if sv_disabled || [ "$sv_on" != 1 ]; then
        # Resign while holding the state lock: a simultaneous 'on' must not adopt a dying worker.
        trap - EXIT HUP INT TERM
        sv_stop || :
        rm -f "$sv_dir/worker"
        flock -u 9 9>&9
        sv_unlock; return 0
      fi
      if [ "$prev" != "$sv_color" ] || [ "$i" = 0 ]; then
        sv_overlay || :; prev=$sv_color
      fi
      if sv_tick; then failed=0; else failed=$((failed+1)); fi
      sv_unlock
      i=$(((i+1)%30))
    fi
    # Keep a failed restoration claim for retry, never force low_power via raw settings.
    if [ "$failed" -ge 3 ]; then sleep 10; else sleep 2; fi
  done
}
sv_start() {
  local wait=0
  sv_alive && return 0
  if command -v setsid >/dev/null 2>&1; then
    setsid sh "$MODDIR/app/api.sh" saver worker 8>&- </dev/null >/dev/null 2>&1 &
  else
    nohup sh "$MODDIR/app/api.sh" saver worker 8>&- </dev/null >/dev/null 2>&1 &
  fi
  while [ "$wait" -lt 20 ]; do
    sv_alive && return 0
    wait=$((wait+1)); sleep 0.05
  done
  return 1
}
sv_status() {
  local active=0 ov=0 alive=0 current=0 own=0
  sv_game_read
  sv_lp=$(sv_low); case "$sv_lp" in 0|1) ;; *) err '读取系统省电失败' ;; esac
  current=$(sv_setting get system screen_off_timeout); sv_num_ms "$current" || current=0
  sv_alive && alive=1
  sv_overlay_ok && ov=1
  [ "$sv_phase" = owned ] && own=1
  if [ "$sv_on:$alive:$sv_lp:$sv_game" = 1:1:1:0 ]; then active=1; fi
  printf '{"ok":true,"protocol":2,"state":%s,"pill_color":"%s","keep_timeout":%s,"timeout_target":%s,"game_off":%s,"game":%s,"effective":%s,"saver":%s,"timeout":%s,"overlay":%s,"watcher":%s,"owned":%s,"fresh":%s}\n' \
    "$sv_on" "$sv_color" 1 "$sv_target" 1 "$sv_game" "$active" "$sv_lp" "$current" "$ov" "$alive" "$own" "$sv_fresh"
}
saver_main() {
  local op=${1:-status} value=${2:-} old
  sv_init
  if [ "$op" = worker ]; then sv_worker; return $?; fi
  if [ "$op" != cleanup ] && sv_disabled; then err 'KTU 模块已停用'; fi
  sv_lock || err '常态省电正忙'
  sv_load
  old=$sv_on
  case "$op" in
    status) sv_status; return $? ;;
    boot) if [ "$sv_on" = 1 ]; then sv_start; else sv_stop; fi; return $? ;;
    on) sv_on=1 ;; off|cleanup) sv_on=0 ;; toggle) sv_on=$((1-sv_on)) ;;
    color) value=$(printf '%s' "$value" | tr A-F a-f); value=0x${value#0x}; sv_color_ok "$value" || err '颜色应为八位 ARGB'; sv_color=$value ;;
    *) err '不支持的常态省电命令' ;;
  esac
  if [ "$old:$sv_on" = 0:1 ]; then
    sv_target=0
    sv_lp=$(sv_low); sv_capture || err '无法读取主用户的息屏设置'
  fi
  sv_save || err '保存省电配置失败'
  if [ "$sv_on" = 1 ]; then
    sv_start || err '守护进程启动失败'
    if [ "$op" = on ] || [ "$op" = color ] || [ "$op" = toggle ]; then
      sv_overlay || err '本机不支持电池颜色覆盖'
    fi
    sv_tick || err '系统省电设置暂未确认'
  else
    sv_stop || err '省电状态恢复尚未确认'
  fi
  sv_unlock
  echo OK
}
