# Called in a subshell. A PID alone does not identify the writer of run/status.
read_saved_mode() {
  local mode=$1
  case "$mode" in basic|advanced|smart|off) printf '%s' "$mode" ;; *) printf advanced ;; esac
}

read_status_config() {
  awk '
    BEGIN { mode="advanced"; w=1; g=0; pct=70 }
    function trim(s) { gsub(/^[[:space:]]+|[[:space:]]+$/, "", s); return s }
    index($0,"=") {
      sep=index($0,"="); key=trim(substr($0,1,sep-1)); value=substr($0,sep+1)
      if (key !~ /^(LIMIT_MODE|WALT_CAP_ENABLED|GPU_CAP_ENABLED|GPU_PCT)$/) next
      sub(/#.*/, "", value); value=trim(value); q=substr(value,1,1)
      if (length(value)>=2 && (q==sprintf("%c",34) || q==sprintf("%c",39)) && substr(value,length(value),1)==q)
        value=substr(value,2,length(value)-2)
      if (key=="LIMIT_MODE" && value ~ /^(basic|scene|advanced|smart|off)$/) mode=(value=="scene"?"advanced":value)
      if (key=="WALT_CAP_ENABLED") w=(value ~ /^1$/?1:0)
      if (key=="GPU_CAP_ENABLED") g=(value ~ /^1$/?1:0)
      if (key=="GPU_PCT") pct=(value ~ /^[0-9]+$/ && value+0>=1 && value+0<=100?value+0:70)
    }
    END { print mode, w, g, pct }
  ' "$CONF" 2>/dev/null
}

# Only interpolate canonical decimal numbers and separately escaped text.
valid_dec() {
  case "$1" in ''|*[!0-9]*|0?*) return 1 ;; esac
  [ "${#1}" -le "$2" ]
}

json_number() {
  if valid_dec "$1" "$2"; then printf '%s' "$1"; else printf 0; fi
}

# Optional smart measurements retain -1 for unavailable; clamp nothing into a false reading.
smart_number() {
  if valid_dec "$1" "$2" && [ "$1" -le "$3" ]; then printf '%s' "$1"; else printf '%s' -1; fi
}

read_identity() {
  _pid= _start= _alive=0
  local token p start extra
  token=$("$MODDIR/bin/powerd" --probe-detail 2>/dev/null) || return 0
  IFS=' ' read -r p start extra <<EOF
$token
EOF
  if valid_dec "$p" 10 && [ "$p" -gt 1 ] && valid_dec "$start" 16 && [ "$start" != 0 ] && [ -z "$extra" ]; then
    _pid=$p _start=$start _alive=1
  fi
}

read_runtime_sample() {
  _runtime=stopped _state=stopped _run_mode= _schema= _core_version=
  _writer_pid= _writer_start= _writer_boot= _sample_ms=0 _interval=0 _last=
  _fg= _fg_src= _game= _scene= _screen= _soc= _cpu= _cpu_data= _cpu_seen=' ' _cpu_config=' '
  _smart_state= _smart_alpha= _smart_confidence= _smart_bucket=
  _em_mode= _em_ready= _em_candidates= _em_selected= _em_reason= _em_streak=
  _compat_ready= _compat_candidates= _compat_selected= _auto_streak= _auto_applied=
  _po_state= _po_windows= _po_uw= _po_pair= _po_sec= _po_n= _po_recent= _po_age=
  _smart_cpu= _smart_peak= _smart_gpu= _smart_soc= _smart_skin= _smart_learning= _smart_reduced=
  _smart_weighted= _smart_psi= _smart_ms=
  _gpu= _gpu_state=stopped _gpu_enabled= _gpu_pct= _gpu_supported= _gpu_current=0 _gpu_cap=0
  _walt_state=stopped _walt_n=0 _walt_enabled= _walt_supported= _walt_reason=none
  read_identity
  [ "$_alive" = 1 ] || return 0
  _runtime=waiting _state=waiting
  [ -r "$RUN_DIR/status" ] && [ -f "$RUN_DIR/status" ] && [ ! -L "$RUN_DIR/status" ] || return 0
  local k v
  while IFS='=' read -r k v; do
    case "$k" in
      status_schema) _schema=$v ;; core_version) _core_version=$v ;;
      writer_pid) _writer_pid=$v ;; writer_start) _writer_start=$v ;; writer_boot_id) _writer_boot=$v ;;
      sampled_at_boottime_ms) _sample_ms=$v ;; sample_interval_sec) _interval=$v ;; last_seen) _last=$v ;;
      state) _state=$v ;; limit_mode) _run_mode=$v ;; fg) _fg=$v ;; fg_src) _fg_src=$v ;;
      game_pkg) _game=$v ;; scene) _scene=$v ;; screen) _screen=$v ;; soc) _soc=$v ;;
      walt_supported) _walt_supported=$v ;; walt_cap_enabled) _walt_enabled=$v ;;
      walt_state) _walt_state=$v ;; walt_reason) _walt_reason=$v ;; walt_active_clusters) _walt_n=$v ;;
      gpu_result) _gpu=$v ;; gpu_supported) _gpu_supported=$v ;; gpu_cap_enabled) _gpu_enabled=$v ;;
      gpu_pct) _gpu_pct=$v ;; gpu_state) _gpu_state=$v ;; gpu_current_hz) _gpu_current=$v ;; gpu_cap_hz) _gpu_cap=$v ;;
      cap_scope) _scope=$v ;; gpu_target_pct) _gpu_target=$v ;; gpu_target_hz) _target_hz=$v ;;
      smart_state) _smart_state=$v ;; smart_alpha) _smart_alpha=$v ;;
      smart_confidence) _smart_confidence=$v ;; smart_bucket) _smart_bucket=$v ;;
      smart_cpu_pct) _smart_cpu=$v ;; smart_cpu_peak_pct) _smart_peak=$v ;; smart_gpu_pct) _smart_gpu=$v ;;
      smart_cpu_weighted_pct) _smart_weighted=$v ;; smart_cpu_psi_pct) _smart_psi=$v ;;
      smart_sample_ms) _smart_ms=$v ;;
      smart_soc_mc) _smart_soc=$v ;; smart_skin_mc) _smart_skin=$v ;;
      smart_learning) _smart_learning=$v ;; smart_reduced_policies) _smart_reduced=$v ;;
      em_mode) _em_mode=$v ;; em_ready) _em_ready=$v ;;
      em_candidates) _em_candidates=$v ;; em_selected) _em_selected=$v ;;
      em_reason) _em_reason=$v ;; em_streak) _em_streak=$v ;;
      em_auto_streak) _auto_streak=$v ;; em_auto_applied) _auto_applied=$v ;;
      compat_ready) _compat_ready=$v ;; compat_candidates) _compat_candidates=$v ;; compat_selected) _compat_selected=$v ;;
      passive_elapsed_sec) _po_sec=$v ;; passive_samples) _po_n=$v ;;
      passive_recent_uw) _po_recent=$v ;; passive_age_sec) _po_age=$v ;;
      passive_state) _po_state=$v ;; passive_windows) _po_windows=$v ;;
      passive_system_uw) _po_uw=$v ;; passive_pair) _po_pair=$v ;;
      cpu_config_policy[0-9]|cpu_config_policy[1-2][0-9]|cpu_config_policy3[01])
        valid_dec "$v" 10 && _cpu_config="$_cpu_config${k#cpu_config_}:$v " ;;
      cpu_policy[0-9]|cpu_policy[1-2][0-9]|cpu_policy3[01])
        _cpu_data="${_cpu_data}${k#cpu_}=$v
" ;;
    esac
  done < "$RUN_DIR/status"
  local cpu_key cpu_data
  while IFS='=' read -r cpu_key cpu_data; do
    [ -n "$cpu_key" ] && add_cpu "$cpu_key" "$cpu_data"
  done <<EOF
$_cpu_data
EOF
  local boot='' seen_pid='' seen_start=''
  read -r boot < /proc/sys/kernel/random/boot_id || return 0
  if [ -r "$MODDIR/powerd.lock/pid" ]; then read -r seen_pid seen_start < "$MODDIR/powerd.lock/pid" || :; fi
  case "$_state:$_run_mode" in running:basic|running:advanced|running:smart|game:basic|game:advanced|game:smart) ;; *) return 0 ;; esac
  if [ "$_schema" = 2 ] && [ -n "$boot" ] && [ "$boot" = "$_writer_boot" ] &&
     [ "$_pid" = "$_writer_pid" ] && [ "$_start" = "$_writer_start" ] &&
     [ "$_pid" = "$seen_pid" ] && [ "$_start" = "$seen_start" ] &&
     valid_dec "$_sample_ms" 16 && [ "$_sample_ms" != 0 ] &&
     valid_dec "$_interval" 2 && [ "$_interval" -ge 1 ] && [ "$_interval" -le 60 ]; then
    _runtime=current
  fi
}

add_cpu() {
  local pol="$1" cur max target state extra
  case "$_cpu_seen" in *" $pol "*) return 0 ;; esac
  IFS=' ' read -r cur max target state extra <<EOF
$2
EOF
  [ -z "$extra" ] || return 0
  valid_dec "$cur" 10 || cur=0
  valid_dec "$max" 10 || max=0
  valid_dec "$target" 10 || target=0
  case "$state" in active|pending|yielded|floor|sufficient|unavailable|idle) ;; *) state=unavailable ;; esac
  local config=0 entry
  for entry in $_cpu_config; do
    case "$entry" in "$pol":*) config=${entry#*:} ;; esac
  done
  [ -z "$_cpu" ] || _cpu="$_cpu,"
  _cpu="$_cpu{\"pol\":\"$pol\",\"current_khz\":$cur,\"max_khz\":$max,\"target_khz\":$target,\"configured_khz\":$config,\"cap_state\":\"$state\"}"
  _cpu_seen="$_cpu_seen$pol "
}

# Waiting/stopped responses still convey capability and configuration, not a
# sample from another process. Start/stop races therefore cannot leak old data.
clear_runtime_sample() {
  _state=$_runtime _run_mode= _core_version= _sample_ms=0 _interval=0 _last=
  _fg= _fg_src= _game= _scene= _screen= _soc= _cpu=
  _smart_state= _smart_alpha= _smart_confidence= _smart_bucket=
  _em_mode= _em_ready= _em_candidates= _em_selected= _em_reason= _em_streak=
  _compat_ready= _compat_candidates= _compat_selected= _auto_streak= _auto_applied=
  _po_state= _po_windows= _po_uw= _po_pair= _po_sec= _po_n= _po_recent= _po_age=
  _smart_cpu= _smart_peak= _smart_gpu= _smart_soc= _smart_skin= _smart_learning= _smart_reduced=
  _smart_weighted= _smart_psi= _smart_ms=
  _walt_enabled= _walt_supported= _walt_reason=none _walt_n=0 _walt_state=$_runtime
  _gpu= _gpu_enabled= _gpu_pct= _gpu_supported= _gpu_current=0 _gpu_cap=0 _gpu_state=$_runtime
}

cmd_status() (
  local mode w g pct version version_code caps _scope=none _gpu_target=0 _target_hz=0
  local cfg
  cfg=$(read_status_config) || err '无法读取模块配置'
  IFS=' ' read -r mode w g pct <<EOF
$cfg
EOF
  read_runtime_sample
  if [ "$_runtime" != current ]; then
    clear_runtime_sample
    if [ "$_runtime:$mode" = stopped:off ]; then _run_mode=off; fi
  fi
  if [ -z "$_soc" ]; then
    _soc=$(getprop ro.soc.model 2>/dev/null)
    [ -n "$_soc" ] || _soc=$(getprop ro.board.platform 2>/dev/null)
  fi
  case "$_fg_src" in freqcap_accessibility|top_app_cpuset|freqcap_legacy) ;; *) _fg_src= ;; esac
  valid_pkg "$_fg" || { _fg=; _fg_src=; }
  valid_pkg "$_game" || _game=
  case "$_screen" in on|off) ;; *) _screen= ;; esac
  case "$_scene" in basic|interactive|static|game|blacklist|media|music|social|reading|navigation|camera|unknown) ;; *) _scene= ;; esac
  case "$_walt_state" in active|idle|unsupported|unavailable|disabled|yielded|pending|stopped) ;; *) _walt_state=pending ;; esac
  case "$_walt_reason" in none|scene_exempt|cpu_settling|cpu_external|cpu_floor|cpu_sufficient|governor|topology|node_io|no_cpu_cap|cpu_io|node_external|walt_sufficient) ;; *) _walt_reason=none ;; esac
  case "$_walt_n" in [0-8]) ;; *) _walt_n=0 ;; esac
  case "$_gpu_state" in active|idle|disabled|yielded|floor|pending|unavailable|unsupported|stopped) ;; *) _gpu_state=pending ;; esac
  case "$_smart_state" in inactive|waiting|deep_idle|light_idle|moderate|heavy|sustained|gaming|exempt) ;; *) _smart_state= ;; esac
  _smart_alpha=$(smart_number "$_smart_alpha" 4 1000)
  _smart_confidence=$(smart_number "$_smart_confidence" 4 1000)
  case "$_smart_bucket" in -1|[0-9]|10|11) ;; *) _smart_bucket=-1 ;; esac
  version_code=$(awk -F= '$1=="versionCode"{print $2;exit}' "$MODDIR/module.prop" 2>/dev/null)
  if [ -z "$_core_version" ]; then
    version=$("$MODDIR/bin/powerd" --version 2>/dev/null)
    _core_version=${version#ktu-}
  fi
  case "$_core_version" in *[!0-9.]*) _core_version= ;; esac
  if [ -z "$_walt_supported" ] || [ -z "$_gpu_supported" ]; then
    caps=$("$MODDIR/bin/powerd" --capabilities 2>/dev/null)
    case "$_walt_supported:$caps" in :*'"walt_supported":true'*) _walt_supported=1 ;; esac
    case "$_gpu_supported:$caps" in :*'"gpu_supported":true'*) _gpu_supported=1 ;; esac
  fi
  _walt_visible=false; [ "$_walt_supported" = 1 ] && _walt_visible=true
  _gpu_visible=false; [ "$_gpu_supported" = 1 ] && _gpu_visible=true
  _walt_requested=false; [ "$w" = 1 ] && _walt_requested=true
  _gpu_requested=false; [ "$g" = 1 ] && _gpu_requested=true
  if [ "$_walt_visible" = false ]; then
    _walt_state=unsupported _walt_reason=none _walt_n=0
  elif [ "$_runtime" = current ] && [ "$_walt_enabled" != "$w" ]; then
    _walt_state=pending _walt_reason=none
  fi
  if [ "$_gpu_visible" = false ]; then _gpu_state=unsupported
  elif [ "$_runtime" = current ] && { [ "$_gpu_enabled" != "$g" ] || { [ "$g" = 1 ] && [ "$_gpu_pct" != "$pct" ]; }; }; then _gpu_state=pending
  fi
  _paused=0; [ -f "$MODDIR/pause" ] && _paused=1
  valid_dec "$_last" 16 || _last=''
  case "$_gpu" in *[!a-zA-Z0-9\ .]*) _gpu= ;; esac
  printf '{"status_schema":2,"core_version":"%s","module_version_code":%s,"runtime_sample":"%s","state":"%s","alive":%d,"paused":%d,"pid":"%s","configured_mode":"%s","limit_mode":"%s",' \
    "$_core_version" "$(json_number "$version_code" 9)" "$_runtime" "$_state" "$_alive" "$_paused" "$_pid" "$(read_saved_mode "$mode")" "$_run_mode"
  printf '"sampled_at_boottime_ms":%s,"sample_interval_sec":%s,"last_seen":"%s","screen":"%s","scene":"%s","soc":"%s","fg":"%s","fg_src":"%s","game_pkg":"%s","engine":"bin",' \
    "$(json_number "$_sample_ms" 16)" "$(json_number "$_interval" 2)" "$_last" "$_screen" "$_scene" "$(jesc "$_soc")" "$_fg" "$_fg_src" "$_game"
  if [ "$_runtime" != current ]; then _scope=none; _gpu_target=0; _target_hz=0; fi
  case "$_scope" in app|global|scene|none) ;; *) _scope=none ;; esac
  if ! valid_dec "$_gpu_target" 3 || [ "$_gpu_target" -gt 100 ]; then _gpu_target=0; fi
  valid_dec "$_target_hz" 10 || _target_hz=0
  printf '"cap_scope":"%s","gpu_target_pct":%s,"gpu_target_hz":%s,' "$_scope" "$_gpu_target" "$_target_hz"
  case "$_em_mode" in off|observe|apply|compat|auto) ;; *) _em_mode= ;; esac
  case "$_em_reason" in off|screen|exempt|foreground|sampling|no_model|all_native|interval|power|sensor|thermal|load|warming|no_step|table|observe|selected|blocked|stabilizing|unconfirmed|verified) ;; *) _em_reason= ;; esac
  if [ "$_em_mode" != auto ]; then _auto_streak=; _auto_applied=; fi
  printf '"em_auto_streak":%s,"em_auto_applied":%s,' "$(smart_number "$_auto_streak" 1 3)" "$(smart_number "$_auto_applied" 1 8)"
  case "$_po_state" in off|guard|model|panel|meter|table|residency|boundary|drift|expired|warming|collecting|paired|unmatched) ;; *) _po_state= ;; esac
  if [ "$_em_mode" = off ] || [ -z "$_em_mode" ] || [ "$_po_state" = off ] || [ "$_po_state" = model ] || [ -z "$_po_state" ] ||
      ! valid_dec "$_po_age" 3 || [ "$_po_age" -gt 300 ] || ! valid_dec "$_po_recent" 8 ||
      [ "$_po_recent" -lt 100000 ] || [ "$_po_recent" -gt 20000000 ]; then _po_recent=; _po_age=; fi
  printf '"em_reason":"%s","em_streak":%s,"compat_ready":%s,"compat_candidates":%s,"compat_selected":%s,' \
    "$_em_reason" "$(smart_number "$_em_streak" 1 3)" "$(smart_number "$_compat_ready" 1 8)" \
    "$(smart_number "$_compat_candidates" 1 8)" "$(smart_number "$_compat_selected" 1 8)"
  printf '"passive_elapsed_sec":%s,"passive_samples":%s,"passive_recent_uw":%s,"passive_age_sec":%s,' \
    "$(smart_number "$_po_sec" 2 71)" "$(smart_number "$_po_n" 3 142)" \
    "$(smart_number "$_po_recent" 8 20000000)" "$(smart_number "$_po_age" 3 300)"
  local po_pair=null po_id lo hi lo_uw hi_uw more
  if [ "$_po_state" = paired ] && [ "$_po_windows" = 4 ]; then
    IFS=' ' read -r po_id lo hi lo_uw hi_uw more <<EOF
$_po_pair
EOF
    if [ -z "$more" ] && valid_dec "$po_id" 2 && [ "$po_id" -le 31 ] &&
       valid_dec "$lo" 8 && valid_dec "$hi" 8 && [ "$lo" -ge 10000 ] && [ "$lo" -lt "$hi" ] && [ "$hi" -le 10000000 ] &&
       valid_dec "$lo_uw" 8 && valid_dec "$hi_uw" 8 && [ "$lo_uw" -ge 100000 ] && [ "$hi_uw" -ge 100000 ] &&
       [ "$lo_uw" -le 20000000 ] && [ "$hi_uw" -le 20000000 ]; then
      po_pair="{\"policy\":$po_id,\"low_khz\":$lo,\"high_khz\":$hi,\"low_system_uw\":$lo_uw,\"high_system_uw\":$hi_uw}"
    fi
  fi
  if [ "$_po_state" = paired ] && [ "$po_pair" = null ]; then _po_state=; fi
  case "$_po_state" in collecting|unmatched|paired) ;; *) _po_uw= ;; esac
  [ -n "$_po_state" ] || _po_windows=
  printf '"passive_state":"%s","passive_windows":%s,"passive_system_uw":%s,"passive_pair":%s,' \
    "$_po_state" "$(smart_number "$_po_windows" 1 4)" "$(smart_number "$_po_uw" 8 20000000)" "$po_pair"
  printf '"em_mode":"%s","em_ready":%s,"em_candidates":%s,"em_selected":%s,' \
    "$_em_mode" "$(smart_number "$_em_ready" 1 8)" "$(smart_number "$_em_candidates" 1 8)" "$(smart_number "$_em_selected" 1 8)"
  # Notifications publish a fresh heartbeat, not a fresh CPU interval.
  if [ "$_run_mode" != smart ] || ! valid_dec "$_smart_ms" 16 || [ "$_smart_ms" = 0 ] ||
     [ "$_smart_ms" -gt "$_sample_ms" ]; then _smart_ms=0; _smart_weighted=; _smart_psi=; fi
  printf '"smart_cpu_weighted_pct":%s,"smart_cpu_psi_pct":%s,"smart_sample_ms":%s,' \
    "$(smart_number "$_smart_weighted" 3 100)" "$(smart_number "$_smart_psi" 3 100)" "$_smart_ms"
  printf '"smart_cpu_pct":%s,"smart_cpu_peak_pct":%s,"smart_gpu_pct":%s,"smart_soc_mc":%s,"smart_skin_mc":%s,"smart_learning":%s,"smart_reduced_policies":%s,' \
    "$(smart_number "$_smart_cpu" 3 100)" "$(smart_number "$_smart_peak" 3 100)" "$(smart_number "$_smart_gpu" 3 100)" \
    "$(smart_number "$_smart_soc" 6 140000)" "$(smart_number "$_smart_skin" 6 140000)" \
    "$(smart_number "$_smart_learning" 1 1)" "$(smart_number "$_smart_reduced" 1 8)"
  printf '"walt_supported":%s,"walt_requested":%s,"walt_state":"%s","walt_reason":"%s","walt_active_clusters":%s,"gpu_supported":%s,"gpu_requested":%s,"gpu_state":"%s","gpu_result":"%s","gpu_current_hz":%s,"gpu_cap_hz":%s,"smart_state":"%s","smart_alpha":%s,"smart_confidence":%s,"smart_bucket":%s,"cpu":[%s]}\n' \
    "$_walt_visible" "$_walt_requested" "$_walt_state" "$_walt_reason" "$_walt_n" "$_gpu_visible" "$_gpu_requested" "$_gpu_state" "$_gpu" \
    "$(json_number "$_gpu_current" 12)" "$(json_number "$_gpu_cap" 12)" "$_smart_state" \
    "$_smart_alpha" "$_smart_confidence" "$_smart_bucket" "$_cpu"
)

cmd_mode_get() (
  local configured scene switching=0
  configured=$(_mode_read)
  read_runtime_sample
  if [ "$_runtime" != current ]; then
    _run_mode=
    if [ "$_runtime:$configured" = stopped:off ]; then _run_mode=off; fi
  fi
  [ "$configured" = "$_run_mode" ] || switching=1
  scene=$(_conf_read SCENE_ENABLED); [ "$scene" = 1 ] || scene=0
  printf '{"mode":"%s","configured_mode":"%s","scene":%d,"alive":%d,"switching":%d}\n' \
    "$_run_mode" "$configured" "$scene" "$_alive" "$switching"
)
