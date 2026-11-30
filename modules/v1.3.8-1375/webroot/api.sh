#!/system/bin/sh
# api.sh — 自适配动态限频 WebUI 后端
# 由 WebUI 经 kernelsu.exec 以 root 身份调用：api.sh <cmd> [args...]
# 约定：成功输出数据（JSON / 纯文本 / TSV），失败输出 "ERR: 原因" 到 stderr 并 exit 1

# 路径解析：支持绝对路径、相对路径（sh api.sh / cd webroot && sh api.sh）
_self=$0
case "$_self" in */*) ;; *) _self="$PWD/$_self" ;; esac
MODDIR=$(cd "$(dirname "$_self")" 2>/dev/null && pwd)
[ -n "$MODDIR" ] || MODDIR=${0%/*}
MODDIR=${MODDIR%/webroot}
CONF="$MODDIR/powerd.conf"
GAMES="$MODDIR/games.txt"
RUN_DIR="$MODDIR/run"
CR=$(printf '\r')
LOG_FILE="$MODDIR/powerd.log"

# 只认本模块的守护进程：cmdline 必须含 <模块>/bin/powerd 且带 --daemon/--restart。
# 不能用 pidof powerd：系统里任何同名进程都会被误判成守护（状态误报，重启时甚至误杀）。
_pd_pid_by_cmdline() {
  local p c
  for p in /proc/[0-9]*; do
    [ -r "$p/cmdline" ] || continue
    c=$(tr '\0' ' ' < "$p/cmdline" 2>/dev/null)
    case "$c" in
      *"$MODDIR/bin/powerd"*--daemon*|*"$MODDIR/bin/powerd"*--restart*)
        printf '%s' "${p#/proc/}"; return 0 ;;
    esac
  done
  return 1
}

# ---- status 快速路径：在解析全部函数前直接返回，避免每次轮询付出整脚本解析开销 ----
if [ "$1" = "status" ]; then
  mkdir -p "$RUN_DIR" 2>/dev/null; : > "$RUN_DIR/ui_seen" 2>/dev/null
  _st=""; read -r _st < "$MODDIR/state" 2>/dev/null; [ -n "$_st" ] || _st=unknown
  _pid=""; _pst=""; [ -f "$MODDIR/powerd.lock/pid" ] && read -r _pid _pst < "$MODDIR/powerd.lock/pid" 2>/dev/null
  _alive=0
  case "$_pid" in
    ''|*[!0-9]*) _pid="" ;;
    *)
      # 与 _daemon_alive 同口径：lock 里有 starttime（$22 字段）就复核一次。
      # 只看 /proc/<pid> 存在会把「PID 已被别的进程复用」误判成守护在跑，
      # 导致顶部徽章显示「工作中」而模式卡片显示「未运行」自相矛盾。
      if [ -d "/proc/$_pid" ]; then
        if [ -z "$_pst" ] || [ "$(awk '{print $22}' "/proc/$_pid/stat" 2>/dev/null)" = "$_pst" ]; then
          _alive=1
        fi
      fi
      ;;
  esac
  # 兜底一：lock 的 pid 不在了（模块热更新清了目录 / PID 被复用 / 上次 lock 写失败），
  # 但守护其实还在跑。只认 lock 会把「在跑」误报成「未运行」。
  if [ "$_alive" = 0 ]; then
    _p2=$(_pd_pid_by_cmdline)
    case "$_p2" in
      ''|*[!0-9]*) ;;
      *) _pid="$_p2"; _alive=1 ;;
    esac
  fi
  # 兜底二：hidepid=invisible / 非 root 调用方看不到 /proc/<pid> 时，用 run/status 心跳：
  # 守护每轮 tick 都会重写它，mtime 在 3 个采样周期内说明还活着。
  if [ "$_alive" = 0 ] && [ -f "$RUN_DIR/status" ]; then
    _mt=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$_mt" in ''|*[!0-9]*) _mt=0 ;; esac
    _iv=$(sed -n 's/^INTERVAL=//p' "$CONF" 2>/dev/null | tr -d ' \r' | tail -1)
    case "$_iv" in ''|*[!0-9]*) _iv=3 ;; esac
    _win=$(( _iv * 3 )); [ "$_win" -lt 15 ] && _win=15
    if [ "$_mt" -gt 0 ] && [ $(( $(date +%s) - _mt )) -le "$_win" ]; then _alive=1; fi
  fi
  # 自愈：确认在跑但 lock 丢了，就把 lock 补回去，让后续判定与重启流程一致
  if [ "$_alive" = 1 ] && [ -n "$_pid" ] && [ ! -f "$MODDIR/powerd.lock/pid" ]; then
    mkdir -p "$MODDIR/powerd.lock" 2>/dev/null
    _st2=$(awk '{print $22}' "/proc/$_pid/stat" 2>/dev/null)
    [ -n "$_st2" ] && printf '%s %s\n' "$_pid" "$_st2" > "$MODDIR/powerd.lock/pid" 2>/dev/null
  fi
  _paused=0; [ -f "$MODDIR/pause" ] && _paused=1
  _game=""; _gpu=""; _last=""; _screen=""; _scene=""; _soc=""; _eng=""
  _fg=""; _lm=""; _am=""; _bp=""; _util=""; _fps=""; _ml=""; _tk=""
  if [ -f "$RUN_DIR/status" ]; then
    while IFS='=' read -r _k _v; do
      case "$_k" in
        game_pkg) _game="$_v" ;;
        gpu_result) _gpu="$_v" ;;
        last_seen) _last="$_v" ;;
        screen) _screen="$_v" ;;
        scene) _scene="$_v" ;;
        soc) _soc="$_v" ;;
        engine) _eng="$_v" ;;
        fg) _fg="$_v" ;;
        limit_mode) _lm="$_v" ;;
        aux_mode) _am="$_v" ;;
        band_pct) _bp="$_v" ;;
        util) _util="$_v" ;;
        fps) _fps="$_v" ;;
        min_lock) _ml="$_v" ;;
        takeover) _tk="$_v" ;;
      esac
    done < "$RUN_DIR/status"
  fi
  # 数据年龄（智能监控用）：run/status 的 mtime 比 last_seen 更可靠（引擎每轮重写）
  _age=-1
  if [ -f "$RUN_DIR/status" ]; then
    _mt2=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$_mt2" in ''|*[!0-9]*) _mt2=0 ;; esac
    if [ "$_mt2" -gt 0 ]; then _age=$(( $(date +%s) - _mt2 )); [ "$_age" -lt 0 ] && _age=0; fi
  fi
  # 引擎没发布扩展字段（旧版本 / 脚本引擎）时回落配置值，别让前端显示空白
  case "$_lm" in scene|basic|advanced|off) ;; *) _lm=$(sed -n 's/^LIMIT_MODE=//p' "$CONF" 2>/dev/null | tr -d ' 
' | tail -1) ;; esac
  case "$_lm" in scene|basic|advanced|off) ;; *) _lm=basic ;; esac
  case "$_am" in scene|step) ;; *) _am=scene ;; esac
  case "$_tk" in 0|1) ;; *) _tk=0 ;; esac
  if [ -z "$_soc" ]; then
    _soc=$(getprop ro.soc.model 2>/dev/null)
    [ -z "$_soc" ] && _soc=$(getprop ro.board.platform 2>/dev/null)
  fi
  # engine：run/status 里的实际引擎；没有时回落配置值（未运行时也能显示要跑哪个）
  case "$_eng" in bin) ;; *) _eng=bin ;; esac
  case "$_eng" in sh|shell) _eng=sh ;; *) _eng=bin ;; esac
  printf '{"state":"%s","alive":%d,"paused":%d,"pid":"%s","game_pkg":"%s","gpu_result":"%s","last_seen":"%s","screen":"%s","scene":"%s","soc":"%s","engine":"%s","age_s":%d,"limit_mode":"%s","aux_mode":"%s","band_pct":"%s","fg":"%s","fps":"%s","util":"%s","min_lock":"%s","takeover":"%s"}\n' \
    "$_st" "$_alive" "$_paused" "$_pid" "$_game" "$_gpu" "$_last" "$_screen" "$_scene" "$_soc" "$_eng" \
    "$_age" "$_lm" "$_am" "$_bp" "$_fg" "$_fps" "$_util" "$_ml" "$_tk"
  exit 0
fi

err() {
  # 前端只读 stdout 判 "ERR:"（ksu.exec 的 stderr 常被丢弃），故错误双写
  echo "ERR: $1"
  echo "ERR: $1" >&2
  exit 1
}

# 调用方校验：WebUI 经 ksu.exec 以 root 调用；若 webroot 被挂到本地 HTTP
# 就成了无鉴权 root 接口，故拒绝非 root 调用方（HTTP 场景下是 app uid）。
require_root() {
  local uid
  uid=$(id -u 2>/dev/null)
  case "$uid" in ''|*[!0-9]*) uid=$(awk '/^Uid:/{print $2}' /proc/self/status 2>/dev/null) ;; esac
  case "$uid" in
    0) return 0 ;;
    '') # 取不到 uid：不阻断（避免误伤），仅记录
        printf '%s WARN require_root: 无法确认 uid\n' "$(date +%H:%M:%S)" >> "$RUN_DIR/api.log" 2>/dev/null
        return 0 ;;
    *) err "拒绝：需要 root 调用（当前 uid=$uid）" ;;
  esac
}

# ---- 配置读取：白名单 KEY=VALUE 解析，绝不 source ----
# 旧版用 sed 取值（引号残留）并在 cmd_clusters 里 ( . "$CONF" ) 执行配置 → 配置注入。
_conf_read() {
  # 输出指定 key 的第一个有效值（已去引号/注释），未命中输出空
  local want="$1" line key val result=""
  [ -f "$CONF" ] || return 0
  while IFS= read -r line || [ -n "$line" ]; do
    line=${line%$CR}
    case "$line" in ''|'#'*) continue ;; esac
    case "$line" in *=*) ;; *) continue ;; esac
    key=${line%%=*}
    [ "$key" = "$want" ] || continue
    val=${line#*=}
    case "$val" in
      \"*\") val=${val#\"}; val=${val%\"} ;;
      *) case "$val" in *" #"*) val=${val%% \#*} ;; esac ;;
    esac
    result=$val
  done < "$CONF"
  printf '%s' "$result"
}

# LOG_FILE 只允许落在模块目录内（防任意文件读 / 任意文件截断）
_conf_log_file() {
  local v
  v=$(_conf_read LOG_FILE)
  case "$v" in
    "$MODDIR"/*)
      case "$v" in *..*|*[!A-Za-z0-9._/-]*) v="" ;; esac
      ;;
    *) v="" ;;
  esac
  [ -n "$v" ] && printf '%s' "$v" || printf '%s' "$MODDIR/powerd.log"
}

# 调用日志：WebUI 出问题时可据此判断请求到底有没有到 shell、返回码是多少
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
  printf '%s' "$1" | sed 's/\\/\\\\/g; s/"/\\"/g' | tr '\n\t' '  '
}

valid_pkg() {
  case "$1" in ''|*[!a-zA-Z0-9._]*) return 1 ;; esac
  return 0
}

# 从单包 dumpsys/pm dump 里提取应用名称
get_label() {
  local p="$1" line lab
  # 单包 dump 在低端机上可达数秒，WebUI 15~20s 超时后脚本仍在跑（重试叠加），必须限时
  line=$(timeout 8 dumpsys package "$p" 2>/dev/null | grep -m1 -i 'application-label')
  if [ -z "$line" ]; then
    line=$(timeout 8 pm dump "$p" 2>/dev/null | grep -m1 -i 'application-label')
  fi
  lab=$(printf '%s' "$line" | sed "s/.*application-label['\" :=]*//" | sed "s/^['\"]//; s/['\"]\$//")
  [ -z "$lab" ] && lab="$p"
  printf '%s' "$lab" | tr -d '\t\n\r' | cut -c1-60
}

# 探测 CPU 簇分级与 GPU（供 WebUI 按实际架构显示/隐藏）
# 分级同 powerd.sh（档位数 n：1→big；2→big+little；3→+mid；>=4→+mid2）
# 输出 {"cpu":[{"key":"big","max":4326000}...],"gpu":{"max":940}|null}
# cpu.max 单位 kHz，gpu.max 单位 MHz；探测不到为 null/空数组
# cpufreq_table_json: 取 hardware max 等于 $2 的 policy 的可用频点，输出 kHz JSON 数组
cpufreq_table_json() {
  local base="$1" want="$2" p x pol tbl out=""
  for p in "$base"/policy*/cpuinfo_max_freq; do
    [ -f "$p" ] || continue
    x=$(cat "$p" 2>/dev/null)
    [ "$x" = "$want" ] || continue
    pol=${p%/cpuinfo_max_freq}
    tbl="$pol/scaling_available_frequencies"
    if [ -r "$tbl" ]; then
      out=$(tr ' ' '\n' < "$tbl" 2>/dev/null | grep -E '^[0-9]+$' | sort -n | tr '\n' ',')
      out=${out%,}
    fi
    break
  done
  printf '[%s]' "$out"
}

cmd_clusters() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq
  local p pol maxf f cpus tier key pct n=0 maxes="" cpu_json="" idx=0
  local BIG LITTLE MID MID2
  BIG=$(_conf_read CPU_PCT_BIG); [ -n "$BIG" ] || BIG=55
  LITTLE=$(_conf_read CPU_PCT_LITTLE); [ -n "$LITTLE" ] || LITTLE=60
  MID=$(_conf_read CPU_PCT_MID); [ -n "$MID" ] || MID=48
  MID2=$(_conf_read CPU_PCT_MID2); [ -n "$MID2" ] || MID2=50

  for p in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -f "$p" ] || continue
    maxf=$(cat "$p" 2>/dev/null)
    case "$maxf" in ''|*[!0-9]*) continue ;; esac
    maxes="$maxes $maxf"
  done
  maxes=$(printf '%s\n' $maxes | sort -nu | tr '\n' ' ')
  for f in $maxes; do n=$((n+1)); done

  for p in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -f "$p" ] || continue
    pol=${p%/cpuinfo_max_freq}; pol=${pol##*/}
    maxf=$(cat "$p" 2>/dev/null)
    case "$maxf" in ''|*[!0-9]*) continue ;; esac
    tier=0
    for f in $maxes; do [ "$f" = "$maxf" ] && break; tier=$((tier+1)); done
    key=mid; pct=$MID
    if [ "$tier" -eq $((n-1)) ]; then
      key=big; pct=$BIG
    elif [ "$tier" -eq 0 ]; then
      key=little; pct=$LITTLE
    elif [ "$n" -ge 4 ] && [ "$tier" -eq $((n-2)) ]; then
      key=mid2; pct=$MID2
    fi
    cpus=$(cat "$CPUFREQ/$pol/affected_cpus" 2>/dev/null | tr -s ' ' ' ')
    cpus=$(printf '%s' "$cpus" | awk '{split($0,a," "); if(length(a)<1){print ""; exit} s=""; st=a[1]; pv=a[1]; for(i=2;i<=length(a);i++){ if(a[i]==pv+1){pv=a[i]; continue} s=s (s?",":"") (st==pv?st:st"-"pv); st=a[i]; pv=a[i]} s=s (s?",":"") (st==pv?st:st"-"pv); print s}')
    idx=$((idx+1))
    [ -n "$cpu_json" ] && cpu_json="$cpu_json,"
    cpu_json="$cpu_json{\"pol\":\"$pol\",\"idx\":$idx,\"key\":\"$key\",\"cpus\":\"$cpus\",\"pct\":$pct,\"max\":$maxf,\"freqs\":$(cpufreq_table_json "$CPUFREQ" "$maxf")}"
  done
  cpu_json="[$cpu_json]"

  local gpu_json="null" node v mhz
  for node in \
    /sys/class/devfreq/3d00000.qcom,kgsl-3d0/max_freq \
    /sys/class/devfreq/5000000.qcom,kgsl-3d0/max_freq \
    /sys/class/devfreq/2c00000.qcom,kgsl-3d0/max_freq \
    /sys/class/kgsl/kgsl-3d0/devfreq/max_freq \
    /sys/class/kgsl/kgsl-3d0/max_gpuclk \
    /sys/class/kgsl/kgsl-3d0/max_clock_mhz \
    /sys/class/devfreq/13000000.mali/max_freq \
    /sys/class/devfreq/mtk-mali/max_freq \
    /sys/class/devfreq/mali0/max_freq \
    /sys/class/devfreq/gpufreq/max_freq \
    /sys/class/misc/mali0/device/devfreq/max_freq \
    /sys/devices/platform/soc/13000000.mali/devfreq/max_freq \
    /sys/devices/platform/13000000.mali/devfreq/max_freq \
    /sys/class/devfreq/48000000.mali/max_freq \
    /sys/kernel/gpu/gpu_max_clock; do
    [ -f "$node" ] || continue
    v=$(cat "$node" 2>/dev/null)
    case "$v" in ''|*[!0-9]*) continue ;; esac
    if [ "$v" -ge 100000000 ]; then mhz=$((v/1000000))
    elif [ "$v" -ge 100000 ]; then mhz=$((v/1000))
    else mhz=$v
    fi
    break
  done
  if [ -n "$mhz" ]; then
    # GPU 频率表（Hz）：与 powerd.sh detect_gpu 一致的归一化，用于前端做同样的向下吸附
    # 注意：mksh 算术为 32 位有符号整型，Hz 级乘法必须用 awk 以防溢出
    local gnode gvals gfreqs_json="[]" is_mhz=0 _mx
    for gnode in \
      /sys/class/kgsl/kgsl-3d0/gpu_available_frequencies \
      /sys/class/devfreq/3d00000.qcom,kgsl-3d0/available_frequencies \
      /sys/class/devfreq/5000000.qcom,kgsl-3d0/available_frequencies \
      /sys/class/devfreq/2c00000.qcom,kgsl-3d0/available_frequencies \
      /sys/class/kgsl/kgsl-3d0/devfreq/available_frequencies \
      /sys/class/devfreq/48000000.mali/available_frequencies \
      /sys/class/devfreq/13000000.mali/available_frequencies \
      /sys/class/devfreq/mtk-mali/available_frequencies \
      /sys/class/devfreq/gpufreq/available_frequencies \
      /sys/class/devfreq/mali0/available_frequencies \
      /sys/class/misc/mali0/device/devfreq/available_frequencies \
      /sys/devices/platform/soc/13000000.mali/devfreq/available_frequencies \
      /sys/devices/platform/13000000.mali/devfreq/available_frequencies \
      /sys/class/devfreq/3d00000.qcom,kgsl-3d0/freq_table_mhz \
      /sys/class/devfreq/5000000.qcom,kgsl-3d0/freq_table_mhz \
      /sys/class/kgsl/kgsl-3d0/freq_table_mhz; do
      [ -f "$gnode" ] || continue
      gvals=$(tr ' ' '\n' < "$gnode" 2>/dev/null | grep -E '^[0-9]+$')
      [ -n "$gvals" ] || continue
      case "$gnode" in *freq_table_mhz) is_mhz=1 ;; *) is_mhz=0 ;; esac
      if [ "$is_mhz" = "1" ]; then
        gvals=$(printf '%s\n' $gvals | awk '{printf "%.0f\n", $1 * 1000000}')
      else
        _mx=$(printf '%s\n' $gvals | sort -rn | head -1)
        if [ -n "$_mx" ] && [ "$_mx" -lt 10000 ]; then
          gvals=$(printf '%s\n' $gvals | awk '{printf "%.0f\n", $1 * 1000000}')
        elif [ -n "$_mx" ] && [ "$_mx" -lt 10000000 ]; then
          gvals=$(printf '%s\n' $gvals | awk '{printf "%.0f\n", $1 * 1000}')
        fi
      fi
      gvals=$(printf '%s\n' $gvals | grep -E '^[0-9]+$' | sort -n | tr '\n' ',')
      gfreqs_json="[${gvals%,}]"
      break
    done
    local max_hz table_max=""
    if [ "$gfreqs_json" != "[]" ]; then
      max_hz=$(printf '%s' "$gfreqs_json" | tr ',[]' '\n\n\n' | grep -E '^[0-9]+$' | sort -rn | head -1)
      table_max=$max_hz
    else
      max_hz=$(awk -v m="$mhz" 'BEGIN{printf "%.0f", m * 1000000}')
    fi
    # HW_GPU_MAX 需在实测表最大值的 80%~120% 内才采用（同 validate_hw_gpu_max）
    local max_src="hw" conf_gpu_max=""
    if [ -n "$table_max" ]; then
      # 机型表内置（同 powerd.sh soc_hw_caps），conf 的 HW_GPU_MAX 优先。
      # 旧版在此 ( . "$CONF" ) 执行配置 → 配置注入第二处入口。
      local _soc hw_caps="" hw_gpu=""
      _soc=$(getprop ro.soc.model 2>/dev/null | tr 'A-Z' 'a-z')
      [ -n "$_soc" ] || _soc=$(getprop ro.board.platform 2>/dev/null | tr 'A-Z' 'a-z')
      case "$_soc" in
        sm8850|sm8850p) hw_caps="policy0:3628800 policy6:4608000"; hw_gpu=1200000000 ;;
        sm8750|sm8750p) hw_caps="policy0:3532800 policy6:4320000"; hw_gpu=1200000000 ;;
        sm8845|sm8845p) hw_caps="policy0:3321600 policy6:3436800"; hw_gpu=900000000 ;;
        sm8650|sm8650p) hw_caps="policy0:2265600 policy2:3187200 policy5:2956800 policy7:3302400"; hw_gpu=900000000 ;;
        sm8550|sm8550p) hw_caps="policy0:2016000 policy6:2707200"; hw_gpu=680000000 ;;
        sm7675|sm7675p) hw_caps="policy0:1900800 policy6:2611200"; hw_gpu=660000000 ;;
        mt6991*)        hw_caps="policy0:2400000 policy4:3300000 policy7:3730000"; hw_gpu=1508000000 ;;
        mt6989*)        hw_caps="policy0:2000000 policy4:2850000 policy7:3250000"; hw_gpu=1300000000 ;;
      esac
      conf_gpu_max=$(_conf_read HW_GPU_MAX)
      case "$conf_gpu_max" in ''|*[!0-9]*) conf_gpu_max=$hw_gpu ;; esac
      case "$conf_gpu_max" in ''|*[!0-9]*) conf_gpu_max="" ;; esac
      if [ -n "$conf_gpu_max" ]; then
        local hi lo
        hi=$(awk -v t="$table_max" 'BEGIN{printf "%.0f", t*120/100}')
        lo=$(awk -v t="$table_max" 'BEGIN{printf "%.0f", t*80/100}')
        if [ "$conf_gpu_max" -le "$hi" ] && [ "$conf_gpu_max" -ge "$lo" ]; then
          max_hz=$conf_gpu_max
          max_src="conf"
        fi
      fi
    fi
    gpu_json="{\"max_hz\":$max_hz,\"freqs_hz\":$gfreqs_json,\"max_src\":\"$max_src\"}"
  fi
  printf '{"cpu":%s,"gpu":%s}\n' "$cpu_json" "$gpu_json"
}

cmd_ping() { echo OK; }

cmd_status() {
  local state="" pid="" alive=0 paused=0 game_pkg="" gpu="" last="" screen="" scene="" soc="" eng="" k v pst="" cur=""
  local fg2="" lm2="" am2="" bp2="" util2="" fps2="" ml2="" tk2="" age2=-1 _mt3=""
  read -r state < "$MODDIR/state" 2>/dev/null
  [ -z "$state" ] && state=unknown
  # lock 是 "pid starttime" 两个字段：只取首字段，再用 starttime 复核（防 PID 复用误判）
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid pst < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$pid" in
    ''|*[!0-9]*) pid="" ;;
    *)
      if [ -d "/proc/$pid" ]; then
        if [ -n "$pst" ]; then
          cur=$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)
          [ -n "$cur" ] && [ "$cur" = "$pst" ] && alive=1
        else
          alive=1   # 旧格式 lock（仅 pid）
        fi
      fi
      ;;
  esac
  [ -f "$MODDIR/pause" ] && paused=1
  # 一次 while read 取全部字段（status 每 2~5s 被轮询，旧的 6 次 fork 太重）
  if [ -f "$RUN_DIR/status" ]; then
    while IFS='=' read -r k v; do
      case "$k" in
        game_pkg)   game_pkg="$v" ;;
        gpu_result) gpu="$v" ;;
        last_seen)  last="$v" ;;
        screen)     screen="$v" ;;
        scene)      scene="$v" ;;
        soc)        soc="$v" ;;
        engine)     eng="$v" ;;
        fg)         fg2="$v" ;;
        limit_mode) lm2="$v" ;;
        aux_mode)   am2="$v" ;;
        band_pct)   bp2="$v" ;;
        util)       util2="$v" ;;
        fps)        fps2="$v" ;;
        min_lock)   ml2="$v" ;;
        takeover)   tk2="$v" ;;
      esac
    done < "$RUN_DIR/status"
    _mt3=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$_mt3" in ''|*[!0-9]*) _mt3=0 ;; esac
    if [ "$_mt3" -gt 0 ]; then age2=$(( $(date +%s) - _mt3 )); [ "$age2" -lt 0 ] && age2=0; fi
  fi
  case "$lm2" in scene|basic|advanced|off) ;; *) lm2=$(_conf_read LIMIT_MODE); [ -n "$lm2" ] || lm2=basic ;; esac
  case "$am2" in scene|step) ;; *) am2=scene ;; esac
  case "$tk2" in 0|1) ;; *) tk2=0 ;; esac
  case "$age2" in ''|*[!0-9]*) age2=-1 ;; esac
  if [ -z "$soc" ]; then
    soc=$(getprop ro.soc.model 2>/dev/null)
    [ -z "$soc" ] && soc=$(getprop ro.board.platform 2>/dev/null)
  fi
  case "$eng" in bin) ;; *) eng=bin ;; esac
  case "$eng" in sh|shell) eng=sh ;; *) eng=bin ;; esac
  printf '{"state":"%s","alive":%d,"paused":%d,"pid":"%s","game_pkg":"%s","gpu_result":"%s","last_seen":"%s","screen":"%s","scene":"%s","soc":"%s","engine":"%s","age_s":%d,"limit_mode":"%s","aux_mode":"%s","band_pct":"%s","fg":"%s","fps":"%s","util":"%s","min_lock":"%s","takeover":"%s"}\n' \
    "$(jesc "$state")" "$alive" "$paused" "$(jesc "$pid")" "$(jesc "$game_pkg")" \
    "$(jesc "$gpu")" "$(jesc "$last")" "$(jesc "$screen")" "$(jesc "$scene")" "$(jesc "$soc")" \
    "$(jesc "$eng")" "$age2" "$(jesc "$lm2")" "$(jesc "$am2")" "$(jesc "$bp2")" "$(jesc "$fg2")" \
    "$(jesc "$fps2")" "$(jesc "$util2")" "$(jesc "$ml2")" "$(jesc "$tk2")"
}

cmd_log() {
  local n="$1" lf
  case "$n" in ''|*[!0-9]*) n=200 ;; esac
  [ "$n" -gt 1000 ] && n=1000
  # 纵深防御：即便 conf 被改成模块目录外的路径，这里也不会读（任意文件读）
  lf=$(_conf_log_file)
  [ -f "$lf" ] || lf="$MODDIR/powerd.log"
  [ -f "$lf" ] || return 0
  timeout 5 tail -n "$n" "$lf" 2>/dev/null
  return 0
}

# ── 智能监控 / 事件流（M1）────────────────────────────────────────────────
# 设计约束：整页刷新只付 stat + date + 2 个 awk（共 4 次 fork）。
# 逐键 conf_get / 逐节点 cat 会让 WebView 每 2 秒 fork 十几个进程，机器明显发烫。
_monitor_events() {   # $1=日志 $2=条数 $3=1 输出 JSON 数组
  local _lf="$1" _max="$2" _json="$3"
  case "$_max" in ''|*[!0-9]*) _max=10 ;; esac
  [ "$_max" -gt 200 ] && _max=200
  case "$_json" in 1) _json=1 ;; *) _json=0 ;; esac
  [ -f "$_lf" ] || return 0
  awk -v max="$_max" -v as_json="$_json" '
    BEGIN { mx = max + 0; if (mx <= 0) mx = 10 }
    function esc(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); gsub(/\t/, " ", s); return s }
    /自适应甜点|频率接管|AUX 动态下限|SoC 基线|关键簇|已还原|前台应用|接管|FAS / {
      buf[n % mx] = $0; n++
    }
    END {
      start = (n > mx) ? n - mx : 0
      if (as_json + 0 == 1) printf "["
      for (i = start; i < n; i++) {
        if (as_json + 0 == 1) printf "%s\"%s\"", (i > start ? "," : ""), esc(buf[i % mx])
        else print buf[i % mx]
      }
      if (as_json + 0 == 1) printf "]\n"
    }
  ' "$_lf" 2>/dev/null
}

# 数值兜底：空值/非数字一律输出 0（前端据此显示 —，而不是 0 假装有数据）
_numz() { case "$1" in ''|*[!0-9.]*) printf '0' ;; *) printf '%s' "$1" ;; esac; }

cmd_monitor() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq
  local state=unknown alive=0 eng=bin fg="" game="" soc="" screen=on
  local lm="" am="" bp="" util="" fps="" ct="" bt="" mlock="" tk=""
  local age=-1 mt=0 now=0 k v lf ev="[]" cpu_json="[]" gmax=0 gcur=0 gv=""
  # lp/lu/ld 留空：空 = band_learned.conf 还没生成，下面用 status 的 band_pct 兜底
  local lp="" lu="" ld="" sysl=0
  mkdir -p "$RUN_DIR" 2>/dev/null
  now=$(date +%s)
  case "$now" in ''|*[!0-9]*) now=0 ;; esac
  _daemon_alive >/dev/null 2>&1 && alive=1
  if [ -f "$RUN_DIR/status" ]; then
    while IFS='=' read -r k v; do
      case "$k" in
        state) state="$v" ;;
        engine) eng="$v" ;;
        fg) fg="$v" ;;
        game_pkg) game="$v" ;;
        soc) soc="$v" ;;
        screen) screen="$v" ;;
        limit_mode) lm="$v" ;;
        aux_mode) am="$v" ;;
        band_pct) bp="$v" ;;
        util) util="$v" ;;
        fps) fps="$v" ;;
        cpu_temp) ct="$v" ;;
        batt_temp) bt="$v" ;;
        min_lock) mlock="$v" ;;
        takeover) tk="$v" ;;
      esac
    done < "$RUN_DIR/status"
    mt=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) mt=0 ;; esac
    if [ "$mt" -gt 0 ]; then age=$(( now - mt )); [ "$age" -lt 0 ] && age=0; fi
  fi
  case "$soc" in ''|*[!A-Za-z0-9_.-]*)
    soc=$(getprop ro.soc.model 2>/dev/null)
    [ -z "$soc" ] && soc=$(getprop ro.board.platform 2>/dev/null)
    ;; esac
  case "$eng" in sh|shell) eng=sh ;; *) eng=bin ;; esac
  case "$lm" in scene|basic|advanced|off) ;; *) lm=$(_conf_read LIMIT_MODE) ;; esac
  [ -n "$lm" ] || lm=basic
  case "$am" in scene|step) ;; *) am=scene ;; esac
  case "$tk" in 0|1) ;; *) tk=0 ;; esac

  # CPU 簇：一次 awk 读 5 个节点 × 每个 policy（不在 shell 里逐节点 cat）
  local args="" d pol
  for d in "$CPUFREQ"/policy*; do
    [ -d "$d" ] || continue
    pol=$d/scaling_cur_freq;  [ -r "$pol" ] && args="$args $pol"
    pol=$d/scaling_min_freq;  [ -r "$pol" ] && args="$args $pol"
    pol=$d/scaling_max_freq;  [ -r "$pol" ] && args="$args $pol"
    pol=$d/cpuinfo_max_freq;  [ -r "$pol" ] && args="$args $pol"
    pol=$d/affected_cpus;     [ -r "$pol" ] && args="$args $pol"
  done
  if [ -n "$args" ]; then
    cpu_json=$(awk '
      function jesc(s) { gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s); return s }
      {
        b = FILENAME; sub(/^.*\//, "", b)
        d = FILENAME; sub(/\/[^\/]*$/, "", d); pol = d; sub(/^.*\//, "", pol)
        if (!(pol in seen)) { seen[pol] = 1; ord[++n] = pol }
        if (b == "scaling_cur_freq") cur[pol] = $1 + 0
        else if (b == "scaling_min_freq") mn[pol] = $1 + 0
        else if (b == "scaling_max_freq") mx[pol] = $1 + 0
        else if (b == "cpuinfo_max_freq") hw[pol] = $1 + 0
        else if (b == "affected_cpus") {
          cnt = split($0, A, /[ \t]+/); out = ""; st = A[1] + 0; pv = st
          for (i = 2; i <= cnt; i++) {
            ai = A[i] + 0
            if (ai == pv + 1) { pv = ai; continue }
            out = out (out == "" ? "" : ",") (st == pv ? st : st "-" pv); st = ai; pv = ai
          }
          if (cnt >= 1) out = out (out == "" ? "" : ",") (st == pv ? st : st "-" pv)
          cpus[pol] = out
        }
      }
      END {
        m = 0
        for (i = 1; i <= n; i++) { kk = hw[ord[i]]; if (!(kk in hs_seen)) { hs_seen[kk] = 1; hs[++m] = kk } }
        for (i = 2; i <= m; i++) { x = hs[i]; j = i - 1; while (j >= 1 && hs[j] > x) { hs[j+1] = hs[j]; j-- } hs[j+1] = x }
        printf "["
        for (i = 1; i <= n; i++) {
          p = ord[i]; key = "mid"
          if (m > 1 && hw[p] == hs[m]) key = "big"
          else if (m > 1 && hw[p] == hs[1]) key = "little"
          else if (m >= 4 && hw[p] == hs[m-1]) key = "mid2"
          printf "%s{\"pol\":\"%s\",\"cur\":%d,\"min\":%d,\"max\":%d,\"hw\":%d,\"cpus\":\"%s\",\"key\":\"%s\"}", (i > 1 ? "," : ""), jesc(p), cur[p], mn[p], mx[p], hw[p], jesc(cpus[p]), key
        }
        printf "]"
      }
    ' $args 2>/dev/null)
  fi
  [ -n "$cpu_json" ] || cpu_json="[]"

  # GPU：只读第一个能读到的上限节点 + 对应当前频率（read 是内建，不 fork）
  local f g2
  for f in /sys/class/kgsl/kgsl-3d0/devfreq/max_freq /sys/class/kgsl/kgsl-3d0/max_gpuclk /sys/class/kgsl/kgsl-3d0/max_clock_mhz; do
    [ -r "$f" ] || continue
    read -r gv < "$f" 2>/dev/null
    case "$gv" in ''|*[!0-9]*) continue ;; esac
    if [ "$gv" -ge 100000000 ]; then gmax=$(( gv / 1000000 ))
    elif [ "$gv" -ge 100000 ]; then gmax=$(( gv / 1000 ))
    else gmax=$gv
    fi
    for g2 in /sys/class/kgsl/kgsl-3d0/devfreq/cur_freq /sys/class/kgsl/kgsl-3d0/gpuclk; do
      [ -r "$g2" ] || continue
      read -r gv < "$g2" 2>/dev/null
      case "$gv" in ''|*[!0-9]*) continue ;; esac
      if [ "$gv" -ge 100000000 ]; then gcur=$(( gv / 1000000 ))
      elif [ "$gv" -ge 100000 ]; then gcur=$(( gv / 1000 ))
      else gcur=$gv
      fi
      break
    done
    break
  done

  # 自学习甜点：优先 run/band_learned.conf（引擎落盘），没落盘时用 status 里的当前值
  if [ -f "$RUN_DIR/band_learned.conf" ]; then
    while IFS='=' read -r k v; do
      case "$k" in
        soft_pct) lp="$v" ;;
        ups) lu="$v" ;;
        downs) ld="$v" ;;
      esac
    done < "$RUN_DIR/band_learned.conf"
  fi
  # 学习窗口还没到（文件未生成）时，展示引擎当前生效的甜点百分比，
  # 否则界面会出现「状态卡 72% / 学习卡 0%」自相矛盾
  case "$lp" in ''|*[!0-9]*) lp="$bp" ;; esac
  case "$lp" in ''|*[!0-9]*) lp=0 ;; esac

  # 系统负载（/proc/loadavg 首个字段）：read 内建，不 fork
  [ -r /proc/loadavg ] && read -r sysl _ < /proc/loadavg 2>/dev/null

  # 事件流：最近 10 条，一次 awk 读完（环形缓冲，不 tail+grep 两次 fork）
  lf=$(_conf_log_file)
  [ -f "$lf" ] || lf="$MODDIR/powerd.log"
  [ -f "$lf" ] && ev=$(_monitor_events "$lf" 10 1)
  [ -n "$ev" ] || ev="[]"

  printf '{"ts":%d,"engine":"%s","state":"%s","alive":%d,"age_s":%d,"limit_mode":"%s","aux_mode":"%s","band_pct":%s,"fg":"%s","game_pkg":"%s","soc":"%s","screen":"%s","takeover":%s,"min_lock":"%s","temp":{"cpu":%s,"batt":%s},"load":{"sys":%s,"fps":%s,"util":%s},"gpu":{"max":%s,"cur":%s},"cpu":%s,"learn":{"pct":%s,"ups":%s,"downs":%s},"events":%s}\n' \
    "$now" "$eng" "$(jesc "$state")" "$alive" "$age" "$lm" "$am" \
    "$(_numz "$bp")" "$(jesc "$fg")" "$(jesc "$game")" "$(jesc "$soc")" "$(jesc "$screen")" \
    "$tk" "$(jesc "$mlock")" "$(_numz "$ct")" "$(_numz "$bt")" "$(_numz "$sysl")" \
    "$(_numz "$fps")" "$(_numz "$util")" "$gmax" "$gcur" "$cpu_json" \
    "$(_numz "$lp")" "$(_numz "$lu")" "$(_numz "$ld")" "$ev"
}

# 事件流（纯文本，给 APP / 脚本用）：events [N]
cmd_events() {
  local n="$1" lf
  case "$n" in ''|*[!0-9]*) n=20 ;; esac
  [ "$n" -gt 200 ] && n=200
  lf=$(_conf_log_file)
  [ -f "$lf" ] || lf="$MODDIR/powerd.log"
  _monitor_events "$lf" "$n" 0
  return 0
}

CONF_KEYS="ENGINE GOV_TUNE_ENABLED GOV_P_POLICY0_UP_THRESHOLD GOV_P_POLICY0_DOWN_THRESHOLD GOV_P_POLICY0_FREQ_STEP GOV_P_POLICY0_SAMPLING_RATE GOV_P_POLICY0_IGNORE_NICE_LOAD GOV_P_POLICY6_UP_THRESHOLD GOV_P_POLICY6_DOWN_THRESHOLD GOV_P_POLICY6_FREQ_STEP GOV_P_POLICY6_SAMPLING_RATE GOV_P_POLICY6_IGNORE_NICE_LOAD LIMIT_MODE INTERVAL GAME_EXIT_GRACE_SEC GAME_KEEP_VISIBLE GAME_KEEP_BG GAME_BG_OOM_MAX GAME_BG_IGNORE FENGCHI_DETECT_SEC CPU_PCT_BIG CPU_PCT_MID2 CPU_PCT_MID CPU_PCT_LITTLE GPU_PCT GPU_BOOST_CONTROL CPU_GOVERNOR LOG_FILE AUX_ENABLED AUX_UP AUX_DOWN AUX_FLOOR AUX_STEP_UP AUX_STEP_DOWN AUX_HYST AUX_PRIME_BIAS AUX_TEMP_C AUX_SAMPLE_MS GAME_TAKEOVER FAS_TARGET_FPS FAS_MARGIN_FPS FAS_TEMP_C FAS_MODE SCENE_ENABLED SCENE_INTERACTIVE_PCT SCENE_STATIC_PCT SCENE_MEDIA_PCT SCENE_MUSIC_PCT SCENE_SOCIAL_PCT SCENE_READING_PCT SCENE_NAV_PCT SCENE_CAMERA_PCT SCENE_MIN_DWELL_SEC SCENE_BIG_OFFSET TOP_SHAVE TOP_SHAVE_PROTECT_PRIME SCENE_TOP_SHAVE SCENE_TOP_SHAVE_PROTECT_PRIME AUX_MIN_DWELL_SEC FAS_CONTROL_ENABLED FAS_DRY_RUN FAS_GAME_CAP_PCT PROFILE_AUTO PROFILE_GOV_PARAMS SCENE_MEDIA_PKGS SCENE_MUSIC_PKGS SCENE_SOCIAL_PKGS SCENE_READING_PKGS SCENE_NAV_PKGS SCENE_CAMERA_PKGS FAS_TARGET_FPS_LEVELS FAS_KP FAS_MARGIN_BASE FAS_UTIL_LOW FAS_UTIL_MID FAS_UTIL_HIGH FAS_UTIL_GATE FAS_UTIL_REF FAS_TEMP_STEP FAS_TEMP_OFFSET_MIN FAS_UTIL_OFFSET_MIN FAS_OFFSET_UPDATE_MS FAS_JANK_MS FAS_JANK_FPS_TOL FAS_CTRL_INTERVAL_MS FAS_CLUSTER_SPREAD_MHZ FAS_LOCK_MIN_MAX SCENE_LIMIT_IN_APPS SCENE_LIMIT_IN_GAMES SCENE_PRIME_PCT SCENE_MID_PCT SCENE_LITTLE_PCT SCENE_DYN SCENE_DYN_HIGH SCENE_DYN_LOW SCENE_DYN_STEP SCENE_DYN_FLOOR_PCT SCENE_DYN_INTERVAL_MS SCENE_STAT_METHOD POWERD_SCHEDSTAT FG_IGNORE_PKGS FG_IME_PKGS FG_FREEFORM_GUARD FG_MIN_AREA_PCT FG_LANDSCAPE_MIN_PCT FG_BACKEND FG_DUMPSYS FG_PUSH_TTL_MS FG_CPUSET_TTL_MS FG_CPUSET_PROBE_MS FG_CPUSET_GAME_PROBE_MS FG_LASTGOOD_SEC FG_CPUSET_DIR FG_CPUSET_PROCS FG_CPUSET_TASKS FG_PROC_ROOT AUX_DYN_MIN AUX_MIN_RATIO AUX_MIN_RATIO_PRIME AUX_MIN_RATIO_MID AUX_MIN_RATIO_LITTLE AUX_RAMP_UP_MHZ AUX_RAMP_DOWN_MHZ BASELINE_INIT_ENABLE BASELINE_INIT_FILE BASELINE_INIT_ALLOW_SYS BASELINE_INIT_RESTORE AUX_MODE AUX_LOAD_LOW AUX_LOAD_MID AUX_LOAD_HIGH AUX_PCT_LOW AUX_PCT_MID AUX_PCT_HIGH AUX_MIN_FLOOR_ONLY AUX_GOV_GUARD GPU_CEIL_ONLY PROFILE_SELF_CALIBRATE PROFILE_CAL_INTERVAL_SEC PROFILE_CAL_STEP PROFILE_CAL_MIN_PCT PROFILE_CAL_MAX_PCT PROFILE_CAL_HOT_C PROFILE_CAL_PINNED_RATIO TAKEOVER_MIN_PCT TAKEOVER_MIN_STEP_PCT TAKEOVER_MIN_DWELL_SEC TAKEOVER_MIN_FLOOR_ONLY TAKEOVER_LOAD_MIN TAKEOVER_WRITE_MIN STRATEGY SMART_LEARN SMART_LEARN_RATE SMART_PCT_BIG SMART_PCT_MID2 SMART_PCT_MID SMART_PCT_LITTLE SMART_PCT_GPU SMART_BAL_LOAD SMART_HEAVY_LOAD SMART_TEMP_HIGH_C SMART_ALPHA SMART_GAME_HINT"

# 配置自愈：旧版升级上来的 conf 可能缺新 key，按默认值补齐（否则 WebUI 读出空值）
ensure_conf_keys() {
  [ -f "$CONF" ] || return 0
  local k v last
  cfg_lock || return 0
  # 缺尾换行时直接 append 会把新 key 拼到上一行末尾，导致整行失效
  last=$(tail -c 1 "$CONF" 2>/dev/null)
  [ -z "$last" ] || [ "$last" = "
" ] || printf '\n' >> "$CONF"
  # 一次 awk 求出缺哪些键。原来逐个 grep -q 是 70 次 fork（约 1.5s），
  # WebUI 每次读配置都要付这个代价，叠加 status 后容易撞 KernelSU exec 超时。
  local missing
  missing=$(awk -v keys="$CONF_KEYS" '
    BEGIN { n = split(keys, K, " "); for (i = 1; i <= n; i++) want[K[i]] = 0 }
    { sub(/\r$/, "")
      if ($0 == "" || substr($0, 1, 1) == "#") next
      p = index($0, "="); if (p == 0) next
      k = substr($0, 1, p - 1)
      if (k in want) want[k] = 1 }
    END { for (i = 1; i <= n; i++) if (!want[K[i]]) printf "%s ", K[i] }
  ' "$CONF" 2>/dev/null)
  if [ -z "$missing" ]; then cfg_unlock; return 0; fi
  for k in $missing; do
    case "$k" in
      GOV_TUNE_ENABLED) v=0 ;;
      GOV_P_POLICY0_UP_THRESHOLD) v=98 ;;
      GOV_P_POLICY0_DOWN_THRESHOLD) v=55 ;;
      GOV_P_POLICY0_FREQ_STEP) v=1 ;;
      GOV_P_POLICY0_SAMPLING_RATE) v=25000 ;;
      GOV_P_POLICY0_IGNORE_NICE_LOAD) v=1 ;;
      GOV_P_POLICY6_UP_THRESHOLD) v=98 ;;
      GOV_P_POLICY6_DOWN_THRESHOLD) v=55 ;;
      GOV_P_POLICY6_FREQ_STEP) v=1 ;;
      GOV_P_POLICY6_SAMPLING_RATE) v=25000 ;;
      GOV_P_POLICY6_IGNORE_NICE_LOAD) v=1 ;;

      ENGINE) v=bin ;;
      LIMIT_MODE) v=basic ;;
      TAKEOVER_MIN_PCT) v=0 ;;
      TAKEOVER_MIN_STEP_PCT) v=4 ;;
      TAKEOVER_MIN_DWELL_SEC) v=3 ;;
      TAKEOVER_MIN_FLOOR_ONLY) v=0 ;;
      TAKEOVER_LOAD_MIN) v=1 ;;
      TAKEOVER_WRITE_MIN) v=0 ;;
      INTERVAL) v=3 ;;
      GAME_EXIT_GRACE_SEC) v=10 ;;
      GAME_KEEP_VISIBLE) v=1 ;;
      GAME_KEEP_BG) v=0 ;;          # 后台保活默认关，否则退出游戏后频率回不去
      GAME_BG_OOM_MAX) v=200 ;;     # PERCEPTIBLE 档；900 会让残留进程一直算游戏态
      GAME_BG_IGNORE) v=com.oplus.games ;;
      FENGCHI_DETECT_SEC) v=1 ;;
      CPU_PCT_BIG) v=55 ;;
      CPU_PCT_MID2) v=50 ;;
      CPU_PCT_MID) v=48 ;;
      CPU_PCT_LITTLE) v=60 ;;
      GPU_PCT) v=38 ;;
      GPU_BOOST_CONTROL) v=1 ;;
      GPU_CEIL_ONLY) v=1 ;;
      CPU_GOVERNOR) v= ;;
      LOG_FILE) v="$MODDIR/powerd.log" ;;
      AUX_ENABLED) v=0 ;;
      AUX_UP) v=70 ;;
      AUX_DOWN) v=45 ;;
      AUX_FLOOR) v=35 ;;
      AUX_STEP_UP) v=1 ;;
      AUX_STEP_DOWN) v=1 ;;
      AUX_HYST) v=0 ;;
      AUX_PRIME_BIAS) v=5 ;;
      AUX_TEMP_C) v=0 ;;
      GAME_TAKEOVER) v=auto ;;
      FAS_TARGET_FPS) v=120 ;;
      FAS_MARGIN_FPS) v=1 ;;
      FAS_TEMP_C) v=88 ;;
      FAS_MODE) v=balance ;;
      SCENE_ENABLED) v=1 ;;
      SCENE_INTERACTIVE_PCT) v=75 ;;
      PROFILE_AUTO) v=1 ;;
      PROFILE_GOV_PARAMS) v=1 ;;
      PROFILE_SELF_CALIBRATE) v=1 ;;
      PROFILE_CAL_INTERVAL_SEC) v=300 ;;
      PROFILE_CAL_STEP) v=2 ;;
      PROFILE_CAL_MIN_PCT) v=50 ;;
      PROFILE_CAL_MAX_PCT) v=90 ;;
      PROFILE_CAL_HOT_C) v=75 ;;
      PROFILE_CAL_PINNED_RATIO) v=60 ;;
      SCENE_STATIC_PCT) v=25 ;;
      SCENE_MEDIA_PCT) v=44 ;;
      SCENE_MUSIC_PCT) v=40 ;;
      SCENE_SOCIAL_PCT) v=55 ;;
      SCENE_READING_PCT) v=55 ;;
      SCENE_NAV_PCT) v=85 ;;
      SCENE_CAMERA_PCT) v=60 ;;
      SCENE_MIN_DWELL_SEC) v=3 ;;
      SCENE_BIG_OFFSET) v=5 ;;
      TOP_SHAVE) v=0 ;;
      TOP_SHAVE_PROTECT_PRIME) v=1 ;;
      SCENE_TOP_SHAVE) v=0 ;;
      SCENE_TOP_SHAVE_PROTECT_PRIME) v=1 ;;
      AUX_MIN_DWELL_SEC) v=4 ;;
      FAS_TARGET_FPS_LEVELS) v="" ;;
      FAS_KP) v=0.0003 ;;
      FAS_MARGIN_BASE) v=1 ;;
      FAS_UTIL_LOW) v=0.10 ;;
      FAS_UTIL_MID) v=0.55 ;;
      FAS_UTIL_HIGH) v=0.65 ;;
      FAS_UTIL_GATE) v=1 ;;
      FAS_UTIL_REF) v=0.5 ;;
      FAS_TEMP_STEP) v=0.1 ;;
      FAS_TEMP_OFFSET_MIN) v=-3 ;;
      FAS_UTIL_OFFSET_MIN) v=-3 ;;
      FAS_OFFSET_UPDATE_MS) v=1000 ;;
      FAS_JANK_MS) v=1000 ;;
      FAS_JANK_FPS_TOL) v=2 ;;
      FAS_CTRL_INTERVAL_MS) v=0 ;;
      FAS_CLUSTER_SPREAD_MHZ) v=100 ;;
      FAS_LOCK_MIN_MAX) v=0 ;;
      SCENE_LIMIT_IN_APPS) v=1 ;;
      SCENE_LIMIT_IN_GAMES) v=0 ;;
      SCENE_PRIME_PCT) v=0 ;;
      SCENE_MID_PCT) v=0 ;;
      SCENE_LITTLE_PCT) v=0 ;;
      SCENE_DYN) v=1 ;;
      SCENE_DYN_HIGH) v=85 ;;
      SCENE_DYN_LOW) v=45 ;;
      SCENE_DYN_STEP) v=5 ;;
      SCENE_DYN_FLOOR_PCT) v=25 ;;
      SCENE_DYN_INTERVAL_MS) v=1000 ;;
      SCENE_STAT_METHOD) v=1 ;;
      POWERD_SCHEDSTAT) v=/proc/schedstat ;;
      FG_IGNORE_PKGS) v="" ;;
      FG_IME_PKGS) v="" ;;
      FG_FREEFORM_GUARD) v=0 ;;
      FG_MIN_AREA_PCT) v=35 ;;
      FG_LANDSCAPE_MIN_PCT) v=50 ;;
      FG_BACKEND) v=auto ;;
      FG_DUMPSYS) v=0 ;;
      FG_PUSH_TTL_MS) v=6000 ;;
      FG_CPUSET_TTL_MS) v=300 ;;
      FG_CPUSET_PROBE_MS) v=300 ;;
      FG_CPUSET_GAME_PROBE_MS) v=600 ;;
      FG_LASTGOOD_SEC) v=2 ;;
      FG_CPUSET_DIR) v="" ;;
      FG_CPUSET_PROCS) v="" ;;
      FG_CPUSET_TASKS) v="" ;;
      FG_PROC_ROOT) v=/proc ;;
      AUX_DYN_MIN) v=1 ;;
      AUX_MIN_RATIO) v=60 ;;
      AUX_MIN_RATIO_PRIME) v=50 ;;
      AUX_MIN_RATIO_MID) v=60 ;;
      AUX_MIN_RATIO_LITTLE) v=70 ;;
      AUX_RAMP_UP_MHZ) v=600 ;;
      AUX_RAMP_DOWN_MHZ) v=300 ;;
      BASELINE_INIT_ENABLE) v=0 ;;
      BASELINE_INIT_FILE) v=profiles/baseline_init.conf ;;
      BASELINE_INIT_ALLOW_SYS) v=0 ;;
      BASELINE_INIT_RESTORE) v=1 ;;
      AUX_MODE) v=scene ;;
      AUX_LOAD_LOW) v=35 ;;
      AUX_LOAD_MID) v=60 ;;
      AUX_LOAD_HIGH) v=85 ;;
      AUX_PCT_LOW) v=45 ;;
      AUX_PCT_MID) v=70 ;;
      AUX_PCT_HIGH) v=100 ;;
      AUX_MIN_FLOOR_ONLY) v=1 ;;
      AUX_GOV_GUARD) v=1 ;;
      FAS_CONTROL_ENABLED) v=0 ;;   # FAS 默认关，由 APP 开关打开
      FAS_DRY_RUN) v=1 ;;
      FAS_GAME_CAP_PCT) v=100 ;;
      STRATEGY) v=dynamic ;;
      SMART_HEAVY_LOAD) v=85 ;;
      SMART_BAL_LOAD) v=60 ;;
      SMART_TEMP_HIGH_C) v=75 ;;
      SMART_ALPHA) v=0 ;;
      SMART_GAME_HINT) v=1 ;;
      SMART_LEARN) v=1 ;;
      SMART_LEARN_RATE) v=6 ;;
      SMART_ALPHA_MIN) v=-8 ;;
      SMART_ALPHA_MAX) v=8 ;;
      SMART_PCT_BIG|SMART_PCT_MID2|SMART_PCT_MID|SMART_PCT_LITTLE|SMART_PCT_GPU) v=0 ;;
      SCENE_MEDIA_PKGS) v="com.ss.android.ugc.aweme com.smile.gifmaker com.kuaishou.nebula tv.danmaku.bili com.bilibili.app.in com.tencent.qqlive com.youku.phone com.qiyi.video com.netflix.mediaclient com.ss.android.article.video com.tencent.weishi com.kuaishou.app com.mgtv.tv com.cmcc.cmvideo com.sohu.sohuvideo com.youku.kubao com.disney.disneyplus com.google.android.youtube tv.danmaku.bilibilihd com.ss.android.ugc.aweme.lite com.hunantv.imgo.activity com.phoenix.read com.phoenix.read.oversea.gp com.dz.hmjc com.jz.xpdj com.kwai.theater" ;;
      SCENE_MUSIC_PKGS) v="com.netease.cloudmusic com.tencent.qqmusic cn.kuwo.player com.kugou.android com.spotify.music com.apple.android.music com.luna.music com.migu.music fm.xiami.main com.ting.mp3.android com.ximalaya.ting.android com.lizhi.fm fm.qingting.qtradio cmccwm.mobilemusic com.ximalaya.ting.lite com.yibasan.lizhifm" ;;
      SCENE_SOCIAL_PKGS) v="com.tencent.mm com.tencent.mobileqq com.tencent.tim com.alibaba.android.rimet com.ss.android.lark com.sina.weibo com.xingin.xhs com.zhihu.android com.baidu.tieba com.immomo.momo com.soul.android cn.soulapp.android com.tencent.wework com.yixin.b com.p1.mobile.putong com.douban.frodo com.ruguoapp.jike com.hupu.games" ;;
      SCENE_READING_PKGS) v="io.legado.app.release com.kingsoft.moffice_pro com.tencent.weread com.qidian.QDReader com.qq.reader com.dragon.read com.kmxs.reader com.chaozh.iReaderFree com.baidu.yuedu com.zongheng.reader com.jingdong.app.reader com.unicom.zworeader com.xs.fm" ;;
      SCENE_NAV_PKGS) v="com.baidu.BaiduMap com.autonavi.minimap com.google.android.apps.maps com.here.app.maps" ;;
      SCENE_CAMERA_PKGS) v="com.oplus.camera com.android.camera com.oneplus.camera com.google.android.GoogleCamera" ;;
    esac
    # 已存在但是空值的键（历史遗留）替换为默认值
    if grep -q "^$k=$" "$CONF" 2>/dev/null; then
      sed -i "/^$k=$/d" "$CONF" 2>/dev/null
    fi
    printf '%s=%s\n' "$k" "$v" >> "$CONF"
  done
  chmod 644 "$CONF" 2>/dev/null
  cfg_unlock
}

# 配置/名单写入互斥：双标签同时保存时固定 .tmp 会互相截断
CFG_LOCK="$RUN_DIR/.cfg.lock"
cfg_lock() {
  local w=0
  mkdir -p "$RUN_DIR" 2>/dev/null
  while ! mkdir "$CFG_LOCK" 2>/dev/null; do
    local owner="" age=0 now=0
    [ -f "$CFG_LOCK/pid" ] && read -r owner < "$CFG_LOCK/pid" 2>/dev/null
    case "$owner" in
      ''|*[!0-9]*) ;;
      *) [ -d "/proc/$owner" ] || { rm -rf "$CFG_LOCK" 2>/dev/null; continue; } ;;
    esac
    if [ -z "$owner" ]; then
      now=$(date +%s); age=$(stat -c %Y "$CFG_LOCK" 2>/dev/null || printf '0')
      case "$age" in ''|*[!0-9]*) age=0 ;; esac
      [ "$age" -gt 0 ] && [ $((now - age)) -ge 10 ] && { rm -rf "$CFG_LOCK" 2>/dev/null; continue; }
    fi
    w=$((w + 1)); [ "$w" -ge 50 ] && return 1
    sleep 0.1 2>/dev/null || sleep 1
  done
  printf '%s\n' "$$" > "$CFG_LOCK/pid" 2>/dev/null
  return 0
}
cfg_unlock() {
  local owner=""
  [ -f "$CFG_LOCK/pid" ] && read -r owner < "$CFG_LOCK/pid" 2>/dev/null
  [ "$owner" = "$$" ] && rm -rf "$CFG_LOCK" 2>/dev/null
  return 0
}

sed_escape() {
  # 值里不能出现 sed 分隔符与转义字符；调用前已按 key 类型校验字符集
  printf '%s' "$1" | sed 's/[&|\\]/\\&/g'
}


# 智能模式：当前 SoC 的省电档预设（供 App 在 SMART_PCT_*=0 时显示）
cmd_smart_info() {
  local soc="" f="$MODDIR/profiles/smart_presets.conf" sav=""
  soc=$(sed -n 's/^soc=//p' "$RUN_DIR/status" 2>/dev/null | head -1)
  [ -n "$soc" ] || soc=$(getprop ro.soc.model 2>/dev/null)
  if [ -f "$f" ]; then
    sav=$(awk -v soc="$soc" '
      function low(x){return tolower(x)}
      /^\[/ { section=low(substr($0,2,length($0)-2)); want=0; next }
      section=="" {next}
      /^aliases=/ { a=low($0); sub(/^aliases=/,"",a);
        if (section==low(soc) || index("," a ",", "," low(soc) ",")>0) want=1; next }
      /^sav=/ { if (want) { v=$0; sub(/^sav=/,"",v); print v; exit } }
    ' "$f")
  fi
  [ -n "$sav" ] || sav="0,0,0,0,0"
  printf '{"soc":"%s","sav":[%s]}\n' "$soc" "$sav"
}

cmd_conf_get() {
  ensure_conf_keys
  # 一次 awk 读完整份 conf 直接生成 JSON。原先每个键调一次 _conf_read
  # （每次都 fork 一个 sed/grep 读整个文件），70 个键实测要 1.5~3 秒，
  # WebUI 首页把它和 status 一起 Promise.all，很容易撞 exec 超时，
  # 前端表现为「读取状态失败」。
  # 解析规则与 _conf_read 保持一致：跳过空行/注释，key 取 '=' 前原文，
  # 值优先去成对引号，否则截掉 ' #' 之后的行内注释，同键取最后一个（与 C++ 一致）。
  awk -v keys="$CONF_KEYS" '
    function jesc(s) {
      gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s)
      gsub(/\t/, "\\t", s); gsub(/\r/, "", s)
      return s
    }
    BEGIN {
      n = split(keys, K, " ")
      for (i = 1; i <= n; i++) { ord[i] = K[i]; val[K[i]] = ""; got[K[i]] = 0 }
    }
    {
      sub(/\r$/, "")
      if ($0 == "" || substr($0, 1, 1) == "#") next
      p = index($0, "="); if (p == 0) next
      k = substr($0, 1, p - 1)
      if (!(k in val)) next
      v = substr($0, p + 1)
      if (substr(v, 1, 1) == "\"" && substr(v, length(v), 1) == "\"") v = substr(v, 2, length(v) - 2)
      else { q = index(v, " #"); if (q > 0) v = substr(v, 1, q - 1) }
      val[k] = v; got[k] = 1
    }
    END {
      printf "{"
      for (i = 1; i <= n; i++) {
        if (i > 1) printf ","
        printf "\"%s\":\"%s\"", ord[i], jesc(val[ord[i]])
      }
      printf "}\n"
    }
  ' "$CONF"
}

# 配置写盘后通知二进制引擎热重载（SIGHUP 会同步 AUX/场景/FAS 参数）。
# 脚本引擎没有 HUP 处理（会被杀），跳过，等下一次重启守护生效。
notify_reload() {
  local pid=""
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid _ < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$pid" in ''|*[!0-9]*) return 0 ;; esac
  [ -d "/proc/$pid" ] && kill -HUP "$pid" 2>/dev/null
  return 0
}

cmd_conf_set() {
  ensure_conf_keys
  local k="$1" v="$2" num=0 min=0 max=0
  case "$k" in
    ENGINE) case "$v" in bin) ;; *) err "只保留 C++ 引擎（ENGINE=bin）" ;; esac ;;
    LIMIT_MODE) case "$v" in basic|advanced|off|scene) ;; *) err "模式非法（basic|advanced|off|scene）" ;; esac ;;
    GOV_TUNE_ENABLED) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    GOV_P_*) case "$v" in *[!0-9]*) err "需要数字" ;; esac ;;
    INTERVAL) num=1; min=2; max=60 ;;
    GAME_EXIT_GRACE_SEC) num=1; min=5; max=300 ;;
    GAME_KEEP_VISIBLE|GAME_KEEP_BG) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    GAME_BG_OOM_MAX) num=1; min=0; max=1000 ;;
    FENGCHI_DETECT_SEC) num=1; min=0; max=10 ;;
    CPU_PCT_BIG|CPU_PCT_MID2|CPU_PCT_MID|CPU_PCT_LITTLE|GPU_PCT) num=1; min=1; max=100 ;;
    GPU_BOOST_CONTROL) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    GPU_CEIL_ONLY) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    AUX_ENABLED) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    AUX_UP) num=1; min=30; max=100 ;;
    AUX_DOWN) num=1; min=10; max=90 ;;
    AUX_FLOOR) num=1; min=20; max=100 ;;
    GAME_TAKEOVER) case "$v" in auto|system|fas) ;; fengchi) v=system ;; *) err "接管方式非法（auto/system/fas）" ;; esac ;;
    FAS_TARGET_FPS) num=1; min=30; max=165 ;;
    FAS_MARGIN_FPS) num=1; min=0; max=10 ;;
    FAS_TEMP_C) num=1; min=60; max=95 ;;
    AUX_STEP_UP) num=1; min=1; max=4 ;;
    AUX_STEP_DOWN) num=1; min=1; max=4 ;;
    AUX_HYST) num=1; min=0; max=20 ;;
    AUX_PRIME_BIAS) num=1; min=0; max=20 ;;
    AUX_TEMP_C) num=1; min=0; max=95 ;;
    AUX_SAMPLE_MS) num=1; min=100; max=5000 ;;
    FAS_MODE) case "$v" in powersave|balance|performance|fast) ;; *) err "FAS 档位非法" ;; esac ;;
    STRATEGY) case "$v" in dynamic|cap|smart) ;; *) err "限频策略非法（dynamic/cap/smart）" ;; esac ;;
    SMART_PCT_BIG|SMART_PCT_MID2|SMART_PCT_MID|SMART_PCT_LITTLE|SMART_PCT_GPU) num=1; min=0; max=100 ;;
    SMART_HEAVY_LOAD|SMART_TEMP_HIGH_C|SMART_ALPHA) num=1; min=0; max=100 ;;
    SMART_GAME_HINT) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    SMART_LEARN|SMART_LEARN_RATE) case "$k" in SMART_LEARN) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;; *) num=1; min=0; max=100 ;; esac ;;
    SCENE_ENABLED|TOP_SHAVE_PROTECT_PRIME|PROFILE_AUTO|PROFILE_GOV_PARAMS) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    PROFILE_SELF_CALIBRATE) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    PROFILE_CAL_INTERVAL_SEC) num=1; min=30; max=86400 ;;
    PROFILE_CAL_STEP) num=1; min=1; max=10 ;;
    PROFILE_CAL_MIN_PCT|PROFILE_CAL_MAX_PCT|PROFILE_CAL_PINNED_RATIO) num=1; min=0; max=100 ;;
    PROFILE_CAL_HOT_C) num=1; min=40; max=100 ;;
    SCENE_STATIC_PCT) num=1; min=5; max=100 ;;
    SCENE_INTERACTIVE_PCT|SCENE_MEDIA_PCT|SCENE_MUSIC_PCT|SCENE_SOCIAL_PCT|SCENE_READING_PCT|SCENE_NAV_PCT|SCENE_CAMERA_PCT) num=1; min=20; max=100 ;;
    SCENE_MIN_DWELL_SEC) num=1; min=0; max=600 ;;
    SCENE_BIG_OFFSET) num=1; min=0; max=40 ;;
    TOP_SHAVE|SCENE_TOP_SHAVE) num=1; min=0; max=5 ;;
    SCENE_TOP_SHAVE_PROTECT_PRIME) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    AUX_MIN_DWELL_SEC) num=1; min=0; max=600 ;;
    FAS_CONTROL_ENABLED|FAS_DRY_RUN) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    FAS_GAME_CAP_PCT) num=1; min=1; max=100 ;;
    SCENE_MEDIA_PKGS|SCENE_MUSIC_PKGS|SCENE_SOCIAL_PKGS|SCENE_READING_PKGS|SCENE_NAV_PKGS|SCENE_CAMERA_PKGS)
      printf '%s' "$v" | grep -Eq '^[A-Za-z0-9._ ]*$' || err "包名列表含非法字符" ;;
    CPU_GOVERNOR)
      # 只接受调速器名字面量（旧版此分支为空，值会原样进配置并被 root source）
      case "$v" in '') ;; *)
        case "$v" in *[!A-Za-z0-9_-]*) err "调速器名非法" ;; esac
        [ ${#v} -le 32 ] || err "调速器名过长"
        if [ -r /sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors ]; then
          case " $(cat /sys/devices/system/cpu/cpufreq/policy0/scaling_available_governors 2>/dev/null) " in
            *" $v "*) ;;
            *) err "本机不支持调速器 $v" ;;
          esac
        fi
        ;;
      esac
      ;;
    LOG_FILE)
      # 只允许模块目录内路径（旧版只校验 / 开头，可写任意文件且启动时被清空）
      case "$v" in "$MODDIR"/*) ;; *) err "日志路径必须位于 $MODDIR 下" ;; esac
      case "$v" in *..*) err "日志路径非法" ;; esac
      case "$v" in *[!A-Za-z0-9._/-]*) err "日志路径含非法字符" ;; esac
      ;;
    FAS_UTIL_GATE|FAS_LOCK_MIN_MAX|SCENE_LIMIT_IN_APPS|SCENE_LIMIT_IN_GAMES|SCENE_DYN|FG_FREEFORM_GUARD|FG_DUMPSYS|AUX_DYN_MIN)
      case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    FAS_KP) case "$v" in ''|*[!0-9.]*) err "需要小数（如 0.0003）" ;; esac ;;
    FAS_UTIL_LOW|FAS_UTIL_MID|FAS_UTIL_HIGH|FAS_UTIL_REF|FAS_TEMP_STEP|FAS_JANK_FPS_TOL)
      case "$v" in ''|*[!0-9.]*) err "需要小数" ;; esac ;;
    FAS_MARGIN_BASE) num=1; min=0; max=10 ;;
    FAS_TEMP_OFFSET_MIN|FAS_UTIL_OFFSET_MIN)
      case "$v" in
        -*) case "$v" in *[!0-9-]*) err "需要数字" ;; esac ;;
        *)  case "$v" in ''|*[!0-9]*) err "需要数字" ;; esac ;;
      esac ;;
    FAS_OFFSET_UPDATE_MS|FAS_JANK_MS) num=1; min=100; max=5000 ;;
    FAS_CTRL_INTERVAL_MS) num=1; min=0; max=5000 ;;
    FAS_CLUSTER_SPREAD_MHZ) num=1; min=0; max=1000 ;;
    SCENE_PRIME_PCT|SCENE_MID_PCT|SCENE_LITTLE_PCT|SCENE_DYN_HIGH|SCENE_DYN_LOW|SCENE_DYN_STEP|SCENE_DYN_FLOOR_PCT)
      num=1; min=0; max=100 ;;
    SCENE_DYN_INTERVAL_MS) num=1; min=0; max=10000 ;;
    SCENE_STAT_METHOD) case "$v" in 1|2|3) ;; *) err "统计方式非法（1=stat 2=schedstat 3=perf）" ;; esac ;;
    FG_MIN_AREA_PCT|FG_LANDSCAPE_MIN_PCT) num=1; min=1; max=100 ;;
    FG_BACKEND) case "$v" in auto|cpuset|dumpsys) ;; *) err "前台后端非法（auto|cpuset|dumpsys）" ;; esac ;;
    FG_PUSH_TTL_MS) num=1; min=1000; max=60000 ;;
    FG_CPUSET_TTL_MS) num=1; min=0; max=5000 ;;
    FG_CPUSET_PROBE_MS|FG_CPUSET_GAME_PROBE_MS) num=1; min=120; max=5000 ;;
    FG_LASTGOOD_SEC) num=1; min=0; max=60 ;;
    FG_CPUSET_DIR|FG_CPUSET_PROCS|FG_CPUSET_TASKS|FG_PROC_ROOT)
      case "$v" in ''|/*) ;; *) err "需要绝对路径或留空" ;; esac
      case "$v" in *..*) err "路径非法" ;; esac ;;
    AUX_MIN_RATIO|AUX_MIN_RATIO_PRIME|AUX_MIN_RATIO_MID|AUX_MIN_RATIO_LITTLE) num=1; min=1; max=100 ;;
    AUX_RAMP_UP_MHZ|AUX_RAMP_DOWN_MHZ) num=1; min=0; max=5000 ;;
    FAS_TARGET_FPS_LEVELS) printf '%s' "$v" | grep -Eq '^[0-9]+(,[0-9]+)*$|^$' || err "档位需逗号分隔的数字（如 60,90,120）" ;;
    FG_IGNORE_PKGS|FG_IME_PKGS) printf '%s' "$v" | grep -Eq '^[A-Za-z0-9._ ,]*$' || err "包名列表含非法字符" ;;
    POWERD_SCHEDSTAT)
      # 三种写法：绝对路径 / 1=默认 /proc/schedstat / 0=关闭（UI 开关用）
      case "$v" in
        0|1) ;;
        /*) ;;
        *) err "需要绝对路径或 0/1" ;;
      esac ;;
    BASELINE_INIT_ENABLE|BASELINE_INIT_ALLOW_SYS|BASELINE_INIT_RESTORE) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    AUX_MODE) case "$v" in scene|step) ;; *) err "AUX 模式非法（scene|step）" ;; esac ;;
    AUX_LOAD_LOW|AUX_LOAD_MID|AUX_LOAD_HIGH) num=1; min=0; max=100 ;;
    AUX_PCT_LOW|AUX_PCT_MID|AUX_PCT_HIGH) num=1; min=1; max=100 ;;
    AUX_MIN_FLOOR_ONLY|AUX_GOV_GUARD|TAKEOVER_MIN_FLOOR_ONLY|TAKEOVER_LOAD_MIN|TAKEOVER_WRITE_MIN) case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac ;;
    TAKEOVER_MIN_PCT|TAKEOVER_MIN_STEP_PCT) num=1; min=0; max=100 ;;
    TAKEOVER_MIN_DWELL_SEC) num=1; min=0; max=600 ;;
    BASELINE_INIT_FILE)
      case "$v" in *..*) err "路径非法" ;; esac
      case "$v" in *[!A-Za-z0-9._/-]*) err "路径含非法字符" ;; esac ;;

    *) err "未知参数" ;;
  esac
  if [ "$num" = "1" ]; then
    case "$v" in ''|*[!0-9]*) err "需要数字" ;; esac
    [ "$v" -lt "$min" ] && v=$min
    [ "$v" -gt "$max" ] && v=$max
  fi
  # 运行引擎一致性：shell/powerd.sh 没有实现 FAS 闭环 / 限频矩阵 / 动态 min。
  # 这些功能必须用 bin 引擎，否则用户在 APP 里打开了却完全不生效。
  # 频率接管（LIMIT_MODE=scene）只有 bin 引擎实现了 min+max 接管
  if [ "$k" = "LIMIT_MODE" ] && [ "$v" = "scene" ]; then
    _eng=$(_conf_read ENGINE); [ -n "$_eng" ] || _eng=bin
    [ "$_eng" = "sh" ] && err "频率接管需要 bin 引擎（脚本引擎只搬上限），请先切到 bin"
  fi
  # 辅助调速阈值必须满足 DOWN < UP，否则降频分支会失效
  if [ "$k" = "AUX_UP" ]; then
    _d=$(_conf_read AUX_DOWN); case "$_d" in ''|*[!0-9]*) _d=0 ;; esac
    [ "$v" -le "$_d" ] && err "升频阈值必须大于降频阈值"
  elif [ "$k" = "AUX_DOWN" ]; then
    _u=$(_conf_read AUX_UP); case "$_u" in ''|*[!0-9]*) _u=100 ;; esac
    [ "$v" -ge "$_u" ] && err "降频阈值必须小于升频阈值"
  fi
  # 兜底字符集过滤（各分支已白名单校验，这里只防遗漏）
  v=$(printf '%s' "$v" | tr -d '|&\\;$()`\n\r\t' | tr -d "'" | tr -d '"')
  [ -f "$CONF" ] || err "配置文件不存在"
  cfg_lock || err "配置写入忙，请稍后重试"
  if [ "$k" = "CPU_GOVERNOR" ]; then
    sed -i "s|^$k=.*|$k=\"$(sed_escape "$v")\"|" "$CONF" 2>/dev/null
  else
    sed -i "s|^$k=.*|$k=$(sed_escape "$v")|" "$CONF" 2>/dev/null
  fi
  grep -q "^$k=" "$CONF" 2>/dev/null || { cfg_unlock; err "写入失败"; }
  cfg_unlock
  # 打开内核参数总开关后立刻应用配置里的 GOV_P_*（不必等守护重启）
  if [ "$k" = "GOV_TUNE_ENABLED" ] && [ "$v" = "1" ]; then
    _gov_apply_all
  fi
  # CPU_PCT_* / GPU_PCT / GPU_BOOST_CONTROL 也要发 SIGHUP：
  # 引擎在 SIGHUP 里重算日用封顶与 GPU 上限，否则 APP 改「日用封顶」必须重启守护才生效。
  case "$k" in
    SCENE_*|AUX_*|FAS_*|TAKEOVER_*|TOP_SHAVE*|GAME_*|FG_*|LIMIT_MODE|CPU_PCT_*|GPU_PCT|GPU_BOOST_CONTROL|GOV_TUNE_ENABLED|GOV_P_*|INTERVAL) notify_reload ;;
  esac
  echo OK
}

cmd_games_list() {
  [ -f "$GAMES" ] || return 0
  grep -v -e '^#' -e '^[[:space:]]*$' "$GAMES" 2>/dev/null | tr -d '\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | grep -v '^$' | sort -u
  return 0
}

cmd_games_add() {
  valid_pkg "$1" || err "包名非法"
  cfg_lock || err "配置写入忙，请稍后重试"
  touch "$GAMES" 2>/dev/null || { cfg_unlock; err "无法写入名单"; }
  # 缺尾换行会拼行
  if [ -s "$GAMES" ]; then
    last=$(tail -c 1 "$GAMES" 2>/dev/null)
    [ -z "$last" ] || [ "$last" = "
" ] || printf '\n' >> "$GAMES"
  fi
  if ! grep -q -F -x -- "$1" "$GAMES" 2>/dev/null; then
    printf '%s\n' "$1" >> "$GAMES" || { cfg_unlock; err "写入失败"; }
  fi
  cfg_unlock
  echo OK
}

cmd_games_del() {
  valid_pkg "$1" || err "包名非法"
  [ -f "$GAMES" ] || { echo OK; return 0; }
  cfg_lock || err "配置写入忙，请稍后重试"
  local tmp="$GAMES.$$.tmp"
  # 删最后一条时 grep 输出为空、退出码 1（旧写法 `grep && mv` 会整条失效）；
  # 这里忽略退出码只按 mv 判定，并用唯一临时文件防并发互截。
  grep -v -F -x -- "$1" "$GAMES" > "$tmp" 2>/dev/null
  if ! mv -f "$tmp" "$GAMES" 2>/dev/null; then
    rm -f "$tmp" 2>/dev/null
    cfg_unlock
    err "写入失败"
  fi
  cfg_unlock
  echo OK
}

# 应用列表（包名 -> 名称，TSV），前端拿来做名称显示与搜索
# dumpsys package 单次 4~6s（易超时）：有缓存秒回，冷启动先用 pm list 兜底、后台补标签
ICON_BIN="$MODDIR/bin/apkicon"
APPS_CACHE="$RUN_DIR/apps.cache"
APPS_LOCK="$RUN_DIR/apps.lock"

apps_scan() {
  local tmp="$APPS_CACHE.tmp.$$"
  # 优先用 applabel.dex 直接问 PackageManager（dumpsys 在 Android 16 已不再输出应用名）
  if [ -f "$MODDIR/bin/applabel.dex" ]; then
    CLASSPATH="$MODDIR/bin/applabel.dex" timeout 45 /system/bin/app_process /system/bin AppLabel > "$tmp" 2>/dev/null
    if [ -s "$tmp" ]; then
      mv -f "$tmp" "$APPS_CACHE" 2>/dev/null
      rm -rf "$APPS_LOCK" 2>/dev/null
      return 0
    fi
    rm -f "$tmp" 2>/dev/null
  fi
  timeout 25 dumpsys package 2>/dev/null | awk '
    /Package \[/ {
      if (pkg != "") print pkg "\t" lastlab;
      pkg=$0; sub(/^.*Package \[/, "", pkg); sub(/\].*$/, "", pkg);
      lastlab=pkg; next
    }
    tolower($0) ~ /application-label/ {
      lab=$0; sub(/^.*[Aa]pplication-[Ll]abel['"'"' :=]*/, "", lab);
      gsub(/^['"'"']|['"'"']$/, "", lab);
      gsub(/\t/, " ", lab);
      if (lab != "") lastlab=lab;
    }
    END { if (pkg != "") print pkg "\t" lastlab }' > "$tmp" 2>/dev/null
  if [ -s "$tmp" ]; then
    mv -f "$tmp" "$APPS_CACHE" 2>/dev/null
    rm -rf "$APPS_LOCK" 2>/dev/null
    return 0
  fi
  rm -f "$tmp" 2>/dev/null
  rm -rf "$APPS_LOCK" 2>/dev/null
  return 1
}

# 冷启动兜底：pm list 也可能卡（系统繁忙），限时 15s

apps_scan_bg() {
  # 已有任务在跑就不重复起；锁目录超过 5 分钟视为残留
  if [ -d "$APPS_LOCK" ]; then
    local mt now
    mt=$(stat -c '%Y' "$APPS_LOCK" 2>/dev/null); now=$(date +%s)
    case "$mt" in
      ''|*[!0-9]*) ;;
      *) [ $((now - mt)) -lt 300 ] && return 0 ;;
    esac
    rm -rf "$APPS_LOCK" 2>/dev/null
  fi
  mkdir "$APPS_LOCK" 2>/dev/null || return 0
  # 用独立会话起一个新进程，避免 WebUI 的 exec 结束后子进程被回收
  if command -v setsid >/dev/null 2>&1; then
    setsid /system/bin/sh "$0" apps_scan_job >/dev/null 2>&1 &
  else
    ( apps_scan >/dev/null 2>&1 ) >/dev/null 2>&1 &
  fi
}

cmd_apps_all() {
  local mt now
  mkdir -p "$RUN_DIR" 2>/dev/null
  if [ "$1" = "force" ]; then
    apps_scan
    [ -s "$APPS_CACHE" ] && cat "$APPS_CACHE"
    return 0
  fi
  if [ -s "$APPS_CACHE" ]; then
    cat "$APPS_CACHE"
    mt=$(stat -c '%Y' "$APPS_CACHE" 2>/dev/null); now=$(date +%s)
    case "$mt" in
      ''|*[!0-9]*) ;;
      *) [ $((now - mt)) -gt 21600 ] && apps_scan_bg ;;
    esac
    return 0
  fi
  # 冷启动：立刻返回包名（毫秒级），标签由后台任务补齐，下次打开即显示中文名
  timeout 15 pm list packages 2>/dev/null | sed 's/^package://' | while IFS= read -r p; do
    [ -n "$p" ] && printf '%s\t%s\n' "$p" "$p"
  done
  apps_scan_bg
  return 0
}

# 按优先级列出图标候选条目：先小密度（体积小，WebView 传大 base64 容易被截断），
# 再兜底到任意 mipmap/drawable 下的 launcher/icon，最后按文件名猜。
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

# 还原为包内配置：powerd.conf.bak -> powerd.conf
# 安装升级不会覆盖当前配置，包内新配置保存在 .bak，用户主动还原时才生效
cmd_conf_restore() {
  local bak="$MODDIR/powerd.conf.bak"
  [ -f "$bak" ] || err "没有 powerd.conf.bak（未升级过或已还原）"
  cfg_lock || err "配置写入忙，请稍后重试"
  [ -f "$CONF" ] && cp -f "$CONF" "$MODDIR/powerd.conf.prev" 2>/dev/null
  cp -f "$bak" "$CONF" 2>/dev/null || { cfg_unlock; err "写入失败"; }
  chmod 644 "$CONF" 2>/dev/null
  cfg_unlock
  ensure_conf_keys
  echo OK
}

cmd_conf_bak() {
  [ -f "$MODDIR/powerd.conf.bak" ] && echo yes || echo no
}

cmd_diag() {
  echo "moddir=$MODDIR"
  echo "games=$([ -f "$GAMES" ] && grep -vcE '^#|^$' "$GAMES" 2>/dev/null || echo none)"
  echo "apps_cache=$([ -s "$APPS_CACHE" ] && wc -l < "$APPS_CACHE" 2>/dev/null || echo none)"
  echo "icons=$(ls "$RUN_DIR/icons" 2>/dev/null | wc -l)"
  echo "conf=$([ -f "$CONF" ] && echo yes || echo no) bak=$([ -f "$MODDIR/powerd.conf.bak" ] && echo yes || echo no)"
  echo "log=$(_conf_log_file)"
  local _dp=""
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r _dp _ < "$MODDIR/powerd.lock/pid" 2>/dev/null
  echo "pid=$_dp"
  echo "unzip=$(command -v unzip 2>/dev/null || echo none)"
  echo "state=$(sed -n 's/^state=//p' "$RUN_DIR/status" 2>/dev/null)"
}

cmd_restart() {
  local pid="" w=0 rl="$RUN_DIR/restart.lock" _rp="" _st="" _cmd="" _lp=""
  rm -f "$MODDIR/pause"
  # 互斥：连点「重启守护」/ WebUI 与 APP 同时下发时，两个 restart 会互相删对方
  # 刚写的 lock/pid，后起的那个就撞上先起实例的 flock，日志刷
  # "daemon already running"。用 mkdir 做原子锁，并带持有者存活检测，
  # 避免进程被杀后残锁把重启永久堵死。
  if ! mkdir "$rl" 2>/dev/null; then
    [ -f "$rl/pid" ] && read -r _rp < "$rl/pid" 2>/dev/null
    case "$_rp" in ''|*[!0-9]*) _rp="" ;; esac
    if [ -n "$_rp" ] && [ -d "/proc/$_rp" ]; then
      echo "OK 已有重启在进行"
      return 0
    fi
    if [ -z "$_rp" ]; then
      # mkdir 成功到写入 pid 之间有个窗口期，读到空 pid 不能立刻抢锁
      _age=$(( $(date +%s) - $(stat -c %Y "$rl" 2>/dev/null || echo 0) ))
      [ "$_age" -lt 5 ] && { echo "OK 已有重启在进行"; return 0; }
    fi
    rm -rf "$rl" 2>/dev/null
    mkdir "$rl" 2>/dev/null || { echo "OK 已有重启在进行"; return 0; }
  fi
  printf '%s\n' "$$" > "$rl/pid" 2>/dev/null
  # 存活判定必须与 mode_get / 看门狗同口径（走 _daemon_alive：lock 复核 starttime
  # + pidof 兜底 + run/status 心跳）。这里原先自己算一遍、只认 lock 的 starttime：
  # 一旦 lock 里的 starttime 与 /proc 对不上（旧版本写过 lock、C++ 换实现、
  # 模块热更新残留），就会判定「没在跑」→ 不 kill → 删掉 lock/pid → 起新实例
  # → 新实例撞上旧实例持有的 flock → 打印 "daemon already running or lock
  # unavailable"。旧实例始终不被杀，于是每次点重启都只是刷一行日志，
  # 表现为「重启守护无效 / WebUI 一直显示未运行」。
  if _daemon_alive; then
    pid=$(_daemon_pid)
    case "$pid" in
      ''|*[!0-9]*) pid="" ;;
      *)
        # 最后一道防线：发信号前确认这个 pid 确实是守护，不是被复用的别人。
        _cmd=$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null)
        case "$_cmd" in
          *powerd*) ;;
          *) pid="" ;;
        esac
      ;;
    esac
    case "$pid" in
      ''|*[!0-9]*) ;;
      *)
        kill "$pid" 2>/dev/null
        # 等旧实例退出：cleanup 逐个恢复节点可能超过 10s，过早 -9 会中断恢复
        while [ -d "/proc/$pid" ] && [ "$w" -lt 20 ]; do sleep 1; w=$((w+1)); done
        if [ -d "/proc/$pid" ]; then
          kill -9 "$pid" 2>/dev/null
          sleep 1
        fi
        ;;
    esac
  fi
  # 旧实例已退出：仅在没有存活实例时才清 pid 文件。
  # 不能无条件 rm —— C++ 的判重完全依赖这个文件（O_EXCL 创建，不是 flock），
  # 并发重启时会删掉另一个实例刚写好的锁，结果「两个 powerd 同时在跑」，
  # 而且这个活实例从此失去锁，任何一次 start 都能再起一个新实例。
  # 清 lock 只看「lock 里那个 pid 还在不在」，不能用心跳：
  # kill -9 之后 run/status 的 mtime 还在 15s 窗口内，心跳会让 *alive 为真，
  # 于是一份陈旧 lock 被留下，新实例按 O_EXCL 判重会拒绝启动。
  _lp=""
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r _lp _ < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$_lp" in
    ''|*[!0-9]*) rm -f "$MODDIR/powerd.lock/pid" 2>/dev/null ;;
    *) [ -d "/proc/$_lp" ] || rm -f "$MODDIR/powerd.lock/pid" 2>/dev/null ;;
  esac
  # KSU/APatch 的 exec 会话结束时会给子进程发 SIGHUP/SIGTERM，
  # 因此必须 setsid 脱离会话，否则守护刚起来就被带走（表现为"重启失败"）。
  if command -v setsid >/dev/null 2>&1; then
    setsid /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
  else
    nohup /system/bin/sh "$MODDIR/powerd.sh" start </dev/null >/dev/null 2>&1 &
  fi
  # 校验新实例真的起来（旧版不论成败都回 OK，表现为「点了重启没反应」）
  w=0
  while [ "$w" -lt 8 ]; do
    sleep 1; w=$((w+1))
    # 用 _daemon_pid 而不是直接读 lock：lock 里可能还是上一个（失效/诱饵）pid，
    # 直接读会把「别人的进程还活着」当成「重启成功」。
    pid=$(_daemon_pid)
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    [ -d "/proc/$pid" ] && { rm -rf "$rl" 2>/dev/null; echo "OK pid=$pid"; return 0; }
  done
  rm -rf "$rl" 2>/dev/null
  err "守护进程未在 8 秒内启动，请查看日志（$MODDIR/powerd.log）"
}

# 探测调速器：取首个可读 policy 的 scaling_available_governors。
# 各家枚举顺序不同，按「当前在用」优先、其余按可用列表原序返回，前端直接照做选项。
cmd_governors() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq
  local pol node avail cur first="" out=""
  for node in "$CPUFREQ"/policy*/scaling_available_governors; do
    [ -r "$node" ] || continue
    avail=$(cat "$node" 2>/dev/null)
    case "$avail" in ''|*[!A-Za-z0-9_\ -]*) continue ;; esac
    [ -n "$avail" ] || continue
    first=${node%/scaling_available_governors}; first=${first##*/}
    break
  done
  [ -n "$first" ] || { printf '{"policies":[],"governors":[],"current":""}\n'; return 0; }

  # 汇总所有 policy 的可用集合（有的机型各簇列表不同）
  local all="" i
  for node in "$CPUFREQ"/policy*/scaling_available_governors; do
    [ -r "$node" ] || continue
    avail=$(cat "$node" 2>/dev/null)
    case "$avail" in ''|*[!A-Za-z0-9_\ -]*) continue ;; esac
    for i in $avail; do
      case " $all " in *" $i "*) ;; *) all="$all $i" ;; esac
    done
  done
  all="${all# }"

  cur=""
  if [ -r "$CPUFREQ/$first/scaling_governor" ]; then
    read -r cur < "$CPUFREQ/$first/scaling_governor" 2>/dev/null
  fi
  case "$cur" in ''|*[!A-Za-z0-9_-]*) cur="" ;; esac

  # 当前在用排第一，其余保持内核给出的接口顺序
  if [ -n "$cur" ]; then
    out="\"$cur\""
    for i in $all; do [ "$i" = "$cur" ] || out="$out,\"$i\""; done
  else
    for i in $all; do
      if [ -n "$out" ]; then out="$out,\"$i\""; else out="\"$i\""; fi
    done
  fi

  # policy 列表（供前端展示簇数量）
  local plist="" pol
  for node in "$CPUFREQ"/policy*/scaling_governor; do
    [ -r "$node" ] || continue
    pol=${node%/scaling_governor}; pol=${pol##*/}
    if [ -n "$plist" ]; then plist="$plist,\"$pol\""; else plist="\"$pol\""; fi
  done

  printf '{"policies":[%s],"governors":[%s],"current":"%s"}\n' "$plist" "$out" "$cur"
  return 0
}

# 探测调速器可调参数 up_rate_limit_us / down_rate_limit_us。
# 位置因机型而异：policyN/<gov>/*、policyN/*、cpufreq/<gov>/*，逐个试。
# 找不到就返回 present:false，前端整个折叠区隐藏（"有这个参数才可调"）。
# 调速器参数元数据：名称 -> 标签|最小|最大|步进|单位|类型
# 未知参数走兜底（按当前值的量级给区间），保证任何调速器的任何数值参数都能调
gov_param_meta() {
  # 输出格式：min max step unit kind 标签（label 放最后且不含空格；
  # 不用 | 分隔——部分 ROM 的 sh 会把模式里的 | 当特殊字符，${var%%|*} 全吞）
  case "$1" in
    up_threshold)          echo "1 100 1 % int 升频阈值 负载超过该百分比时开始升频" ;;
    down_threshold)        echo "1 99 1 % int 降频阈值 负载低于该百分比时开始降频" ;;
    up_rate_limit_us)      echo "0 200000 500 us int 升频限速 两次升频之间的最小间隔" ;;
    down_rate_limit_us)    echo "0 200000 500 us int 降频限速 两次降频之间的最小间隔" ;;
    sampling_rate)         echo "1000 2000000 1000 us int 采样间隔 每隔多久检测一次CPU负载" ;;
    sampling_rate_min)     echo "1000 2000000 1000 us int 最小采样间隔 采样间隔允许的下限" ;;
    sampling_down_factor)  echo "1 100 1 x int 降频采样倍数 降频后采样间隔的放大倍数 越大降频越慢" ;;
    freq_step)             echo "1 100 1 % int 调频步进 每次调频变化的幅度百分比" ;;
    ignore_nice_load)      echo "0 1 1 - bool 忽略nice负载 不把低优先级后台任务计入CPU负载" ;;
    io_is_busy)            echo "0 1 1 - bool IO计入负载 有磁盘IO等待时按满负载升频" ;;
    boost)                 echo "0 1 1 - bool Boost开关 是否响应性能加速请求" ;;
    fast_switch_enabled)   echo "0 1 1 - bool 快速切换 允许原子上下文中直接切换频率" ;;
    go_hispeed_load)       echo "1 100 1 % int 跳高频负载 负载超过该值时直接跳到高频档" ;;
    hispeed_freq)          echo "0 0 10000 Hz int 高频档位 负载突增时优先跳到的频率" ;;
    min_sample_time)       echo "0 200000 1000 us int 最小停留时间 每个频率至少停留的时长" ;;
    timer_rate)            echo "1000 2000000 1000 us int 定时器周期 轮询负载的周期" ;;
    timer_slack)           echo "0 200000 1000 us int 定时器松弛 空闲时允许的采样延迟" ;;
    target_loads)          echo "1 100 1 % int 目标负载 各频点的目标负载百分比" ;;
    hispeed_load)          echo "1 100 1 % int 跳高频负载 负载超过该值时直接跳到高频档" ;;
    hispeed_cond_freq)     echo "0 0 10000 Hz int 高频条件频率 满足高频条件时锁定的频率" ;;
    adaptive_high_freq)    echo "0 100 1 % int 自适应高频 自适应模式下允许的最高频率占比" ;;
    adaptive_low_freq)     echo "0 100 1 % int 自适应低频 自适应模式下回落的最低频率占比" ;;
    adaptive_level_1)      echo "0 100 1 % int 自适应档位1 自适应调频的第一档频率占比" ;;
    pl)                    echo "0 10 1 - int 预测负载 按预测负载提前调频的强度" ;;
    rtg_boost_freq)        echo "0 0 10000 Hz int RTG提频 渲染线程组提频时使用的频率" ;;
    boost_pulse)           echo "0 200000 1000 us int 提频脉冲 单次 Boost 持续的时长" ;;
    walt_pl)               echo "0 10 1 - int 预测负载 按预测负载提前调频的强度" ;;
    *) echo "" ;;
  esac
}

# 按 policy（调频域）分组列出该调速器全部可调参数
# 参数名 → 配置键：GOV_P_<POLICY>_<NAME>（与 v1.2.5 / C++ 默认值同名）
_gov_cfg_key() { printf 'GOV_P_%s_%s' "$(printf '%s' "$1" | tr 'a-z' 'A-Z')" "$(printf '%s' "$2" | tr 'a-z' 'A-Z')"; }

# 把配置里已有的 GOV_P_* 全部写进内核节点（开关打开时 / 守护未重启时立即生效）
_gov_apply_all() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq pol ck ckpol name v f
  [ "$(_conf_read GOV_TUNE_ENABLED)" = "1" ] || return 0
  if [ -f "$CONF" ]; then
    while IFS='=' read -r ck v; do
      case "$ck" in GOV_P_*) ;; *) continue ;; esac
      v=${v%\r}; v=${v%%#*}; v=$(printf '%s' "$v" | tr -d ' \t\"')
      case "$v" in ''|*[!0-9.-]*) continue ;; esac
      # GOV_P_<POLICY>_<NAME> → policy/name
      case "$ck" in GOV_P_POLICY*) ;; *) continue ;; esac
      pol=$(printf '%s' "${ck#GOV_P_}" | cut -d_ -f1 | tr 'A-Z' 'a-z')
      # 键名里是 POLICY0（大写），用大写形式剥离前缀后再转小写
      ckpol=$(printf '%s' "$pol" | tr 'a-z' 'A-Z')
      name=$(printf '%s' "${ck#GOV_P_${ckpol}_}" | tr 'A-Z' 'a-z')
      [ -d "$CPUFREQ/$pol" ] || continue
      for f in "$CPUFREQ/$pol/$name" "$CPUFREQ/$pol"/*/"$name"; do
        [ -f "$f" ] || continue
        printf '%s\n' "$v" > "$f" 2>/dev/null && break
      done
    done < "$CONF"
  fi
  return 0
}

cmd_gov_tunables() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq
  local gov="$1" base d pol cpus f name val w meta label desc mn mx st unit kind hwmax ck cval show
  local groups=""
  case "$gov" in ''|*[!A-Za-z0-9_-]*) gov="" ;; esac
  # 未指定时读系统当前调速器：与 v1.2.5 一致，参数始终来自"正在运行"的调速器，
  # 而不是模块固定的一套值。
  if [ -z "$gov" ]; then
    gov=$(cat "$CPUFREQ/policy0/scaling_governor" 2>/dev/null)
    case "$gov" in ''|*[!A-Za-z0-9_-]*) printf '{"present":false,"groups":[]}\n'; return 0 ;; esac
  fi

  for base in "$CPUFREQ"/policy*; do
    [ -d "$base" ] || continue
    pol=${base##*/}
    d=""
    [ -d "$base/$gov" ] && d="$base/$gov"
    if [ -z "$d" ]; then
      # 部分机型把参数直接放在 policy 目录下
      for f in up_threshold up_rate_limit_us sampling_rate; do
        [ -e "$base/$f" ] && { d="$base"; break; }
      done
    fi
    [ -n "$d" ] || continue

    cpus=$(cat "$base/affected_cpus" 2>/dev/null | tr ' ' ',')
    hwmax=$(cat "$base/cpuinfo_max_freq" 2>/dev/null)
    case "$hwmax" in ''|*[!0-9]*) hwmax=0 ;; esac

    local params=""
    for f in "$d"/*; do
      [ -f "$f" ] || continue
      name=${f##*/}
      [ -w "$f" ] || continue
      val=$(cat "$f" 2>/dev/null | tr -d '\n\r')
      case "$val" in *[!0-9.-]*) continue ;; esac      # 非数值参数（字符串/数组）跳过
      [ -n "$val" ] || continue

      meta=$(gov_param_meta "$name")
      if [ -n "$meta" ]; then
        mn=""; mx=""; st=""; unit=""; kind=""; label=""; desc=""
        read -r mn mx st unit kind label desc <<EOF
$meta
EOF
      else
        # 兜底：按名称猜类型，区间取当前值的合理倍数
        label=$name; desc=""; unit=""; kind="int"; st=1
        case "$name" in
          *threshold*|*load*|*pct*) label=$name; mn=0; mx=100; unit="%" ;;
          *rate*|*time*|*sample*)   label=$name; mn=0; mx=200000; st=500; unit="us" ;;
          *) mn=0; mx=$(( ${val%.*} * 4 )); [ "$mx" -lt 10 ] && mx=10 ;;
        esac
      fi
      # 整数化区间
      mn=${mn%.*}; mx=${mx%.*}
      # hispeed_freq 上限用本簇硬件最高频
      # 频率类参数上限用本簇硬件最高频；adaptive_* 是百分比，不能套频率上限
      case "$name" in
        adaptive_*) : ;;
        *freq*) [ "$hwmax" -gt 0 ] && mx=$hwmax ;;
      esac

      # 显示值优先取配置（v1.2.5 默认值 / 用户保存值），live 为节点实时值
      ck=$(_gov_cfg_key "$pol" "$name")
      cval=$(_conf_read "$ck")
      case "$cval" in ''|*[!0-9.-]*) cval="" ;; esac
      show=${cval:-$val}
      [ -n "$params" ] && params="$params,"
      params="$params{\"name\":\"$name\",\"path\":\"$f\",\"value\":\"$show\",\"live\":\"$val\",\"label\":\"$label\",\"min\":$mn,\"max\":$mx,\"step\":$st,\"unit\":\"$unit\",\"kind\":\"$kind\",\"desc\":\"$desc\"}"
    done
    [ -n "$params" ] || continue
    [ -n "$groups" ] && groups="$groups,"
    groups="$groups{\"policy\":\"$pol\",\"cpus\":\"$cpus\",\"dir\":\"$d\",\"params\":[$params]}"
  done

  if [ -n "$groups" ]; then
    printf '{"present":true,"groups":[%s]}\n' "$groups"
  else
    printf '{"present":false,"groups":[]}\n'
  fi
  return 0
}

# 写入调速器参数：gov_set <policy> <name> <value>
# 只允许写 policy 目录下真实存在的可调参数节点，值必须是数字且在节点所属目录内
cmd_gov_set() {
  local CPUFREQ=/sys/devices/system/cpu/cpufreq
  local pol="$1" name="$2" val="$3" f found=""
  case "$pol" in ''|*[!A-Za-z0-9_-]*) err "policy 非法" ;; esac
  case "$name" in ''|*[!A-Za-z0-9_-]*) err "参数名非法" ;; esac
  case "$val" in ''|*[!0-9.-]*) err "值必须是数字" ;; esac
  [ -d "$CPUFREQ/$pol" ] || err "policy 不存在"
  # 总开关关闭时不允许修改内核参数（与 WebUI/APP 的开关同一事实源）
  if [ "$(_conf_read GOV_TUNE_ENABLED)" != "1" ]; then
    err "内核参数调整未启用"
  fi

  # 在 policy 下的任意一级子目录里找同名节点（限定一层，防穿越）
  for f in "$CPUFREQ/$pol/$name" "$CPUFREQ/$pol"/*/"$name"; do
    [ -f "$f" ] && { found="$f"; break; }
  done
  [ -n "$found" ] || err "本机没有参数 $name"
  [ -w "$found" ] || err "参数不可写：$name"

  if ! printf '%s\n' "$val" > "$found" 2>/dev/null; then
    err "写入失败：$name"
  fi
  # 持久化：写 powerd.conf 的 GOV_P_<POLICY>_<NAME> 键，守护进程启动时重新应用
  # （sysfs 重启即丢，不落配置的话每次开机都要手动调一遍）
  local ck
  ck="GOV_P_$(printf '%s' "$pol" | tr 'a-z' 'A-Z')_$(printf '%s' "$name" | tr 'a-z' 'A-Z')"
  cfg_lock || err "配置写入忙，请稍后重试"
  if grep -q "^$ck=" "$CONF" 2>/dev/null; then
    sed -i "s|^$ck=.*|$ck=$val|" "$CONF" 2>/dev/null
  else
    last=$(tail -c 1 "$CONF" 2>/dev/null)
    [ -z "$last" ] || [ "$last" = "
" ] || printf '\n' >> "$CONF"
    printf '%s=%s\n' "$ck" "$val" >> "$CONF" 2>/dev/null
  fi
  chmod 644 "$CONF" 2>/dev/null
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


# ---- 限频模式（基础 / 进阶 / 关闭）--------------------------------------
# basic    : 只按 CPU_PCT_* / GPU_PCT 静态封顶（AUX、场景联动关闭）
# advanced : 静态封顶 + AUX 动态调档 + 场景感知
# off      : 停止守护并恢复原始频率（不改配置）
# 守护存活判定：优先读 pid 文件；重启瞬间 pid 文件可能短暂缺失，
# 这里回退到 pidof，避免前端把"正在重启"误判成"未运行"。
_daemon_alive() {
  local pid="" st="" mt age iv win
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid st < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$pid" in ''|*[!0-9]*) pid="" ;; esac
  if [ -n "$pid" ] && [ -d "/proc/$pid" ]; then
    if [ -z "$st" ]; then
      return 0
    fi
    [ "$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)" = "$st" ] && return 0
  fi
  # lock 失效（pid 死了 / PID 被复用 / 目录被清）：按模块绝对路径 + --daemon 的 cmdline 兜底
  pid=$(_pd_pid_by_cmdline)
  [ -n "$pid" ] && return 0
  # 看不到进程（hidepid / 非 root）时用 run/status 心跳兜底
  if [ -f "$RUN_DIR/status" ]; then
    mt=$(stat -c %Y "$RUN_DIR/status" 2>/dev/null)
    case "$mt" in ''|*[!0-9]*) return 1 ;; esac
    iv=$(sed -n 's/^INTERVAL=//p' "$CONF" 2>/dev/null | tr -d ' \r' | tail -1)
    case "$iv" in ''|*[!0-9]*) iv=3 ;; esac
    # 引擎实际周期是 AUX_SAMPLE_MS（毫秒），不是 INTERVAL。
    # 只按 INTERVAL 算窗口时，把采样调大就会出现"进程活着但被判未运行"→ 看门狗反复拉起。
    sm=$(sed -n 's/^AUX_SAMPLE_MS=//p' "$CONF" 2>/dev/null | tr -d ' \r' | tail -1)
    case "$sm" in ''|*[!0-9]*) sm=0 ;; esac
    [ "$sm" -gt 0 ] && [ $(( sm / 1000 )) -gt "$iv" ] && iv=$(( sm / 1000 ))
    win=$(( iv * 3 )); [ "$win" -lt 15 ] && win=15
    age=$(( $(date +%s) - mt ))
    [ "$age" -ge 0 ] && [ "$age" -le "$win" ] && return 0
  fi
  return 1
}

# 看门狗自愈：service.sh 里 setsid 起的看门狗可能没起来（管理器会话清理 /
# setsid 不可用 / 被系统杀），结果守护死了没人拉起。WebUI 与 APP 都会周期性
# 调 mode_get，顺带在这里补一次。用 wd_check 时间戳做 60 秒节流。
_ensure_watchdog() {
  local wd="" now last
  [ -f "$MODDIR/disable" ] && return 0
  wd=$(_conf_read LIMIT_MODE 2>/dev/null)
  [ "$wd" = "off" ] && return 0          # 用户主动关闭限频时不拉起
  wd=""
  [ -f "$RUN_DIR/watchdog.pid" ] && read -r wd < "$RUN_DIR/watchdog.pid" 2>/dev/null
  case "$wd" in ''|*[!0-9]*) wd="" ;; esac
  # 校验 cmdline，避免 PID 复用把「别人的进程」当成看门狗而不补起
  if [ -n "$wd" ] && [ -d "/proc/$wd" ]; then
    case "$(tr '\0' ' ' < "/proc/$wd/cmdline" 2>/dev/null)" in
      *powerd.sh*watchdog*) return 0 ;;
    esac
  fi
  now=$(date +%s)
  last=$(stat -c %Y "$RUN_DIR/wd_check" 2>/dev/null)
  case "$last" in ''|*[!0-9]*) last=0 ;; esac
  [ $((now - last)) -lt 60 ] && return 0
  : > "$RUN_DIR/wd_check" 2>/dev/null
  if command -v setsid >/dev/null 2>&1; then
    setsid /system/bin/sh "$MODDIR/powerd.sh" watchdog </dev/null >/dev/null 2>&1 &
  else
    nohup /system/bin/sh "$MODDIR/powerd.sh" watchdog </dev/null >/dev/null 2>&1 &
  fi
  return 0
}

_daemon_pid() {
  local pid="" st="" p cmd
  [ -f "$MODDIR/powerd.lock/pid" ] && read -r pid st < "$MODDIR/powerd.lock/pid" 2>/dev/null
  case "$pid" in ''|*[!0-9]*) pid="" ;; esac
  # lock 里的 pid 必须「/proc 存在 + starttime 一致」才可信。PID 会被复用：
  # 只判数字就返回，会拿一个已经属于别人的 pid 去 kill —— 误杀无关进程，
  # 而真正的守护没被杀掉，重启照样空转。
  if [ -n "$pid" ] && [ -d "/proc/$pid" ]; then
    if [ -z "$st" ] || [ "$(awk '{print $22}' "/proc/$pid/stat" 2>/dev/null)" = "$st" ]; then
      printf '%s' "$pid"
      return 0
    fi
  fi
  # 回落：只认本模块绝对路径 + --daemon/--restart 的 cmdline（与 _daemon_alive 同口径）
  pid=$(_pd_pid_by_cmdline)
  [ -n "$pid" ] && { printf '%s' "$pid"; return 0; }
  printf '%s' ""
}

# 切换中标记：记录「时间 + 切换前 pid」；pid 一变即视为完成
_switch_mark() { printf '%s %s\n' "$(date +%s)" "$(_daemon_pid)" > "$RUN_DIR/mode_switching" 2>/dev/null; }
_switch_clear() { rm -f "$RUN_DIR/mode_switching" 2>/dev/null; }

# ---- 限频模式 -------------------------------------------------------------
# basic    : 只按 CPU_PCT_* / GPU_PCT 静态封顶（等价于"冻结在封顶值"）
# advanced : 静态封顶 + 辅助调速(AUX) + 场景感知，两者可各自开关
# off      : 停止守护并恢复原始频率
# 模式是显式状态（run/limit_mode），不再由 AUX/SCENE 组合推导。
_MODE_FILE="$RUN_DIR/limit_mode"
_AUXSCENE_PREF="$RUN_DIR/aux_scene.pref"

# 模式以 powerd.conf 的 LIMIT_MODE 为唯一事实源，
# WebUI 与 App 都读它，避免两边各存一份出现「一个开一个关」。
_mode_read() {
  local m=""
  m=$(_conf_read LIMIT_MODE 2>/dev/null)
  # scene（频率接管）也是合法模式：旧版这里不认，会把它显示成「进阶」，
  # 于是「明明开了接管，界面显示进阶」——用户以为没生效。
  case "$m" in basic|advanced|off|scene) printf '%s' "$m"; return 0 ;; esac
  case "$m" in takeover) printf 'scene'; return 0 ;; esac
  # 兼容旧数据：没有该键时用 run/limit_mode，再退回 advanced
  [ -f "$_MODE_FILE" ] && read -r m < "$_MODE_FILE" 2>/dev/null
  case "$m" in basic|advanced|off|scene) printf '%s' "$m" ;; *) printf 'advanced' ;; esac
}

# ── 运行引擎（bin=C++二进制 / sh=脚本）─────────────────────────────────────
# 两套引擎共用同一套 lock 与 run/status，切换 = 改 conf 的 ENGINE 再重启。
engine_read_conf() {
  local v=""
  v=$(_conf_read ENGINE)
  printf 'bin'
}

# 判断一个引擎的可执行文件是否齐全
engine_available() {
  case "$1" in
    *)  [ -x "$MODDIR/bin/powerd" ] && return 0 || return 1 ;;
  esac
}

engine_running() {
  local e=""
  e=$(sed -n 's/^engine=//p' "$RUN_DIR/status" 2>/dev/null | head -1)
  case "$e" in sh|bin) printf '%s' "$e" ;; *) printf '' ;; esac
}

cmd_engine_get() {
  local cur runn avail=""
  cur=$(engine_read_conf)
  runn=$(engine_running)
  engine_available bin && avail="$avail bin"
  printf '{"engine":"%s","running":"%s","available":"%s","alive":%d}\n' \
    "$cur" "$runn" "${avail# }" "$(_daemon_alive && echo 1 || echo 0)"
}

cmd_engine_set() {
  local want="$1" cur
  case "$want" in bin) ;; *) err "只保留 C++ 引擎（ENGINE=bin）" ;; esac
  engine_available "$want" || err "引擎 $want 不可用（缺少可执行文件）"
  cur=$(engine_read_conf)
  if [ "$cur" = "$want" ]; then
    # 引擎没变就不该「停旧起新」：重启本身要停 5~15 秒，用户点同一个引擎
    # 不期望掉一次限频。只有确实没在跑时才顺手拉起来。
    if _daemon_alive; then
      echo OK
      return 0
    fi
    cmd_restart
    return $?
  fi
  cmd_conf_set ENGINE "$want" >/dev/null || err "写入 ENGINE 失败"
  # 切换必须「停旧起新」：两套引擎都要走各自的 cleanup 才能把频率/权限还原干净
  cmd_restart
}

cmd_mode_get() {
  local aux scene st="" switching=0 mt="" mp="" cur="" now=""
  _ensure_watchdog
  st=$(_mode_read)
  aux=$(_conf_read AUX_ENABLED); scene=$(_conf_read SCENE_ENABLED)
  # 不再把「守护没跑」硬映射成 mode=off：那会让用户以为自己选的进阶被重置成关闭。
  # 前端按 alive 单独显示「未运行」，模式仍显示配置值。
  # 切换中：15 秒内且守护 pid 未变化；pid 一变立刻判定完成
  if [ -f "$RUN_DIR/mode_switching" ]; then
    read -r mt mp < "$RUN_DIR/mode_switching" 2>/dev/null
    now=$(date +%s)
    cur=$(_daemon_pid)
    case "$mt" in ''|*[!0-9]*) rm -f "$RUN_DIR/mode_switching" ;; *)
      if [ $((now - mt)) -ge 15 ]; then
        rm -f "$RUN_DIR/mode_switching"
      elif [ -n "$mp" ] && [ "$cur" != "$mp" ]; then
        rm -f "$RUN_DIR/mode_switching"
      elif [ $((now - mt)) -ge 3 ] && [ -z "$mp" ] && [ -z "$cur" ]; then
        rm -f "$RUN_DIR/mode_switching"
      else
        switching=1
      fi
      ;;
    esac
  fi
  local gov=""
  gov=$(_conf_read GOV_TUNE_ENABLED)
  local lmode=""
  lmode=$(_conf_read LIMIT_MODE); [ -n "$lmode" ] || lmode=basic
  printf '{"mode":"%s","limit_mode":"%s","aux":%d,"scene":%d,"gov":%d,"alive":%d,"switching":%d}\n' \
    "$st" "$lmode" "$([ "$aux" = 1 ] && echo 1 || echo 0)" "$([ "$scene" = 1 ] && echo 1 || echo 0)" \
    "$([ "$gov" = 1 ] && echo 1 || echo 0)" \
    "$(_daemon_alive && echo 1 || echo 0)" "$switching"
}

cmd_mode_set() {
  local m="$1" pa="" ps=""
  case "$m" in
    basic)
      # 记录当前辅助/场景偏好，便于切回进阶时恢复
      pa=$(_conf_read AUX_ENABLED); ps=$(_conf_read SCENE_ENABLED)
      printf 'AUX=%s\nSCENE=%s\n' "${pa:-1}" "${ps:-1}" > "$_AUXSCENE_PREF" 2>/dev/null
      cmd_conf_set LIMIT_MODE basic >/dev/null
      cmd_conf_set STRATEGY dynamic >/dev/null
      cmd_conf_set AUX_ENABLED 0 >/dev/null
      cmd_conf_set SCENE_ENABLED 0 >/dev/null
      ;;
    advanced|smart)
      cmd_conf_set LIMIT_MODE advanced >/dev/null
      if [ "$m" = "smart" ]; then
        cmd_conf_set STRATEGY smart >/dev/null
      else
        cmd_conf_set STRATEGY dynamic >/dev/null
      fi
      pa=1; ps=1
      if [ -f "$_AUXSCENE_PREF" ]; then
        local a="" sc=""
        a=$(sed -n 's/^AUX=//p' "$_AUXSCENE_PREF" 2>/dev/null)
        sc=$(sed -n 's/^SCENE=//p' "$_AUXSCENE_PREF" 2>/dev/null)
        case "$a" in 0|1) pa=$a ;; esac
        case "$sc" in 0|1) ps=$sc ;; esac
      fi
      cmd_conf_set AUX_ENABLED "$pa" >/dev/null
      cmd_conf_set SCENE_ENABLED "$ps" >/dev/null
      ;;
    scene)
      # 频率接管（LIMIT_MODE=scene）：每簇 min+max 都归引擎，等价 Scene 的「动态调频」
      _switch_mark
      cmd_conf_set LIMIT_MODE scene >/dev/null
      # 窗口下限来自 AUX 目标 + profile 每簇下限：AUX 关掉窗口会退化成纯上限
      cmd_conf_set AUX_ENABLED 1 >/dev/null
      ps=1
      if [ -f "$_AUXSCENE_PREF" ]; then
        ps=$(sed -n 's/^SCENE=//p' "$_AUXSCENE_PREF" 2>/dev/null)
        case "$ps" in 0|1) ;; *) ps=1 ;; esac
      fi
      cmd_conf_set SCENE_ENABLED "$ps" >/dev/null
      ;;
    off)
      cmd_conf_set LIMIT_MODE off >/dev/null
      rm -f "$MODDIR/pause"
      _switch_mark
      setsid /system/bin/sh -c "POWERD_MKSH=1 /system/bin/sh '$MODDIR/powerd.sh' stop >/dev/null 2>&1" </dev/null >/dev/null 2>&1 &
      echo OK
      return 0
      ;;
    *)
      err "模式非法（basic|advanced|scene|off）"
      ;;
  esac
  # 配置已改：后台重启守护，接口立刻返回
  _switch_mark
  setsid /system/bin/sh -c "POWERD_MKSH=1 /system/bin/sh '$MODDIR/powerd.sh' restart >/dev/null 2>&1" </dev/null >/dev/null 2>&1 &
  echo OK
}

# 异步应用：配置已改好后由前端触发，不阻塞、不等重启完成
cmd_apply_async() {
  _switch_mark
  setsid /system/bin/sh -c "POWERD_MKSH=1 /system/bin/sh '$MODDIR/powerd.sh' restart >/dev/null 2>&1" </dev/null >/dev/null 2>&1 &
  echo OK
}

require_root
_log_api "${1:-none}"

# ---- 风驰（hmbird/scx）参数 ----
FENGCHI_CONF="$MODDIR/fengchi.conf"

feng_label() {
  case "$1" in
    target_loads) echo "目标负载" ;;
    mul_tl) echo "多段目标负载（mul_tl）" ;;
    soft_freq_min) echo "软下限" ;;
    soft_freq_max) echo "软上限" ;;
    soft_freq_min_ua) echo "软下限 UA" ;;
    soft_freq_max_ua) echo "软上限 UA" ;;
    apply_freq_immediately) echo "立即生效" ;;
    up_threshold) echo "升频阈值" ;;
    down_threshold) echo "降频阈值" ;;
    freq_step) echo "调频步进" ;;
    sampling_rate) echo "采样间隔" ;;
    busy_pct) echo "busy 百分比" ;;
    feature) echo "feature 位掩码" ;;
    frame_per_sec) echo "每秒帧数" ;;
    highres_tick_enable) echo "高精度 tick" ;;
    lpm_disallow_window) echo "LPM 禁止窗口" ;;
    qos_min_boost_khz) echo "QoS 最低提升(kHz)" ;;
    scx_enabled) echo "SCX 使能" ;;
    topapp_boost) echo "前台 boost" ;;
    uclamp_ctrl) echo "uclamp 控制" ;;
    *) echo "$1" ;;
  esac
}

feng_minmax() {
  case "$1" in
    busy_pct|topapp_boost|uclamp_ctrl) echo "0 100 1" ;;
    feature) echo "0 255 1" ;;
    frame_per_sec) echo "0 240 1" ;;
    highres_tick_enable|scx_enabled) echo "0 1 1" ;;
    lpm_disallow_window) echo "0 100000 1" ;;
    qos_min_boost_khz) echo "0 5000000 1000" ;;
    *) echo "0 1000000 1" ;;
  esac
}

feng_desc() {
  case "$1" in
    target_loads) echo "目标负载：负载达到该百分比才升频，越高越保守；hmbird 常用 90/100" ;;
    mul_tl) echo "多段目标负载曲线，格式如 1;22:75;45:78;68:80" ;;
    up_threshold) echo "升频阈值（%）：负载超过该值才升频" ;;
    down_threshold) echo "降频阈值（%）：负载低于该值才降频" ;;
    freq_step) echo "调频步进（%）：每次升降频变化的频率档比例" ;;
    sampling_rate) echo "采样间隔（微秒）：间隔越大调频越迟钝、越省电" ;;
    soft_freq_min) echo "软下限：参与调频的最低频率，可写数值或 0" ;;
    soft_freq_max) echo "软上限：参与调频的最高频率，可写数值或 max" ;;
    soft_freq_min_ua) echo "软下限 UA 参数，-1 表示不限制" ;;
    soft_freq_max_ua) echo "软上限 UA 参数，-1 表示不限制" ;;
    apply_freq_immediately) echo "立即应用频率：1 写入后立刻生效，0 等下一次调度" ;;
    busy_pct) echo "hmbird-II busy 百分比" ;;
    *) echo "" ;;
  esac
}

feng_default() {
  case "$1:$2" in
    hmbird:target_loads) echo 90 ;;
    hmbird:apply_freq_immediately) echo 1 ;;
    hmbird:soft_freq_min) echo 0 ;;
    hmbird:soft_freq_max) echo max ;;
    hmbird:soft_freq_min_ua|hmbird:soft_freq_max_ua) echo -1 ;;
    hmbird:mul_tl) echo "" ;;
    scx:target_loads) echo 80 ;;
    scx:up_threshold) echo 90 ;;
    scx:down_threshold) echo 80 ;;
    scx:freq_step) echo 1 ;;
    scx:sampling_rate) echo 8000 ;;
    *) echo "" ;;
  esac
}
feng_saved() {
  [ -f "$FENGCHI_CONF" ] || { echo ""; return; }
  grep -m1 "^${1}=" "$FENGCHI_CONF" 2>/dev/null | sed 's/^[^=]*=//'
}

cmd_fengchi_get() {
  local C=/sys/devices/system/cpu/cpufreq L=/sys/devices/system/cpu/bus_dcvs/LLCC
  local base pol gov name f val desc firstg=1 firstp have_hmbird=0 have_scx=0 avail
  printf '{"groups":['
  for gov in hmbird scx; do
    for base in "$C"/policy*; do
      [ -d "$base/$gov" ] || continue
      pol=${base##*/}
      [ "$gov" = hmbird ] && have_hmbird=1
      [ "$gov" = scx ] && have_scx=1
      printf '%s{"id":"%s_%s","label":"%s · %s","scope":"policy","policy":"%s","gov":"%s","params":[' \
        "$([ "$firstg" = 1 ] || echo ,)" "$pol" "$gov" "$gov" "$pol" "$pol" "$gov"
      firstg=0; firstp=1
      for name in target_loads up_threshold down_threshold freq_step sampling_rate mul_tl soft_freq_min soft_freq_max soft_freq_min_ua soft_freq_max_ua apply_freq_immediately; do
        f="$base/$gov/$name"
        [ -f "$f" ] || continue
        val=$(cat "$f" 2>/dev/null | tr -d '\n\r')
        [ -n "$val" ] || continue
        desc=$(feng_desc "$name")
        [ "$firstp" = 1 ] || printf ','
        firstp=0
        printf '{"id":"%s:%s:%s","name":"%s","scope":"policy","policy":"%s","gov":"%s","label":"%s","value":"%s","type":"text","desc":"%s"}' \
          "$pol" "$gov" "$name" "$name" "$pol" "$gov" "$(feng_label "$name")" "$(jesc "$val")" "$(jesc "$desc")"
      done
      printf ']}'
    done
  done
  # 未激活的 governor：仍展示参考参数，值取 fengchi.conf 或脚本默认
  avail=$(cat "$C/policy0/scaling_available_governors" 2>/dev/null)
  for gov in hmbird scx; do
    case " $avail " in *" $gov "*) ;; *) continue ;; esac
    [ "$gov" = hmbird ] && [ "$have_hmbird" = 1 ] && continue
    [ "$gov" = scx ] && [ "$have_scx" = 1 ] && continue
    case "$gov" in
      hmbird) plist="target_loads mul_tl soft_freq_min soft_freq_max soft_freq_min_ua soft_freq_max_ua apply_freq_immediately" ;;
      scx) plist="target_loads up_threshold down_threshold freq_step sampling_rate" ;;
    esac
    for base in "$C"/policy*; do
      [ -d "$base" ] || continue
      pol=${base##*/}
      printf '%s{"id":"%s_%s","label":"%s · %s（未激活）","scope":"policy","policy":"%s","gov":"%s","pending":1,"params":[' \
        "$([ "$firstg" = 1 ] || echo ,)" "$pol" "$gov" "$gov" "$pol" "$pol" "$gov"
      firstg=0; firstp=1
      for name in $plist; do
        f="$base/$gov/$name"; val=$(feng_saved "$f")
        [ -n "$val" ] || val=$(feng_default "$gov" "$name")
        [ "$firstp" = 1 ] || printf ','
        firstp=0
        printf '{"id":"%s:%s:%s","name":"%s","scope":"policy","policy":"%s","gov":"%s","label":"%s","value":"%s","type":"text","desc":"%s"}' \
          "$pol" "$gov" "$name" "$name" "$pol" "$gov" "$(feng_label "$name")" "$(jesc "$val")" "$(jesc "$(feng_desc "$name")")"
      done
      printf ']}'
    done
  done
  # LLCC 最大频率（参考 llcc.sh）
  if [ -d "$L" ]; then
    f=$(ls "$L"/*/max_freq 2>/dev/null | head -1)
    if [ -n "$f" ]; then
      val=$(cat "$f" 2>/dev/null | tr -d '\n\r')
      opts=$(cat "$L/available_frequencies" 2>/dev/null | tr '\n' ' ')
      desc="LLCC 最大频率（Hz）。可选：$opts；写入所有 LLCC max_freq 并锁定 0444"
      printf '%s{"id":"llcc:max_freq","label":"LLCC 最大频率","scope":"llcc","policy":"","gov":"","params":[{"id":"llcc:max_freq","name":"max_freq","scope":"llcc","policy":"","gov":"","label":"LLCC 最大频率","value":"%s","type":"text","desc":"%s"}]}' \
        "$([ "$firstg" = 1 ] || echo ,)" "$val" "$(jesc "$desc")"
      firstg=0
    fi
  fi
  printf ']}\n'
}

cmd_fengchi_set() {
  local scope="$1" pol="$2" gov="$3" name="$4" val="$5" f ck
  local L=/sys/devices/system/cpu/bus_dcvs/LLCC
  case "$scope" in ii|policy|llcc) ;; *) err "scope 非法" ;; esac
  case "$name" in ''|*[!A-Za-z0-9_]*) err "参数名非法" ;; esac
  printf '%s' "$val" | grep -Eq '^[A-Za-z0-9.;:_-]+$' || err "参数值含非法字符"
  if [ "$scope" = llcc ]; then
    [ "$name" = max_freq ] || err "LLCC 只支持 max_freq"
    case "$val" in ''|*[!0-9]*) err "LLCC 频率必须是数字" ;; esac
    f=$(ls "$L"/*/max_freq 2>/dev/null | head -1)
    [ -n "$f" ] || err "本机没有 LLCC max_freq"
    for f in "$L"/*/max_freq; do
      chmod 644 "$f" 2>/dev/null
      printf '%s\n' "$val" > "$f" 2>/dev/null || err "写入失败：$f"
      chmod 444 "$f" 2>/dev/null
    done
    [ -f "$FENGCHI_CONF" ] || : > "$FENGCHI_CONF"
    grep -q '^LLCC_MAX_FREQ=' "$FENGCHI_CONF" 2>/dev/null \
      && sed -i "s|^LLCC_MAX_FREQ=.*|LLCC_MAX_FREQ=$val|" "$FENGCHI_CONF" 2>/dev/null \
      || printf 'LLCC_MAX_FREQ=%s\n' "$val" >> "$FENGCHI_CONF"
    echo OK; return 0
  fi
  if [ "$scope" = ii ]; then
    case "$name" in busy_pct|feature|frame_per_sec|highres_tick_enable|lpm_disallow_window|qos_min_boost_khz|scx_enabled|topapp_boost|uclamp_ctrl) ;; *) err "未知 hmbird-II 参数" ;; esac
    f=/proc/sys/hmbird_II/$name
  else
    case "$pol" in policy[0-9]*) ;; *) err "policy 非法" ;; esac
    case "$gov" in hmbird|scx) ;; *) err "governor 非法" ;; esac
    case "$name" in target_loads|mul_tl|soft_freq_min|soft_freq_max|soft_freq_min_ua|soft_freq_max_ua|apply_freq_immediately|up_threshold|down_threshold|freq_step|sampling_rate) ;; *) err "未知 governor 参数" ;; esac
    f=/sys/devices/system/cpu/cpufreq/$pol/$gov/$name
  fi
  if [ ! -f "$f" ]; then
    [ "$scope" = policy ] || err "节点不存在：$f"
    [ -f "$FENGCHI_CONF" ] || : > "$FENGCHI_CONF"
    grep -q "^${f}=" "$FENGCHI_CONF" 2>/dev/null \
      && sed -i "s|^${f}=.*|${f}=${val}|" "$FENGCHI_CONF" 2>/dev/null \
      || printf '%s=%s\n' "$f" "$val" >> "$FENGCHI_CONF"
    echo OK; return 0
  fi
  [ -w "$f" ] || { chmod 644 "$f" 2>/dev/null; }
  printf '%s\n' "$val" > "$f" 2>/dev/null || err "写入失败"
  ck="$f=$val"
  [ -f "$FENGCHI_CONF" ] || : > "$FENGCHI_CONF"
  grep -q "^${f}=" "$FENGCHI_CONF" 2>/dev/null \
    && sed -i "s|^${f}=.*|${ck}|" "$FENGCHI_CONF" 2>/dev/null \
    || printf '%s\n' "$ck" >> "$FENGCHI_CONF"
  chmod 644 "$FENGCHI_CONF" 2>/dev/null
  echo OK
}

cmd_fengchi_available() {
  local C=/sys/devices/system/cpu/cpufreq base gov avail found=""
  for base in "$C"/policy*; do
    [ -d "$base" ] || continue
    avail=$(cat "$base/scaling_available_governors" 2>/dev/null)
    for gov in hmbird scx; do
      case " $avail " in *" $gov "*) case " $found " in *" $gov "*) ;; *) found="$found $gov" ;; esac ;; esac
    done
  done
  found="${found# }"
  [ -n "$found" ] || { [ -d /proc/sys/hmbird_II ] && [ -d /proc/game_opt ] && found="hmbird"; }
  if [ -n "$found" ]; then
    printf '{"available":1,"governors":"%s"}\n' "$found"
  else
    printf '{"available":0,"governors":""}\n'
  fi
}


# ---- 场景包名管理 ----
scene_conf_key() {
  case "$1" in
    media) echo SCENE_MEDIA_PKGS ;;
    music) echo SCENE_MUSIC_PKGS ;;
    social) echo SCENE_SOCIAL_PKGS ;;
    reading) echo SCENE_READING_PKGS ;;
    navigation) echo SCENE_NAV_PKGS ;;
    camera) echo SCENE_CAMERA_PKGS ;;
    *) echo "" ;;
  esac
}
scene_pkgs_write() {
  local key="$1" value="$2"
  cfg_lock || err "配置写入忙，请稍后重试"
  if grep -q "^$key=" "$CONF" 2>/dev/null; then
    sed -i "s|^$key=.*|$key=$value|" "$CONF" 2>/dev/null
  else
    printf '%s=%s\n' "$key" "$value" >> "$CONF"
  fi
  chmod 644 "$CONF" 2>/dev/null
  cfg_unlock
  notify_reload
}
cmd_scene_pkgs_get() {
  local first=1 sc key v
  printf '{'
  for sc in media music social reading navigation camera; do
    key=$(scene_conf_key "$sc"); v=$(_conf_read "$key")
    [ "$first" = 1 ] || printf ','
    first=0
    printf '"%s":"%s"' "$sc" "$(jesc "$v")"
  done
  printf '}\n'
}
cmd_scene_pkg_add() {
  local sc="$1" pkg="$2" key cur out="" p
  key=$(scene_conf_key "$sc"); [ -n "$key" ] || err "场景非法"
  valid_pkg "$pkg" || err "包名非法"
  cur=$(_conf_read "$key")
  case " $cur " in *" $pkg "*) echo OK; return 0 ;; esac
  out="$cur"
  [ -n "$out" ] && out="$out "
  out="${out}$pkg"
  scene_pkgs_write "$key" "$out"
  echo OK
}
cmd_scene_pkg_del() {
  local sc="$1" pkg="$2" key cur out="" p
  key=$(scene_conf_key "$sc"); [ -n "$key" ] || err "场景非法"
  valid_pkg "$pkg" || err "包名非法"
  cur=$(_conf_read "$key")
  for p in $cur; do [ "$p" = "$pkg" ] && continue; out="$out $p"; done
  scene_pkgs_write "$key" "${out# }"
  echo OK
}


# ── 深度睡眠 ───────────────────────────────────────────────────────────────
DS_CONF_NAME=dsleep.conf
_cm_ds_pid() {
  local pid=""
  [ -f "$RUN_DIR/dsleep.pid" ] && read -r pid < "$RUN_DIR/dsleep.pid" 2>/dev/null
  case "$pid" in ''|*[!0-9]*) pid="" ;; esac
  [ -n "$pid" ] && [ -d "/proc/$pid" ] && { echo "$pid"; return 0; }
  echo ""
}

# 名单条目：一行一条 white=/push=（SOC 格式），也兼容逗号串
_ds_list_raw() {
  [ -f "$MODDIR/$DS_CONF_NAME" ] || return 0
  sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$MODDIR/$DS_CONF_NAME" 2>/dev/null \
    | sed 's/[[:space:]]*#.*$//' | tr -d '\r' | tr ',' '\n' \
    | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | grep -v '^$' | sort -u
}

# 包名 → 中文名（先查内置名单注释，再查系统应用名兜底表）
_ds_label() {
  local pkg="$1" lab=""
  for f in "$MODDIR/ds_white.conf" "$MODDIR/ds_labels.conf"; do
    [ -f "$f" ] || continue
    lab=$(awk -v p="$pkg" -F'=' '$1==p { v=$2; gsub(/^[[:space:]]+|[[:space:]]+$/,"",v); print v; exit }' "$f" 2>/dev/null)
    [ -n "$lab" ] && break
  done
  [ -n "$lab" ] || lab="$pkg"
  printf '%s' "$lab"
}

_ds_json_arr() {   # _ds_json_arr white|push
  local key="$1" out="" pkg lab
  while IFS= read -r pkg; do
    [ -n "$pkg" ] || continue
    case "$pkg" in *[!A-Za-z0-9._:]*) continue ;; esac
    lab=$(_ds_label "${pkg%%:*}")
    [ -n "$out" ] && out="$out,"
    out="$out{\"pkg\":\"$pkg\",\"label\":\"$lab\"}"
  done <<EOF
$(_ds_list_raw "$key")
EOF
  printf '[%s]' "$out"
}

cmd_ds_get() {
  local en pid st doze w p
  en=$(sed -n 's/^[[:space:]]*enable[[:space:]]*=[[:space:]]*//p' "$MODDIR/$DS_CONF_NAME" 2>/dev/null | tr -d ' \r' | tail -1)
  case "$en" in 0|1) ;; *) en=1 ;; esac
  pid=$(_cm_ds_pid)
  st="off"; [ -n "$pid" ] && st="idle"
  [ -f "$RUN_DIR/ds_state" ] && st=$(tr -d ' \r\n' < "$RUN_DIR/ds_state" 2>/dev/null)
  [ -n "$pid" ] || st="off"
  doze=$(timeout 2 dumpsys deviceidle get deep 2>/dev/null | head -1 | tr -d ' \r\n' | head -c 16)
  w=$(_ds_json_arr white)
  p=$(_ds_json_arr push)
  printf '{"enable":%s,"white":%s,"push":%s,"pid":"%s","state":"%s","doze":"%s"}\n' \
    "${en:-1}" "$w" "$p" "$pid" "$st" "$doze"
}

# 单条增删：ds_add <white|push> <pkg[:proc]>
cmd_ds_add() {
  local key="$1" pkg="$2" f="$MODDIR/$DS_CONF_NAME"
  case "$key" in white|push) ;; *) err "未知名单（white|push）" ;; esac
  case "$pkg" in ''|*[!A-Za-z0-9._:]*) err "包名非法" ;; esac
  [ -f "$f" ] || printf '# 深度睡眠配置\n' > "$f" 2>/dev/null
  _ds_list_raw "$key" | grep -Fxq -- "$pkg" && { echo OK; return 0; }
  cfg_lock || err "配置写入忙，请稍后重试"
  printf '%s=%s\n' "$key" "$pkg" >> "$f" 2>/dev/null
  cfg_unlock
  chmod 0644 "$f" 2>/dev/null
  echo OK
}

cmd_ds_del() {
  local key="$1" pkg="$2" f="$MODDIR/$DS_CONF_NAME"
  case "$key" in white|push) ;; *) err "未知名单（white|push）" ;; esac
  case "$pkg" in ''|*[!A-Za-z0-9._:]*) err "包名非法" ;; esac
  [ -f "$f" ] || { echo OK; return 0; }
  cfg_lock || err "配置写入忙，请稍后重试"
  awk -v k="$key" -v p="$pkg" '
    { line=$0; sub(/^[[:space:]]*/,"",line)
      if (index(line, k"=") == 1) {
        v=substr(line, length(k)+2); sub(/[[:space:]]*#.*$/,"",v); gsub(/[[:space:]]/,"",v)
        n=split(v, a, ","); keep=""
        for (i=1;i<=n;i++) if (a[i] != p && a[i] != "") keep = keep (keep==""?"":",") a[i]
        if (keep == "") next
        print k"="keep; next
      }
      print
    }' "$f" > "$f.tmp" 2>/dev/null && mv -f "$f.tmp" "$f"
  cfg_unlock
  chmod 0644 "$f" 2>/dev/null
  echo OK
}

# 开关（保留旧接口）：ds_set enable 0|1
cmd_ds_set() {
  local k="$1" v="$2" f="$MODDIR/$DS_CONF_NAME" pid
  case "$k" in enable) ;; *) err "该接口只接受 enable（名单用 ds_add/ds_del）" ;; esac
  case "$v" in 0|1) ;; *) err "值非法（0/1）" ;; esac
  [ -f "$f" ] || printf '# 深度睡眠配置\n' > "$f" 2>/dev/null
  cfg_lock || err "配置写入忙，请稍后重试"
  if grep -q "^[[:space:]]*enable[[:space:]]*=" "$f" 2>/dev/null; then
    sed -i "s|^[[:space:]]*enable[[:space:]]*=.*|enable=$v|" "$f" 2>/dev/null
  else
    printf 'enable=%s\n' "$v" >> "$f" 2>/dev/null
  fi
  cfg_unlock
  chmod 0644 "$f" 2>/dev/null
  # 守护的生命周期由 powerd 管：这里只写开关，10 秒内生效
  # （关掉时 powerd 会在下一轮停掉正在跑的深睡守护并还原）
  echo OK
}

cmd_ds_state() {
  local pid doze
  pid=$(_cm_ds_pid)
  doze=$(timeout 2 dumpsys deviceidle get deep 2>/dev/null | head -1 | tr -d ' \r\n' | head -c 16)
  printf '{"running":%s,"pid":"%s","doze":"%s"}\n' \
    "$([ -n "$pid" ] && echo true || echo false)" "$pid" "$doze"
}

case "$1" in
  ping) cmd_ping ;;
  status) cmd_status ;;
  log) cmd_log "$2" ;;
  monitor) cmd_monitor ;;
  events) cmd_events "$2" ;;
  conf_get) cmd_conf_get ;;
  smart_info) cmd_smart_info ;;
  conf_set) cmd_conf_set "$2" "$3" ;;
  conf_restore) cmd_conf_restore ;;
  conf_bak) cmd_conf_bak ;;
  diag) cmd_diag ;;
  apps_scan_job) apps_scan ;;
  games_list) cmd_games_list ;;
  games_add) cmd_games_add "$2" ;;
  games_del) cmd_games_del "$2" ;;
  apps_all) cmd_apps_all "$2" ;;
  app_icon) cmd_app_icon "$2" ;;
  clusters) cmd_clusters ;;
  governors) cmd_governors ;;
  gov_tunables) cmd_gov_tunables "$2" ;;
  gov_set) cmd_gov_set "$2" "$3" "$4" ;;
  fengchi_available) cmd_fengchi_available ;;
  scene_pkgs_get) cmd_scene_pkgs_get ;;
  scene_pkg_add) cmd_scene_pkg_add "$2" "$3" ;;
  scene_pkg_del) cmd_scene_pkg_del "$2" "$3" ;;
  fengchi_tunables) cmd_fengchi_get ;;
  fengchi_set) cmd_fengchi_set "$2" "$3" "$4" "$5" "$6" ;;
  restart) cmd_restart ;;
  mode_get) cmd_mode_get ;;
  mode_set) cmd_mode_set "$2" ;;
  engine_get) cmd_engine_get ;;
  engine_set) cmd_engine_set "$2" ;;
  apply_async) cmd_apply_async ;;
  ds_get) cmd_ds_get ;;
  ds_set) cmd_ds_set "$2" "$3" ;;
  ds_add) cmd_ds_add "$2" "$3" ;;
  ds_del) cmd_ds_del "$2" "$3" ;;
  ds_state) cmd_ds_state ;;
  about) cmd_about ;;
  *) err "未知命令" ;;
esac
