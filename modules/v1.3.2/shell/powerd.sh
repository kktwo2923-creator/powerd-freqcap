#!/system/bin/sh

# By Ktwo
# 自适配动态限频守护进程 v1.2.3
# 常态按百分比锁定 CPU/GPU 上限，游戏前台自动放开。

# 已在 mksh 下运行时直接跳过 1 秒的 $SECONDS 兼容性实测
if [ -z "${KSH_VERSION:-}" ] && [ -z "$POWERD_MKSH" ]; then
  SECONDS=0
  sleep 1
  if [ "${SECONDS:-0}" -lt 1 ] 2>/dev/null; then
    export POWERD_MKSH=1
    exec /system/bin/sh "$0" "$@"
  fi
fi
SECONDS=0

MODDIR=${0%/*}
# 无路径前缀调用（如 cd 模块目录后 sh powerd.sh stop）时 ${0%/*} 等于 $0，回退当前目录
case "$MODDIR" in "$0") MODDIR=. ;; esac
# 本脚本放在 <模块>/shell/ 下，但配置/锁/状态都在模块根目录。
# 由分发器 powerd.sh 调用时用 POWERD_MODDIR 显式传入，单独调用时按 ../ 上推。
if [ -n "${POWERD_MODDIR:-}" ]; then
  MODDIR=$POWERD_MODDIR
elif [ -f "$MODDIR/../powerd.conf" ] && [ ! -f "$MODDIR/powerd.conf" ]; then
  MODDIR=$(cd "$MODDIR/.." 2>/dev/null && pwd) || MODDIR=${MODDIR%/shell}
fi
CR=$(printf '\r')
LOG_FILE="$MODDIR/powerd.log"
LOG_MAX_BYTES="${LOG_MAX_BYTES:-262144}"
STATE_FILE="$MODDIR/state"
STATE=""                     # 内存态镜像：主循环每轮都要读状态，避免 fork cat
LOCK_DIR="$MODDIR/powerd.lock"
GAME_LIST="$MODDIR/games.txt"
RUN_DIR="$MODDIR/run"            # 状态快照与 GPU 恢复记录
GPU_JOURNAL="$RUN_DIR/gpu.saved"
GAME_PERM_JOURNAL="$RUN_DIR/game_perms.saved"  # 游戏放权时的原始权限记录（mode + uid:gid）
CPU_PERM_JOURNAL="$RUN_DIR/cpu_perms.saved"    # CPU 节点原始权限记录（防 chmod 644 覆盖丢失）
STATUS_FILE="$RUN_DIR/status"
ORIG_GOVS_FILE="$RUN_DIR/orig_govs"  # 调速器原始值持久化（防 kill -9 丢失）
ORIG_CPU_MAXS_FILE="$RUN_DIR/orig_cpu_maxs"  # CPU 上限原始值持久化（同理）
OUR_CPU_MAXS_FILE="$RUN_DIR/our_cpu_maxs"    # 模块自己写过的 CPU 上限值（还原时比对用）
PAUSE_FILE="$MODDIR/pause"
GPU_RESULT=unknown
GPU_MODEL=""              # GPU 型号名（状态显示用，与二进制引擎的 gpu_result 对齐）
GPU_OK=0                     # detect_gpu 成功（有可写节点或 pwrlevel）才置 1
CPUFREQ="$SYSFS_PREFIX/sys/devices/system/cpu/cpufreq"
GPFX="$SYSFS_PREFIX"   # GPU 节点前缀（与 CPU 同源，便于在非设备环境做端到端验证）

GPU=""
GPU_TABLE_DIR=""
GPU_MIN=""
GPU_NORMAL=""
GPU_MAX_HZ=""
GPU_PCT="${GPU_PCT:-38}"
GPU_BOOST_CONTROL="${GPU_BOOST_CONTROL:-1}"

INTERVAL="${INTERVAL:-3}"
# ---- 游戏态变量 ----
APPLIED_GAME_PKG=""
GAME_REENTER=0
GAME_PKG=""            # 当前前台游戏包名
GAME_PKGS=""           # games.txt 包名集合，带 mtime 缓存
GAME_PKGS_MTIME=""
GAME_PKGS_LOADED=""
GAME_MISSING_SINCE=""
GAME_LAST_SEEN=0       # 最后一次判定为游戏态的 $SECONDS
NOW_SEC=0              # 本轮 $SECONDS（单调秒）
FG_APPS=""             # 最近一次前台探测结果（包名）
FG_SLEEP=0             # 最近一次探测：1=息屏
FG_PROBE_TS=-100       # 探测时刻（$SECONDS），用于复用 2 秒内的结果
SCREEN_OFF_MULT=3      # 息屏轮询倍数：息屏不可能有前台游戏，降低巡检频率
BACKLIGHT_NODE=""      # 背光亮度节点：息屏且亮度为 0 时零 fork 跳过 dumpsys
BACKLIGHT_SLEEP_OK=0   # 是否已校准“息屏时背光节点读数为 0”
BACKLIGHT_SKIPS=0      # 背光快判连续命中次数，满 BACKLIGHT_SKIP_MAX 次强制 dumpsys 兜底
# 2 次：OLED 息屏背光恒 0 时，最坏 ~30s 强制真探测一次（旧的 6 次要拖到 ~90s）
BACKLIGHT_SKIP_MAX=2
GRACE_LOGGED=0         # 本次宽限是否已记过日志，避免每轮刷屏
LAST_STATUS=""         # 上次发布的状态文本，内容不变就不重写 status 文件
SLEEP_TICKS=0          # 连续息屏轮数，用于两段式节流
# 游戏退出迟滞（秒）：前台检测暂失后保持解锁的时长，超时才复位
GAME_EXIT_GRACE_SEC="${GAME_EXIT_GRACE_SEC:-10}"
# 游戏进入后等待风驰调速器接管的检测时间（秒）；超时仍非风驰则写入默认游戏调速器
FENGCHI_DETECT_SEC="${FENGCHI_DETECT_SEC:-1}"

# ---- 日用辅助调速 / 游戏 FAS ----
AUX_ENABLED="${AUX_ENABLED:-0}"
AUX_UP="${AUX_UP:-70}"
AUX_DOWN="${AUX_DOWN:-45}"
AUX_FLOOR="${AUX_FLOOR:-30}"
# ---- 辅助调速进阶（与 C++ 版语义一致）----
# AUX_STEP_UP/DOWN : 单次换档步数（负载 >= up+10 时升档翻倍）
# AUX_HYST         : 降档滞回，>0 时负载需 <= down-hyst 才降档
# AUX_PRIME_BIAS   : prime 簇升档阈值上浮（大核更难被抬高）
# AUX_TEMP_C       : CPU 超过该温度无条件降档（0=关闭）
AUX_STEP_UP="${AUX_STEP_UP:-1}"
AUX_STEP_DOWN="${AUX_STEP_DOWN:-1}"
AUX_HYST="${AUX_HYST:-0}"
AUX_PRIME_BIAS="${AUX_PRIME_BIAS:-5}"
AUX_TEMP_C="${AUX_TEMP_C:-0}"
AUX_PRIME_POL=""
AUX_TEMP_MAX=0
AUX_PID=""
AUX_SKIP_LOGGED=0
AUX_ACTIVE=0
AUX_TICK=0
AUX_POLICIES=""
BASE_CAPS=""
# ── SoC 基线档案（profiles/<SoC>.toml，与二进制引擎同源同语义）──────────
PROFILE_AUTO="${PROFILE_AUTO:-1}"
PROFILE_DIR="${PROFILE_DIR:-}"
PROFILE_GOV_PARAMS="${PROFILE_GOV_PARAMS:-1}"
PROFILE_LOADED=0
PROFILE_SOC=""
PROFILE_SOFT=""
PROFILE_GOV_ROWS=""
SCENE_ENABLED="${SCENE_ENABLED:-1}"
SCENE_INTERACTIVE_PCT="${SCENE_INTERACTIVE_PCT:-75}"
SCENE_STATIC_PCT="${SCENE_STATIC_PCT:-25}"
SCENE_MEDIA_PCT="${SCENE_MEDIA_PCT:-44}"
SCENE_MUSIC_PCT="${SCENE_MUSIC_PCT:-40}"
SCENE_SOCIAL_PCT="${SCENE_SOCIAL_PCT:-55}"
SCENE_READING_PCT="${SCENE_READING_PCT:-55}"
SCENE_NAV_PCT="${SCENE_NAV_PCT:-85}"
SCENE_CAMERA_PCT="${SCENE_CAMERA_PCT:-60}"
SCENE_MIN_DWELL_SEC="${SCENE_MIN_DWELL_SEC:-10}"
SCENE_BIG_OFFSET="${SCENE_BIG_OFFSET:-5}"
TOP_SHAVE="${TOP_SHAVE:-0}"
TOP_SHAVE_PROTECT_PRIME="${TOP_SHAVE_PROTECT_PRIME:-1}"
SCENE_MEDIA_PKGS="${SCENE_MEDIA_PKGS:-com.ss.android.ugc.aweme com.smile.gifmaker com.kuaishou.nebula tv.danmaku.bili com.bilibili.app.in com.tencent.qqlive com.youku.phone com.qiyi.video com.netflix.mediaclient com.ss.android.article.video com.tencent.weishi com.kuaishou.app com.mgtv.tv com.cmcc.cmvideo com.sohu.sohuvideo com.youku.kubao com.disney.disneyplus com.google.android.youtube tv.danmaku.bilibilihd com.ss.android.ugc.aweme.lite com.hunantv.imgo.activity com.phoenix.read com.phoenix.read.oversea.gp com.dz.hmjc com.jz.xpdj com.kwai.theater}"
SCENE_MUSIC_PKGS="${SCENE_MUSIC_PKGS:-com.netease.cloudmusic com.tencent.qqmusic cn.kuwo.player com.kugou.android com.spotify.music com.apple.android.music com.luna.music com.migu.music fm.xiami.main com.ting.mp3.android com.ximalaya.ting.android com.lizhi.fm fm.qingting.qtradio cmccwm.mobilemusic com.ximalaya.ting.lite com.yibasan.lizhifm}"
SCENE_SOCIAL_PKGS="${SCENE_SOCIAL_PKGS:-com.tencent.mm com.tencent.mobileqq com.tencent.tim com.alibaba.android.rimet com.ss.android.lark com.sina.weibo com.xingin.xhs com.zhihu.android com.baidu.tieba com.immomo.momo com.soul.android cn.soulapp.android com.tencent.wework com.yixin.b com.p1.mobile.putong com.douban.frodo com.ruguoapp.jike com.hupu.games}"
SCENE_READING_PKGS="${SCENE_READING_PKGS:-io.legado.app.release com.kingsoft.moffice_pro com.tencent.weread com.qidian.QDReader com.qq.reader com.dragon.read com.kmxs.reader com.chaozh.iReaderFree com.baidu.yuedu com.zongheng.reader com.jingdong.app.reader com.unicom.zworeader com.xs.fm}"
SCENE_NAV_PKGS="${SCENE_NAV_PKGS:-com.baidu.BaiduMap com.autonavi.minimap com.google.android.apps.maps com.here.app.maps}"
SCENE_CAMERA_PKGS="${SCENE_CAMERA_PKGS:-com.oplus.camera com.android.camera com.oneplus.camera com.google.android.GoogleCamera}"
SCENE_CUR=""
SCENE_SINCE=0
AUX_SAMPLE_SEC=2
AUX_MIN_DWELL=4
AUX_GOV_CHECK=15
AUX_LAST_SAMPLE=0
AUX_LAST_GOV=0
AUX_CFG="$RUN_DIR/aux.conf"
GAME_TAKEOVER="${GAME_TAKEOVER:-auto}"
# ---- 限频模式（basic/advanced/off）----
# basic: 只按 CPU_PCT_*/GPU_PCT 静态封顶 + 游戏接管，关掉场景与辅助调速
# advanced: 全功能
# off: 不做任何限频（守护仍活着，便于 WebUI/APP 切回来）
LIMIT_MODE="${LIMIT_MODE:-advanced}"
# ---- 游戏态兜底（小窗/分屏/画中画/后台存活）----
# GAME_KEEP_VISIBLE: 屏幕上还有游戏的可见窗口就算游戏态
# GAME_KEEP_BG     : 游戏进程还活着且未被 cached 也算游戏态（默认关，容易卡在游戏态）
# GAME_BG_OOM_MAX  : 后台进程 oom_score_adj 上限，>= 该值视为已退出（默认 200 = PERCEPTIBLE）
# GAME_BG_IGNORE   : 后台判定忽略的包（空格分隔），厂商游戏中心常驻内存
# 调速器内核参数总开关（与二进制引擎同名同语义）
GOV_TUNE_ENABLED="${GOV_TUNE_ENABLED:-0}"
# 深度睡眠：熄屏满 DS_IDLE_SEC 秒 + 未充电 + 非游戏时 fork deep_sleep.sh，
# 亮屏/插电/进游戏立刻撤销（与二进制引擎同一份脚本、同一套逻辑）
DS_IDLE_SEC="${DS_IDLE_SEC:-60}"
DS_ENABLED=1
DS_CFG_TS=0
DS_PID=""
DS_OFF_SINCE=0
DS_SCRIPT="$MODDIR/deep_sleep.sh"
GAME_KEEP_VISIBLE="${GAME_KEEP_VISIBLE:-1}"
GAME_KEEP_BG="${GAME_KEEP_BG:-0}"
GAME_BG_OOM_MAX="${GAME_BG_OOM_MAX:-200}"
GAME_BG_IGNORE="${GAME_BG_IGNORE:-com.oplus.games}"
VIS_GAME_HIT=""
VIS_GAME_TS=-100
GAME_MODE_ACTIVE=""
FAS_SUPPRESSED=0
FAS_SUPPRESS_FILE="$RUN_DIR/fas_suppress.saved"
FENGCHI_FILE="$MODDIR/fengchi.conf"
FAS_TARGET_FPS="${FAS_TARGET_FPS:-60}"
FAS_MARGIN_FPS="${FAS_MARGIN_FPS:-1}"
FAS_TEMP_C="${FAS_TEMP_C:-85}"
FAS_MODE="${FAS_MODE:-powersave}"
FAS_PID=""
FAS_CFG="$RUN_DIR/fas-games.toml"
FAS_USER_CFG="/sdcard/Android/fas-rs/games.toml"
FAS_USER_BAK="$RUN_DIR/fas-games.user.bak"
FAS_BIN="$MODDIR/bin/fas-rs"
FAS_ACTIVE=0
FAS_OK=0
FAS_FAILED=0
FAS_TS=0

CPU_CAPS=""
POLICIES=""                  # policy 名列表（由 CPU_CAPS 派生，启动时算一次）
WL_EFF=""
ORIG_CPU_MAXS=""
ORIG_GPU_MAX=""
ORIG_GPU_MIN=""
GPU_MIN_TARGET=""    # 压回基准（Hz）：优先启动时读到的原值，其次硬件最低档
ORIG_GPU_PWRLEVEL=""
LOCK_OWNED=0
RESTORING=0                # 1=正在还原：此期间不得再产生新的权限快照
UNCLEAN_EXIT=0             # 1=本次启动发现上次是异常退出（lock 残留/快照残留）

ORIG_GOVS=""
ORIG_GOVS_READY=0
GOV_APPLY=""         # GOV_P_* 配置累积：POLICY0_UP_THRESHOLD=80 ...（启动时应用）

# 时间戳：mksh 的 printf '%(…)T' 内建取时间，省去 fork date；不支持时回退
TS_FAST=0
_ts_probe=$(printf '%(%H:%M:%S)T' -1 2>/dev/null)
case "$_ts_probe" in
  *%*) TS_FAST=0 ;;
  ?*)  TS_FAST=1 ;;
esac
unset _ts_probe

ts_now() {
  if [ "$TS_FAST" = "1" ]; then
    printf '%(%Y-%m-%d %H:%M:%S)T' -1
  else
    date '+%Y-%m-%d %H:%M:%S'
  fi
}

LOG_COUNT=0
trim_log() {
  # 每 25 次 log 调用才检查一次文件大小，避免每次 fork wc/tail/awk
  LOG_COUNT=$((LOG_COUNT + 1))
  [ $((LOG_COUNT % 25)) -ne 1 ] && return 0
  local size
  [ -f "$LOG_FILE" ] || return 0
  size=$(wc -c < "$LOG_FILE" 2>/dev/null)
  case "$size" in ''|*[!0-9]*) return 0 ;; esac
  [ "$size" -le "$LOG_MAX_BYTES" ] && return 0
  # Drop the potentially partial first line; stderr must follow the new inode.
  if tail -c "$((LOG_MAX_BYTES / 2))" "$LOG_FILE" 2>/dev/null | \
     LC_ALL=C awk 'NR > 1' > "$LOG_FILE.tmp.$$" && mv "$LOG_FILE.tmp.$$" "$LOG_FILE"; then
    exec 2>>"$LOG_FILE"
  fi
}

log() {
  trim_log
  if [ "$TS_FAST" = "1" ]; then
    printf '[%(%H:%M:%S)T] %s\n' -1 "$*" >> "$LOG_FILE"
  else
    printf '[%s] %s\n' "$(date '+%H:%M:%S')" "$*" >> "$LOG_FILE"
  fi
}

# ---- 配置解析：白名单 KEY=VALUE，绝不 source ----
# 旧版直接 source，WebUI 写入的半过滤值会以 root 执行（配置注入）。
soc_hw_caps() {
  # 内置机型频率表（原 powerd.conf 的 case 块），conf 中 HW_CAPS/HW_GPU_MAX 可覆盖
  case "$SOC" in
    sm8850|sm8850p)  : "${HW_CAPS:=policy0:3628800 policy6:4608000}"; : "${HW_GPU_MAX:=1200000000}" ;;
    sm8750|sm8750p)  : "${HW_CAPS:=policy0:3532800 policy6:4320000}"; : "${HW_GPU_MAX:=1200000000}" ;;
    sm8845|sm8845p)  : "${HW_CAPS:=policy0:3321600 policy6:3436800}"; : "${HW_GPU_MAX:=900000000}" ;;
    sm8650|sm8650p)  : "${HW_CAPS:=policy0:2265600 policy2:3187200 policy5:2956800 policy7:3302400}"; : "${HW_GPU_MAX:=900000000}" ;;
    sm8550|sm8550p)  : "${HW_CAPS:=policy0:2016000 policy6:2707200}"; : "${HW_GPU_MAX:=680000000}" ;;
    sm7675|sm7675p)  : "${HW_CAPS:=policy0:1900800 policy6:2611200}"; : "${HW_GPU_MAX:=660000000}" ;;
    mt6993*)         : ;;   # 天玑 9500：无固定表，全自适配
    mt6991*)         : "${HW_CAPS:=policy0:2400000 policy4:3300000 policy7:3730000}"; : "${HW_GPU_MAX:=1508000000}" ;;
    mt6989*)         : "${HW_CAPS:=policy0:2000000 policy4:2850000 policy7:3250000}"; : "${HW_GPU_MAX:=1300000000}" ;;
  esac
}

load_conf() {
  local line key val
  [ -f "$MODDIR/powerd.conf" ] || return 0
  while IFS= read -r line || [ -n "$line" ]; do
    line=${line%$CR}
    case "$line" in ''|'#'*) continue ;; esac
    case "$line" in *=*) ;; *) continue ;; esac
    key=${line%%=*}
    val=${line#*=}
    # 去引号与行内注释（兼容 CPU_PCT_BIG=55   # 注释 这种既有写法）
    case "$val" in
      \"*\") val=${val#\"}; val=${val%\"} ;;
      *) case "$val" in *" #"*) val=${val%% \#*} ;; esac ;;
    esac
    case "$key" in
      INTERVAL|GAME_EXIT_GRACE_SEC|FENGCHI_DETECT_SEC|CPU_PCT_BIG|CPU_PCT_MID2|CPU_PCT_MID|CPU_PCT_LITTLE|GPU_PCT|GPU_BOOST_CONTROL|AUX_ENABLED|AUX_UP|AUX_DOWN|AUX_FLOOR|AUX_STEP_UP|AUX_STEP_DOWN|AUX_HYST|AUX_PRIME_BIAS|AUX_TEMP_C|FAS_TARGET_FPS|FAS_MARGIN_FPS|FAS_TEMP_C|SCENE_ENABLED|SCENE_INTERACTIVE_PCT|SCENE_STATIC_PCT|SCENE_MEDIA_PCT|SCENE_MUSIC_PCT|SCENE_SOCIAL_PCT|SCENE_READING_PCT|SCENE_NAV_PCT|SCENE_CAMERA_PCT|SCENE_MIN_DWELL_SEC|SCENE_BIG_OFFSET|TOP_SHAVE|TOP_SHAVE_PROTECT_PRIME|GAME_KEEP_VISIBLE|GAME_KEEP_BG|GAME_BG_OOM_MAX)
        case "$val" in *[!0-9]*) val=${val%%[!0-9]*} ;; esac
        [ -n "$val" ] || continue
        eval "$key=\$val"
        ;;
      LIMIT_MODE)
        case "$val" in basic|advanced|off) LIMIT_MODE=$val ;; esac
        ;;
      PROFILE_AUTO|PROFILE_GOV_PARAMS)
        case "$val" in 0|1) eval "$key=\$val" ;; esac
        ;;
      PROFILE_DIR)
        # 目录只允许落在模块目录内
        case "$val" in ''|*..*) continue ;; esac
        PROFILE_DIR=$val
        ;;
      GOV_TUNE_ENABLED)
        case "$val" in 0|1) GOV_TUNE_ENABLED=$val ;; esac
        ;;
      DS_IDLE_SEC)
        case "$val" in ''|*[!0-9]*) ;; *) DS_IDLE_SEC=$val ;; esac
        ;;
      GAME_BG_IGNORE|SCENE_MEDIA_PKGS|SCENE_MUSIC_PKGS|SCENE_SOCIAL_PKGS|SCENE_READING_PKGS|SCENE_NAV_PKGS|SCENE_CAMERA_PKGS)
        # 包名列表：只允许字母数字点下划线空格冒号
        case "$val" in *[!A-Za-z0-9._:\ -]*) continue ;; esac
        eval "$key=\$val"
        ;;
      CPU_GOVERNOR)
        case "$val" in ''|*[!A-Za-z0-9_-]*) continue ;; esac
        CPU_GOVERNOR=$val
        ;;
      GAME_TAKEOVER)
        case "$val" in auto|system|fas) GAME_TAKEOVER=$val ;; fengchi) GAME_TAKEOVER=system ;; esac
        ;;
      FAS_MODE)
        case "$val" in powersave|balance|performance|fast) FAS_MODE=$val ;; esac
        ;;
      LOG_FILE)
        # 日志只允许落在模块目录内，禁止 .. 与特殊字符（防任意文件读 / 任意文件截断）
        case "$val" in
          "$MODDIR"/*)
            case "$val" in *..*|*[!A-Za-z0-9._/-]*) continue ;; esac
            LOG_FILE=$val
            ;;
        esac
        ;;
      HW_CAPS)
        case "$val" in *[!0-9a-z_:\ ]*) continue ;; esac
        HW_CAPS=$val
        ;;
      HW_GPU_MAX)
        case "$val" in ''|*[!0-9]*) continue ;; esac
        HW_GPU_MAX=$val
        ;;
      GOV_P_*)
        # 调速器参数持久化（GOV_P_POLICY0_UP_THRESHOLD=80）：
        # 键名转回 policy+参数名，值必须为数字；应用时节点不存在则跳过
        case "$key" in
          GOV_P_[A-Z0-9]*_[A-Z0-9_]*)
            case "$val" in *[!0-9.-]*) continue ;; esac
            GOV_APPLY="$GOV_APPLY ${key#GOV_P_}=$val"
            ;;
        esac
        ;;
    esac
  done < "$MODDIR/powerd.conf"
}

init_conf() {
  # 与 powerd.conf 一致：优先 ro.soc.model（如 sm8850/mt6991），回退 ro.board.platform
  SOC=$(getprop ro.soc.model 2>/dev/null | tr 'A-Z' 'a-z')
  [ -n "$SOC" ] || SOC=$(getprop ro.board.platform 2>/dev/null | tr 'A-Z' 'a-z')
  soc_hw_caps
  load_conf
}

validate_pct() {
  local name="$1" value="$2" fallback="$3"
  case "$value" in
    ''|*[!0-9]*) log "WARN: $name=$value 非法，使用默认值 $fallback"; eval "$name=$fallback"; return ;;
  esac
  if [ "$value" -lt 1 ] || [ "$value" -gt 100 ]; then
    log "WARN: $name=$value 超出 1..100，使用默认值 $fallback"
    eval "$name=$fallback"
  fi
}

validate_config() {
  # 限频模式：basic 等价于「只静态封顶 + 游戏接管」，off 表示不限频
  case "$LIMIT_MODE" in
    basic)    SCENE_ENABLED=0; AUX_ENABLED=0 ;;
    off)      SCENE_ENABLED=0; AUX_ENABLED=0 ;;
    advanced) ;;
    *) LIMIT_MODE=advanced ;;
  esac
  case "$AUX_STEP_UP" in ''|*[!0-9]*) AUX_STEP_UP=1 ;; esac
  [ "$AUX_STEP_UP" -lt 1 ] && AUX_STEP_UP=1
  [ "$AUX_STEP_UP" -gt 4 ] && AUX_STEP_UP=4
  case "$AUX_STEP_DOWN" in ''|*[!0-9]*) AUX_STEP_DOWN=1 ;; esac
  [ "$AUX_STEP_DOWN" -lt 1 ] && AUX_STEP_DOWN=1
  [ "$AUX_STEP_DOWN" -gt 4 ] && AUX_STEP_DOWN=4
  case "$AUX_HYST" in ''|*[!0-9]*) AUX_HYST=0 ;; esac
  [ "$AUX_HYST" -gt 20 ] && AUX_HYST=20
  case "$AUX_PRIME_BIAS" in ''|*[!0-9]*) AUX_PRIME_BIAS=5 ;; esac
  [ "$AUX_PRIME_BIAS" -gt 20 ] && AUX_PRIME_BIAS=20
  case "$AUX_TEMP_C" in ''|*[!0-9]*) AUX_TEMP_C=0 ;; esac
  [ "$AUX_TEMP_C" -gt 95 ] && AUX_TEMP_C=95
  case "$GAME_BG_OOM_MAX" in ''|*[!0-9]*) GAME_BG_OOM_MAX=200 ;; esac
  validate_pct CPU_PCT_BIG "${CPU_PCT_BIG:-}" 55
  validate_pct CPU_PCT_MID2 "${CPU_PCT_MID2:-}" 50
  validate_pct CPU_PCT_MID "${CPU_PCT_MID:-}" 48
  validate_pct CPU_PCT_LITTLE "${CPU_PCT_LITTLE:-}" 60
  validate_pct GPU_PCT "${GPU_PCT:-}" 38
  case "$GPU_BOOST_CONTROL" in 0|1) ;; *) GPU_BOOST_CONTROL=1 ;; esac
  case "$INTERVAL" in ''|*[!0-9]*) INTERVAL=5 ;; esac
  [ "$INTERVAL" -lt 2 ] && INTERVAL=2
  [ "$INTERVAL" -gt 60 ] && INTERVAL=60
  case "$GAME_EXIT_GRACE_SEC" in ''|*[!0-9]*) GAME_EXIT_GRACE_SEC=10 ;; esac
  [ "$GAME_EXIT_GRACE_SEC" -lt "$INTERVAL" ] && GAME_EXIT_GRACE_SEC=$INTERVAL
  [ "$GAME_EXIT_GRACE_SEC" -gt 300 ] && GAME_EXIT_GRACE_SEC=300
  case "$FENGCHI_DETECT_SEC" in ''|*[!0-9]*) FENGCHI_DETECT_SEC=1 ;; esac
  [ "$FENGCHI_DETECT_SEC" -gt 10 ] && FENGCHI_DETECT_SEC=10
}

# 进程启动时刻（/proc/<pid>/stat 第 22 字段）：PID 复用后仅凭 /proc/$pid 会误判存活。
proc_starttime() {
  local st
  st=$(awk '{print $22}' "/proc/$1/stat" 2>/dev/null)
  case "$st" in ''|*[!0-9]*) echo "" ;; *) echo "$st" ;; esac
}

write_lock_pid() {
  printf '%s %s\n' "$$" "$(proc_starttime $$)" > "$LOCK_DIR/pid"
}

acquire_lock() {
  if mkdir "$LOCK_DIR" 2>/dev/null; then
    write_lock_pid
    LOCK_OWNED=1
    return 0
  fi
  local owner="" ost=""
  [ -f "$LOCK_DIR/pid" ] && read -r owner ost < "$LOCK_DIR/pid" 2>/dev/null
  if [ -n "$owner" ] && [ -d "/proc/$owner" ]; then
    case "$ost" in
      ''|*[!0-9]*) echo "powerd already running pid=$owner" >&2; return 1 ;;
    esac
    [ "$(proc_starttime "$owner")" = "$ost" ] && {
      echo "powerd already running pid=$owner" >&2; return 1; }
  fi
  rm -rf "$LOCK_DIR" 2>/dev/null
  mkdir "$LOCK_DIR" 2>/dev/null || return 1
  write_lock_pid
  LOCK_OWNED=1
}

release_lock() {
  [ "$LOCK_OWNED" = "1" ] || return 0
  local cur_pid=""
  [ -f "$LOCK_DIR/pid" ] && read -r cur_pid _ < "$LOCK_DIR/pid" 2>/dev/null
  if [ "$cur_pid" = "$$" ]; then
    rm -f "$LOCK_DIR/pid"
    rmdir "$LOCK_DIR" 2>/dev/null || true
  fi
  LOCK_OWNED=0
}

# ---- CPU 节点权限快照 ----
# 旧版一律 chmod 644，原本 444/640 的节点停止后永久变 644。首次 chmod 前记录原 mode。
cpu_perm_snap() {
  local node="$1" mode path found=0
  # 还原期间禁止快照，否则清理掉的 journal 会被重新写出，永久残留
  [ "$RESTORING" = "1" ] && return 0
  [ -e "$node" ] || return 0
  if [ -f "$CPU_PERM_JOURNAL" ]; then
    while read -r path mode; do
      [ "$path" != "$node" ] || { found=1; break; }
    done < "$CPU_PERM_JOURNAL"
  fi
  [ "$found" = "1" ] && return 0
  mode=$(stat -c '%a' "$node" 2>/dev/null)
  case "$mode" in ''|*[!0-7]*) return 0 ;; esac
  [ "$mode" = "644" ] && return 0
  mkdir -p "$RUN_DIR" 2>/dev/null
  printf '%s %s\n' "$node" "$mode" >> "$CPU_PERM_JOURNAL" 2>/dev/null
}

restore_cpu_perms() {
  # 逐条还原，失败条目保留；全部成功才删 journal（与 GPU journal 同语义）
  local node mode keep="" failed=0 n=0
  [ -f "$CPU_PERM_JOURNAL" ] || return 0
  while read -r node mode; do
    n=$((n + 1))
    if [ -e "$node" ] && chmod "$mode" "$node" 2>/dev/null; then
      continue
    fi
    failed=1
    keep="$keep$node $mode
"
  done < "$CPU_PERM_JOURNAL"
  if [ "$failed" = "0" ] || [ "$n" = "0" ]; then
    rm -f "$CPU_PERM_JOURNAL" 2>/dev/null
  else
    printf '%s' "$keep" > "$CPU_PERM_JOURNAL" 2>/dev/null
    log 'WARN: CPU 权限恢复未完成，保留快照，下次启动重试'
  fi
  return 0
}

detect_backlight() {
  local n
  BACKLIGHT_NODE=""
  BACKLIGHT_SLEEP_OK=0
  for n in \
    /sys/class/leds/lcd-backlight/brightness \
    /sys/class/backlight/panel0-backlight/brightness \
    /sys/class/backlight/panel1-backlight/brightness \
    /sys/class/backlight/*/brightness; do
    [ -r "$n" ] && { BACKLIGHT_NODE="$n"; break; }
  done
}

# 注意：mksh 算术为 32 位有符号整型，GPU 频率(Hz)参与乘法会溢出，必须用 awk
validate_hw_gpu_max() {
  local table_max="$1"
  case "$HW_GPU_MAX" in ''|*[!0-9]*) HW_GPU_MAX=""; return ;; esac
  if [ "$HW_GPU_MAX" -gt $(awk -v t="$table_max" 'BEGIN{printf "%.0f", t*120/100}') ] || \
     [ "$HW_GPU_MAX" -lt $(awk -v t="$table_max" 'BEGIN{printf "%.0f", t*80/100}') ]; then
    log "WARN: 配置 GPU max=$HW_GPU_MAX 与实机=$table_max 不符，改用实机值"
    HW_GPU_MAX=""
  fi
}

filter_hw_caps() {
  local item pol freq actual filtered=""
  for item in $HW_CAPS; do
    pol=${item%:*}; freq=${item##*:}
    [ -e "$CPUFREQ/$pol/cpuinfo_max_freq" ] || {
      log "WARN: 配置 policy $pol 不存在，跳过"
      continue
    }
    case "$freq" in ''|0|*[!0-9]*) continue ;; esac
    actual=$(cat "$CPUFREQ/$pol/cpuinfo_max_freq" 2>/dev/null)
    case "$actual" in ''|0|*[!0-9]*)
      log "WARN: $pol 硬件最高频不可用，跳过配置覆盖"
      continue ;;
    esac
    if [ "$freq" -ne "$actual" ]; then
      log "WARN: $pol 配置最高频=$freq 与实机=$actual 不符，改用实机值"
      continue
    fi
    filtered="$filtered $pol:$freq"
  done
  HW_CAPS="${filtered# }"
}

snap_freq() {
  # 只向下吸附到频点表：封顶语义要求实际值永远 <= 预期
  local pol="$1" want="$2" tbl f best=0
  case "$want" in ''|0|*[!0-9]*) echo "$want"; return ;; esac
  tbl="$CPUFREQ/$pol/scaling_available_frequencies"
  if [ -r "$tbl" ]; then
    for f in $(cat "$tbl" 2>/dev/null); do
      case "$f" in ''|*[!0-9]*) continue ;; esac
      [ "$f" -le "$want" ] && [ "$f" -gt "$best" ] && best=$f
    done
  fi
  [ "$best" -gt 0 ] && echo "$best" || echo "$want"
}

# ------------------- GPU 探测（高通 + MTK 双支持） -------------------
detect_gpu() {
  local avail f gpumax gpumax_is_mhz=0
  # GPU 型号：优先 kgsl 的 gpu_model（本机是 Adreno840v2），退回 gpu_model_name
  GPU_MODEL=""
  for _m in "$GPFX/sys/class/kgsl/kgsl-3d0/gpu_model" "$GPFX/sys/class/kgsl/kgsl-3d0/gpu_model_name"; do
    [ -r "$_m" ] || continue
    GPU_MODEL=$(cat "$_m" 2>/dev/null | tr -d '\r\n')
    [ -n "$GPU_MODEL" ] && break
  done
  GPU=""; GPU_MIN=""; GPU_NORMAL=""; GPU_IS_MHZ=0; GPU_MIN_IS_MHZ=0
  GPU_FREQS=""; GPU_PWRLEVEL=""; GPU_PWRLEVEL_NORMAL=""
  GPU_MAX_HZ=""
  GPU_MIN_HZ=""
  GPU_TABLE_DIR=""
  GPU_PLATFORM=""

  # 频率表探测：高通优先（Hz 或 freq_table_mhz），之后 MTK Mali devfreq
  for avail in \
    "$GPFX/sys/class/kgsl/kgsl-3d0/gpu_available_frequencies" \
    "$GPFX/sys/class/devfreq/3d00000.qcom,kgsl-3d0/available_frequencies" \
    "$GPFX/sys/class/devfreq/5000000.qcom,kgsl-3d0/available_frequencies" \
    "$GPFX/sys/class/devfreq/2c00000.qcom,kgsl-3d0/available_frequencies" \
    "$GPFX/sys/class/kgsl/kgsl-3d0/devfreq/available_frequencies" \
    "$GPFX/sys/class/devfreq/48000000.mali/available_frequencies" \
    "$GPFX/sys/class/devfreq/13000000.mali/available_frequencies" \
    "$GPFX/sys/class/devfreq/mtk-mali/available_frequencies" \
    "$GPFX/sys/class/devfreq/gpufreq/available_frequencies" \
    "$GPFX/sys/class/devfreq/mali0/available_frequencies" \
    "$GPFX/sys/class/misc/mali0/device/devfreq/available_frequencies" \
    "$GPFX/sys/devices/platform/soc/13000000.mali/devfreq/available_frequencies" \
    "$GPFX/sys/devices/platform/13000000.mali/devfreq/available_frequencies" \
    "$GPFX/sys/class/devfreq/3d00000.qcom,kgsl-3d0/freq_table_mhz" \
    "$GPFX/sys/class/devfreq/5000000.qcom,kgsl-3d0/freq_table_mhz" \
    "$GPFX/sys/class/kgsl/kgsl-3d0/freq_table_mhz"; do
    GPU_FREQS=$(cat "$avail" 2>/dev/null | tr ' ' '\n' | grep -E '^[0-9]+$')
    [ -n "$GPU_FREQS" ] || continue
    case "$avail" in *freq_table_mhz) gpumax_is_mhz=1 ;; *) gpumax_is_mhz=0 ;; esac
    # 记住频率表目录：控制节点优先取同一 devfreq 设备，避免两者不匹配
    GPU_TABLE_DIR=${avail%/*}
    break
  done
  [ -n "$GPU_FREQS" ] || { log "WARN: 未找到 GPU 可用频率表，跳过 GPU 限频"; return 1; }

  if [ "$gpumax_is_mhz" = "1" ]; then
    GPU_FREQS=$(printf '%s\n' $GPU_FREQS | awk '{printf "%.0f\n", $1 * 1000000}')
  else
    # 自动判定 Hz / kHz / MHz：最大频 < 10000 视为 MHz；10000..10000000 视为 kHz
    local _mx
    _mx=$(printf '%s\n' $GPU_FREQS | sort -rn | head -1)
    if [ -n "$_mx" ] && [ "$_mx" -lt 10000 ]; then
      GPU_FREQS=$(printf '%s\n' $GPU_FREQS | awk '{printf "%.0f\n", $1 * 1000000}')
    elif [ -n "$_mx" ] && [ "$_mx" -lt 10000000 ]; then
      GPU_FREQS=$(printf '%s\n' $GPU_FREQS | awk '{printf "%.0f\n", $1 * 1000}')
    fi
  fi
  GPU_FREQS=$(printf '%s\n' "$GPU_FREQS" | grep -E '^[0-9]+$')
  gpumax=$(printf '%s\n' $GPU_FREQS | sort -rn | head -1)
  GPU_MAX_HZ=$gpumax
  GPU_MIN_HZ=$(printf '%s\n' "$GPU_FREQS" | sort -n | head -1)
  validate_hw_gpu_max "$gpumax"

  GPU_NORMAL=$(awk -v m="$gpumax" -v p="${GPU_PCT:-38}" 'BEGIN{printf "%.0f", m*p/100}')
  [ -n "$HW_GPU_MAX" ] && GPU_NORMAL=$(awk -v m="$HW_GPU_MAX" -v p="${GPU_PCT:-38}" 'BEGIN{printf "%.0f", m*p/100}')

  local gpu_best=0
  for f in $GPU_FREQS; do
    [ "$f" -le "$GPU_NORMAL" ] && [ "$f" -gt "$gpu_best" ] && gpu_best=$f
  done
  [ "$gpu_best" -gt 0 ] && GPU_NORMAL=$gpu_best

  # pwrlevel 仅高通 KGSL 有
  local idx=0 pwrlvl=0
  if [ -e "$GPFX/sys/class/kgsl/kgsl-3d0/max_pwrlevel" ]; then
    for f in $(printf '%s\n' $GPU_FREQS | sort -rn); do
      [ "$f" -le "$GPU_NORMAL" ] && { pwrlvl=$idx; break; }
      idx=$(( idx + 1 ))
    done
    GPU_PWRLEVEL_NORMAL=$pwrlvl
    GPU_PWRLEVEL="$GPFX/sys/class/kgsl/kgsl-3d0/max_pwrlevel"
  fi

  # 只写明确的频率上限节点（GED boost/索引语义不统一，保持只读）
  local _nodes=""
  if [ -n "$GPU_TABLE_DIR" ]; then
    for avail in "$GPU_TABLE_DIR/max_freq" "$GPU_TABLE_DIR/max_gpuclk" \
                 "$GPU_TABLE_DIR/max_clock_mhz" "$GPU_TABLE_DIR/gpu_max_clock"; do
      [ -e "$avail" ] && _nodes="$_nodes $avail"
    done
  fi
  case "$GPU_TABLE_DIR" in
    */kgsl-3d0) for avail in "$GPFX/sys/class/kgsl/kgsl-3d0/max_gpuclk" \
                            "$GPFX/sys/class/kgsl/kgsl-3d0/max_clock_mhz"; do
                  [ -e "$avail" ] && _nodes="$_nodes $avail"
                done ;;
  esac
  for avail in $_nodes $(gpu_max_nodes); do
    [ -e "$avail" ] || continue
    GPU="$avail"
    case "$avail" in
      */gpu_max_clock|*/max_clock_mhz|*/custom_boost_gpu_freq|*/custom_upbound_gpu_freq) GPU_IS_MHZ=1 ;;
      *) GPU_IS_MHZ=0 ;;
    esac
    break
  done

  case "$GPU" in
    *kgsl*) GPU_PLATFORM="QC" ;;
    *mali*|*ged*|*gpufreq*) GPU_PLATFORM="MTK" ;;
    *) GPU_PLATFORM="?" ;;
  esac

  if [ -e "$GPFX/sys/kernel/gpu/gpu_min_clock" ]; then
    GPU_MIN="$GPFX/sys/kernel/gpu/gpu_min_clock"
    GPU_MIN_IS_MHZ=1
  else
    case "$GPU" in
      */max_gpuclk)    GPU_MIN="${GPU%max_gpuclk}min_gpuclk" ;;
      */max_freq)      GPU_MIN="${GPU%max_freq}min_freq" ;;
      */gpu_max_clock) GPU_MIN="${GPU%gpu_max_clock}gpu_min_clock" ;;
      */max_clock_mhz) GPU_MIN="${GPU%max_clock_mhz}min_clock_mhz" ;;
      *)               GPU_MIN="" ;;
    esac
    case "$GPU_MIN" in
      */gpu_min_clock|*/min_clock_mhz) GPU_MIN_IS_MHZ=1 ;;
      *)                              GPU_MIN_IS_MHZ=0 ;;
    esac
    [ -e "$GPU_MIN" ] || GPU_MIN=""
  fi

  if [ -n "$GPU" ]; then
    log "GPU 探测[$GPU_PLATFORM]: $GPU max=${HW_GPU_MAX:-$gpumax} 封顶=${GPU_NORMAL}Hz min=${GPU_MIN:-?} 最低档=${GPU_MIN_HZ:-?}$([ -n "$GPU_PWRLEVEL" ] && echo " pwrlevel=${GPU_PWRLEVEL_NORMAL}(${GPU_PCT:-38}%)")$([ -n "$HW_GPU_MAX" ] && echo " [conf]")"
  elif [ -n "$GPU_PWRLEVEL" ]; then
    log "GPU 探测: 仅 pwrlevel 可用 max=${HW_GPU_MAX:-$gpumax} 封顶level=${GPU_PWRLEVEL_NORMAL}"
  else
    log "WARN: 未找到可写 GPU 节点，跳过 GPU 限频"
    return 1
  fi
  GPU_OK=1
  return 0
}

detect_cpu_caps() {
  local p maxf caps="" freqs="" n tier pct cap pol eff item
  local hw_map=""
  filter_hw_caps
  for item in $HW_CAPS; do hw_map="$hw_map $item"; done

  for p in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -f "$p" ] || continue
    pol=${p%/cpuinfo_max_freq}; pol=${pol##*/}
    maxf=$(cat "$p" 2>/dev/null)
    case "$maxf" in ''|*[!0-9]*) continue ;; esac
    local hw_override=""
    for item in $hw_map; do
      [ "${item%:*}" = "$pol" ] && hw_override="${item##*:}" && break
    done
    [ -n "$hw_override" ] && maxf=$hw_override
    freqs="$freqs $maxf"
  done

  [ -z "$freqs" ] && return 1
  freqs=$(printf '%s\n' $freqs | sort -nu | tr '\n' ' ')
  n=0
  for f in $freqs; do n=$((n + 1)); done

  for p in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -f "$p" ] || continue
    pol=${p%/cpuinfo_max_freq}; pol=${pol##*/}
    maxf=$(cat "$p" 2>/dev/null)
    case "$maxf" in ''|*[!0-9]*) continue ;; esac
    for item in $hw_map; do
      [ "${item%:*}" = "$pol" ] && maxf="${item##*:}" && break
    done
    tier=0
    for f in $freqs; do [ "$f" = "$maxf" ] && break; tier=$((tier+1)); done
    if [ "$tier" -eq $((n-1)) ]; then
      pct="${CPU_PCT_BIG:-55}"
    elif [ "$tier" -eq 0 ] && [ "$n" -gt 1 ]; then
      pct="${CPU_PCT_LITTLE:-60}"
    elif [ "$n" -ge 4 ] && [ "$tier" -eq $((n-2)) ]; then
      pct="${CPU_PCT_MID2:-50}"
    else
      pct="${CPU_PCT_MID:-48}"
    fi
    cap=$(( maxf * pct / 100 ))
    case "$cap" in ''|0|*[!0-9]*) log "WARN: $pol cap=$cap 异常，跳过"; continue ;; esac
    cap=$(snap_freq "$pol" "$cap")
    eff=$(awk -v c="$cap" -v m="$maxf" 'BEGIN{printf "%.1f", c*100/m}')
    log "  $pol tier=$tier/${n} hw=$maxf 意图=${pct}% 吸附=$cap 实际=${eff}%$([ -n "$HW_CAPS" ] && echo " [conf]")"
    caps="$caps $pol:$cap"
  done
  CPU_CAPS="${caps# }"
  BASE_CAPS="$CPU_CAPS"
  # policy 名列表预计算：游戏调速器相关逻辑每轮都要用，避免反复 fork tr/sed
  POLICIES=""
  for item in $CPU_CAPS; do POLICIES="$POLICIES ${item%%:*}"; done
  POLICIES="${POLICIES# }"
  log "CPU 探测: $CPU_CAPS"
  # SoC 基线：加载 profiles/<SoC>.toml 并把日常封顶压到 soft_limit 红线以内
  profile_load
  profile_apply_soft
}

write_lock() {
  local node="$1" val="$2" lock="${3:-1}"
  WL_EFF=""
  [ -e "$node" ] || return 1
  cpu_perm_snap "$node"
  [ -w "$node" ] || chmod 644 "$node" 2>/dev/null
  printf '%s\n' "$val" > "$node" 2>/dev/null
  local got=""
  read -r got < "$node" 2>/dev/null
  [ -n "$got" ] || { log "WARN write_lock: 回读为空 node=$node"; return 1; }
  WL_EFF="$got"
  [ "$got" = "$val" ] && { log "  write_lock OK $node=$val"; return 0; }
  case "$got$val" in
    *[!0-9]*) log "WARN write_lock: 非数字 want=$val got=$got node=$node"; return 1 ;;
  esac
  [ "$got" -lt "$val" ] && { log "  write_lock OK(clamped) $node want=$val got=$got"; return 0; }
  log "WARN write_lock: 被拒 want=$val got=$got node=$node"
  return 1
}

gpu_max_nodes() {
  printf '%s\n' \
    "$GPFX/sys/class/devfreq/3d00000.qcom,kgsl-3d0/max_freq" \
    "$GPFX/sys/class/devfreq/5000000.qcom,kgsl-3d0/max_freq" \
    "$GPFX/sys/class/devfreq/2c00000.qcom,kgsl-3d0/max_freq" \
    "$GPFX/sys/class/kgsl/kgsl-3d0/devfreq/max_freq" \
    "$GPFX/sys/class/kgsl/kgsl-3d0/max_gpuclk" \
    "$GPFX/sys/class/kgsl/kgsl-3d0/max_clock_mhz" \
    "$GPFX/sys/class/devfreq/13000000.mali/max_freq" \
    "$GPFX/sys/class/devfreq/mtk-mali/max_freq" \
    "$GPFX/sys/class/devfreq/mali0/max_freq" \
    "$GPFX/sys/class/devfreq/gpufreq/max_freq" \
    "$GPFX/sys/class/misc/mali0/device/devfreq/max_freq" \
    "$GPFX/sys/devices/platform/soc/13000000.mali/devfreq/max_freq" \
    "$GPFX/sys/devices/platform/13000000.mali/devfreq/max_freq" \
    "$GPFX/sys/class/devfreq/48000000.mali/max_freq" \
    "$GPFX/sys/kernel/gpu/gpu_max_clock"
}

node_write() {
  [ -e "$1" ] || return 1
  cpu_perm_snap "$1"
  chmod 644 "$1" 2>/dev/null || return 1
  printf '%s\n' "$2" > "$1" 2>/dev/null
}

# 写前先记原值+原权限（失败的写入也可能有副作用，同样保留快照）
gpu_write_node() {
  local node="$1" value="$2" path raw mode found=0
  [ -e "$node" ] || return 1
  if [ -f "$GPU_JOURNAL" ]; then
    while read -r path raw mode; do
      [ "$path" != "$node" ] || { found=1; break; }
    done < "$GPU_JOURNAL"
  fi
  if [ "$found" = 0 ]; then
    raw=$(cat "$node" 2>/dev/null)
    mode=$(stat -c '%a' "$node" 2>/dev/null)
    case "$raw" in ''|*[!0-9]*) return 1 ;; esac
    case "$mode" in ''|*[!0-7]*) mode=644 ;; esac
    printf '%s %s %s\n' "$node" "$raw" "$mode" >> "$GPU_JOURNAL" || return 1
  fi
  node_write "$node" "$value"
}

restore_gpu_nodes() {
  local node raw mode got failed=0
  [ -f "$GPU_JOURNAL" ] || return 0
  while read -r node raw mode; do
    if node_write "$node" "$raw"; then
      got=$(cat "$node" 2>/dev/null)
      [ "$got" = "$raw" ] || failed=1
    else
      failed=1
    fi
    chmod "$mode" "$node" 2>/dev/null || failed=1
  done < "$GPU_JOURNAL"
  if [ "$failed" = 0 ]; then
    rm -f "$GPU_JOURNAL"
  else
    log 'WARN: GPU 恢复未完成，保留逐节点快照，下次启动先重试恢复'
    return 1
  fi
}

# ---- 游戏放权：权限交换 ----
# 进游戏把节点写权限交给厂商调度（perfd / fpsgo / ged），退出或停止按 journal 还原。
loosen_node_perm() {
  local node="$1" mode="${2:-0666}" path old ug found=0
  [ -e "$node" ] || return 1
  if [ -f "$GAME_PERM_JOURNAL" ]; then
    while read -r path old ug; do
      [ "$path" = "$node" ] && { found=1; break; }
    done < "$GAME_PERM_JOURNAL"
  fi
  if [ "$found" = "0" ]; then
    old=$(stat -c '%a' "$node" 2>/dev/null)
    ug=$(stat -c '%u:%g' "$node" 2>/dev/null)
    case "$old" in ''|*[!0-7]*) old=644 ;; esac
    [ -n "$ug" ] || ug=0:0
    printf '%s %s %s\n' "$node" "$old" "$ug" >> "$GAME_PERM_JOURNAL" 2>/dev/null || return 1
  fi
  # 666 全放权：厂商调度服务（perfd/fpsgo/ged 等）uid 各 ROM 不一，
  # 收紧到 660 会让系统改不了频率（实测负优化，回退）；journal 记录原 mode+属主，退出还原
  chmod "$mode" "$node" 2>/dev/null
}

restore_game_perms() {
  # 逐条还原，失败的条目回写保留；全部成功才删 journal（旧版失败也删，记录直接丢）
  local node mode ug restored=0 failed=0 keep=""
  [ -f "$GAME_PERM_JOURNAL" ] || return 0
  while read -r node mode ug; do
    if [ -e "$node" ]; then
      [ -n "$ug" ] && chown "$ug" "$node" 2>/dev/null
      if chmod "$mode" "$node" 2>/dev/null; then
        restored=$((restored + 1))
        continue
      fi
    fi
    failed=1
    keep="$keep$node $mode $ug
"
  done < "$GAME_PERM_JOURNAL"
  if [ "$failed" = "0" ]; then
    rm -f "$GAME_PERM_JOURNAL" 2>/dev/null
    [ "$restored" -gt 0 ] && log "  游戏放权已收回（恢复 $restored 个节点权限）"
  else
    printf '%s' "$keep" > "$GAME_PERM_JOURNAL" 2>/dev/null
    log 'WARN: 游戏权限恢复未完成，保留逐节点快照，下次启动重试'
  fi
  return 0
}

loosen_game_perms() {
  local node seen=" "
  # 只放实际使用的节点（CPU 三类 + 已探测 GPU）；旧版连所有候选 GPU 节点一并放宽
  for node in "$CPUFREQ"/policy*/scaling_max_freq \
              "$CPUFREQ"/policy*/scaling_min_freq \
              "$CPUFREQ"/policy*/scaling_governor \
              "$GPU" "$GPU_MIN" "$GPU_PWRLEVEL"; do
    [ -n "$node" ] && [ -e "$node" ] || continue
    case "$seen" in *" $node "*) continue ;; esac
    seen="$seen$node "
    loosen_node_perm "$node" 0666
  done
  log "  游戏放权：CPU/GPU/调速器节点权限已交由系统接管"
}

write_gpu() {
  local want_hz="$1" intent="${2:-cap}" node val got
  GPU_RESULT=failed
  case "$want_hz" in ''|0|*[!0-9]*) return 1 ;; esac
  # 先锁档位再设频率：kgsl 真正的天花板是 max_pwrlevel（0=最高档），
  # 只写 max_gpuclk 时 perfd 会按 pwrlevel=0 立刻把频率顶回最高档，
  # 表现为「配置的 GPU 上限不生效 / 退出游戏回不到配置值」。
  # 原来只在频率写失败后才试 pwrlevel，写成功（但会被系统改回）就漏掉了。
  if [ -n "$GPU_PWRLEVEL" ] && [ -n "$GPU_PWRLEVEL_NORMAL" ]; then
    local _pl=$GPU_PWRLEVEL_NORMAL
    [ "$intent" = unlock ] && _pl=0
    gpu_write_node "$GPU_PWRLEVEL" "$_pl" >/dev/null 2>&1
  fi
  for node in $(gpu_max_nodes); do
    [ -e "$node" ] || continue
    case "$node" in
      */gpu_max_clock|*/max_clock_mhz) val=$((want_hz / 1000000)) ;;
      *) val=$want_hz ;;
    esac
    gpu_write_node "$node" "$val" || continue
    got=$(cat "$node" 2>/dev/null)
    case "$got" in ''|0|*[!0-9]*) continue ;; esac
    GPU="$node"
    case "$node" in
      */gpu_max_clock|*/max_clock_mhz) GPU_IS_MHZ=1; got=$((got * 1000000)) ;;
      *) GPU_IS_MHZ=0 ;;
    esac
    if [ "$intent" = unlock ]; then
      if [ "$got" = "$want_hz" ]; then
        GPU_RESULT=unlocked
        return 0
      fi
      # 写入成功但被钳制多半是温控/厂商限制，不换路径或 pwrlevel 绕
      GPU_RESULT=restricted
      log "WARN: GPU 解锁受限 node=$node want=$want_hz got=$got"
      return 1
    fi
    if [ "$got" -le "$want_hz" ]; then
      GPU_RESULT=capped
      return 0
    fi
  done
  # pwrlevel is an index, not a frequency. Verify it independently.
  if [ -n "$GPU_PWRLEVEL" ] && [ -n "$GPU_PWRLEVEL_NORMAL" ]; then
    val=$GPU_PWRLEVEL_NORMAL
    [ "$intent" != unlock ] || val=0
    if gpu_write_node "$GPU_PWRLEVEL" "$val"; then
      got=$(cat "$GPU_PWRLEVEL" 2>/dev/null)
      if [ "$got" = "$val" ]; then
        GPU_RESULT=pwrlevel_applied
        return 0
      fi
    fi
  fi
  log "WARN: GPU 写入失败 want=$want_hz intent=$intent"
  return 1
}

snapshot_governors() {
  local pol gov node
  ORIG_GOVS=""
  for node in "$CPUFREQ"/policy*/scaling_governor; do
    [ -f "$node" ] || continue
    pol=${node%/scaling_governor}; pol=${pol##*/}
    gov=$(cat "$node" 2>/dev/null)
    [ -n "$gov" ] || continue
    ORIG_GOVS="$ORIG_GOVS $pol:$gov"
    log "  snapshot $pol 原始调速器=$gov"
  done
  ORIG_GOVS="${ORIG_GOVS# }"
  ORIG_GOVS_READY=1
  # 持久化一份：进程被 kill -9 时内存快照丢失，下次启动可据此先恢复
  mkdir -p "$RUN_DIR" 2>/dev/null
  printf '%s\n' "$ORIG_GOVS" > "$ORIG_GOVS_FILE" 2>/dev/null
}

# 异常退出后凭持久化快照恢复调速器，随后按恢复后的状态重新快照
restore_governors_from_file() {
  local line item pol orig got
  [ -f "$ORIG_GOVS_FILE" ] || return 0
  while read -r line; do
    for item in $line; do
      pol=${item%:*}; orig=${item##*:}
      [ -n "$pol" ] && [ -n "$orig" ] && [ "$pol" != "$item" ] || continue
      [ -f "$CPUFREQ/$pol/scaling_governor" ] || continue
      cpu_perm_snap "$CPUFREQ/$pol/scaling_governor"
      chmod 644 "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
      printf '%s\n' "$orig" > "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
      got=$(cat "$CPUFREQ/$pol/scaling_governor" 2>/dev/null)
      [ "$got" = "$orig" ] \
        && log "  $pol 调速器恢复(异常退出) -> $orig" \
        || log "  WARN: $pol 调速器恢复失败 want=$orig got=$got"
    done
  done < "$ORIG_GOVS_FILE"
}

apply_governor() {
  local pol="$1" avail cur_gov got
  [ -n "$CPU_GOVERNOR" ] || return 0
  [ "$ORIG_GOVS_READY" = "1" ] || return 0
  [ -f "$CPUFREQ/$pol/scaling_governor" ] || return 0
  cur_gov=""
  read -r cur_gov < "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
  [ "$cur_gov" = "$CPU_GOVERNOR" ] && return 0
  case "$cur_gov" in
    hmbird*|scx*|vivo*|mtk*) log "  $pol 厂商调速器 $cur_gov，跳过"; return 0 ;;
  esac
  avail=$(cat "$CPUFREQ/$pol/scaling_available_governors" 2>/dev/null)
  case " $avail " in
    *" $CPU_GOVERNOR "*)
      cpu_perm_snap "$CPUFREQ/$pol/scaling_governor"
      chmod 644 "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
      printf '%s\n' "$CPU_GOVERNOR" > "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
      got=$(cat "$CPUFREQ/$pol/scaling_governor" 2>/dev/null)
      [ "$got" = "$CPU_GOVERNOR" ] \
        && log "  $pol 调速器 -> $CPU_GOVERNOR" \
        || log "  WARN: $pol 调速器写入失败 want=$CPU_GOVERNOR got=$got"
      ;;
    *) log "  WARN: $pol 不支持调速器 $CPU_GOVERNOR (可用: $avail)" ;;
  esac
}

# up/down_rate_limit_us 探测：位置因机型而异（policyN/<gov>/、policyN/、cpufreq/<gov>/）
# 找不到就静默跳过，不影响其他功能。
# 应用持久化的调速器参数（GOV_P_POLICY0_UP_THRESHOLD=80 → policy0 的 up_threshold）
# 节点在 policy 目录或 policy/<governor>/ 下找；调速器不支持该参数则静默跳过。
apply_gov_tunables() {
  # 总开关关闭时完全不碰调速器参数（与二进制引擎的 GOV_TUNE_ENABLED 语义一致）
  [ "${GOV_TUNE_ENABLED:-0}" = "1" ] || return 0
  [ -n "$GOV_APPLY" ] || return 0
  local item key pol name val pf
  for item in $GOV_APPLY; do
    key=${item%%=*}; val=${item##*=}
    case "$val" in ''|*[!0-9.-]*) continue ;; esac
    pol=$(printf '%s' "${key%%_*}" | tr 'A-Z' 'a-z')
    name=$(printf '%s' "${key#*_}" | tr 'A-Z' 'a-z')
    [ -d "$CPUFREQ/$pol" ] || continue
    pf=""
    for cand in "$CPUFREQ/$pol/$CPU_GOVERNOR/$name" "$CPUFREQ/$pol/$name"; do
      [ -f "$cand" ] && { pf="$cand"; break; }
    done
    [ -n "$pf" ] || continue
    [ -w "$pf" ] || continue
    cur=$(cat "$pf" 2>/dev/null)
    [ "$cur" = "$val" ] && continue
    if printf '%s\n' "$val" > "$pf" 2>/dev/null; then
      log "  $pol $name -> $val（来自配置）"
    else
      log "  WARN: $pol $name 写入失败"
    fi
  done
  return 0
}

restore_governor() {
  local item pol orig got
  [ -n "$ORIG_GOVS" ] || { log "  WARN: restore_governor ORIG_GOVS 为空，跳过"; return 0; }
  for item in $ORIG_GOVS; do
    pol=${item%:*}; orig=${item##*:}
    [ -n "$orig" ] || { log "  WARN: $pol 原始调速器为空，跳过"; continue; }
    [ -f "$CPUFREQ/$pol/scaling_governor" ] || continue
    cpu_perm_snap "$CPUFREQ/$pol/scaling_governor"
    chmod 644 "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    printf '%s\n' "$orig" > "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    got=$(cat "$CPUFREQ/$pol/scaling_governor" 2>/dev/null)
    [ "$got" = "$orig" ] \
      && log "  $pol 调速器恢复 -> $orig" \
      || log "  WARN: $pol 调速器恢复失败 want=$orig got=$got"
  done
}

# 只向下夹：仅在当前值 > cap 时写入。「封顶」是天花板而非绝对值，
# 系统/省电模式/手动设得更低时必须尊重（旧版无条件写，会踩掉更低的设置）。
clamp_cpu_max() {
  local pol="$1" cap="$2" node cur="" path old found=0
  node="$CPUFREQ/$pol/scaling_max_freq"
  [ -e "$node" ] || return 1
  read -r cur < "$node" 2>/dev/null
  case "$cur" in
    ''|*[!0-9]*) : ;;
    *) [ "$cur" -le "$cap" ] && return 0 ;;
  esac
  if write_lock "$node" "$cap"; then
    # 记下"这个值是我们写的"：还原时据此判断节点是否仍归我们管
    mkdir -p "$RUN_DIR" 2>/dev/null
    if [ -f "$OUR_CPU_MAXS_FILE" ]; then
      while read -r path old; do
        [ "$path" != "$node" ] || { found=1; break; }
      done < "$OUR_CPU_MAXS_FILE"
    fi
    if [ "$found" = "0" ]; then
      printf '%s %s\n' "$node" "$cap" >> "$OUR_CPU_MAXS_FILE" 2>/dev/null
    else
      awk -v n="$node" -v v="$cap" '$1==n{print n, v; next} {print}' \
        "$OUR_CPU_MAXS_FILE" > "$OUR_CPU_MAXS_FILE.tmp.$$" 2>/dev/null && \
        mv -f "$OUR_CPU_MAXS_FILE.tmp.$$" "$OUR_CPU_MAXS_FILE" 2>/dev/null
    fi
  fi
  return 0
}

# 强制应用封顶值（启动、游戏退出、配置变更时用）：
# 与巡检的「只压不抬」不同——这里代表"模块的意图"，即使厂商先把上限设得更低
# 也要写成本模块算出的值，否则用户改百分比后看不出任何变化（实测：厂商默认
# 1290MHz 之类，模块算出 1977MHz 却因"已更低"而完全不动手）。
force_cpu_max() {
  local pol="$1" cap="$2" node="$CPUFREQ/$1/scaling_max_freq" path old found=0
  [ -e "$node" ] || return 1
  write_lock "$node" "$cap"
  [ "$WL_EFF" = "$cap" ] || return 0
  mkdir -p "$RUN_DIR" 2>/dev/null
  if [ -f "$OUR_CPU_MAXS_FILE" ]; then
    while read -r path old; do
      [ "$path" != "$node" ] || { found=1; break; }
    done < "$OUR_CPU_MAXS_FILE"
  fi
  if [ "$found" = "0" ]; then
    printf '%s %s\n' "$node" "$cap" >> "$OUR_CPU_MAXS_FILE" 2>/dev/null
  else
    awk -v n="$node" -v v="$cap" '$1==n{print n, v; next} {print}' \
      "$OUR_CPU_MAXS_FILE" > "$OUR_CPU_MAXS_FILE.tmp.$$" 2>/dev/null && \
      mv -f "$OUR_CPU_MAXS_FILE.tmp.$$" "$OUR_CPU_MAXS_FILE" 2>/dev/null
  fi
  return 0
}

apply_cpu_caps() {
  local item pol cap
  for item in $CPU_CAPS; do
    pol=${item%:*}; cap=${item##*:}
    force_cpu_max "$pol" "$cap"
    [ -n "$WL_EFF" ] && [ "$WL_EFF" != "$cap" ] && \
      log "  $pol 请求=$cap 实际=$WL_EFF (厂商压得更低, 本档不起作用)"
    [ "$ORIG_GOVS_READY" = "1" ] && apply_governor "$pol"
  done
  apply_gov_tunables
  profile_apply_gov
}

# GPU 同理：只在超过 GPU_NORMAL 时才写
force_gpu_max() {
  [ -n "$GPU" ] || return 1
  write_gpu "$GPU_NORMAL"
}

clamp_gpu_max() {
  local cur=""
  [ -n "$GPU" ] || return 1
  read -r cur < "$GPU" 2>/dev/null
  case "$cur" in
    ''|*[!0-9]*) return 1 ;;
  esac
  case "$GPU" in
    */gpu_max_clock|*/max_clock_mhz|*/custom_boost_gpu_freq|*/custom_upbound_gpu_freq)
      cur=$(( cur * 1000000 )) ;;
  esac
  [ "$cur" -le "$GPU_NORMAL" ] && return 0
  write_gpu "$GPU_NORMAL"
}

snapshot_limits() {
  local item pol cap node val hw prev _it
  ORIG_CPU_MAXS=""
  for item in $CPU_CAPS; do
    pol=${item%:*}; cap=${item##*:}
    node="$CPUFREQ/$pol/scaling_max_freq"
    val=$(cat "$node" 2>/dev/null)
    case "$val" in ''|*[!0-9]*) continue ;; esac
    # 仅异常退出且当前值 == 封顶值才算残留（正常启动时该值可能是用户自己设的）；
    # 优先用持久化原始值，取不到才退回硬件最高频。
    if [ "$UNCLEAN_EXIT" = "1" ] && [ "$val" = "$cap" ]; then
      prev=""
      [ -f "$ORIG_CPU_MAXS_FILE" ] && read -r prev < "$ORIG_CPU_MAXS_FILE" 2>/dev/null
      for _it in $prev; do
        [ "${_it%:*}" = "$pol" ] && { prev="${_it##*:}"; break; }
        prev=""
      done
      case "$prev" in
        ''|0|*[!0-9]*) prev="" ;;
      esac
      if [ -n "$prev" ] && [ "$prev" != "$cap" ]; then
        val=$prev
      else
        hw=$(cat "$CPUFREQ/$pol/cpuinfo_max_freq" 2>/dev/null)
        case "$hw" in ''|*[!0-9]*) ;; *) val=$(snap_freq "$pol" "$hw") ;; esac
      fi
    fi
    ORIG_CPU_MAXS="$ORIG_CPU_MAXS $pol:$val"
  done
  ORIG_CPU_MAXS="${ORIG_CPU_MAXS# }"
  # 持久化：kill -9 后内存快照全丢，下次启动凭它先恢复（与 GPU journal 同语义）
  mkdir -p "$RUN_DIR" 2>/dev/null
  printf '%s\n' "$ORIG_CPU_MAXS" > "$ORIG_CPU_MAXS_FILE" 2>/dev/null

  [ -n "$GPU" ] && ORIG_GPU_MAX=$(cat "$GPU" 2>/dev/null)
  [ -n "$GPU_MIN" ] && ORIG_GPU_MIN=$(cat "$GPU_MIN" 2>/dev/null)
  [ -n "$GPU_PWRLEVEL" ] && ORIG_GPU_PWRLEVEL=$(cat "$GPU_PWRLEVEL" 2>/dev/null)
  local gpu_min_unit="Hz" gpu_min_norm="?"
  if [ "$GPU_MIN_IS_MHZ" = "1" ]; then
    gpu_min_unit="MHz"
    case "$ORIG_GPU_MIN" in ''|*[!0-9]*) ;; *) gpu_min_norm=$(( ORIG_GPU_MIN * 1000000 )) ;; esac
  else
    case "$ORIG_GPU_MIN" in ''|*[!0-9]*) ;; *) gpu_min_norm=$ORIG_GPU_MIN ;; esac
  fi
  # 下限压回基准：用启动时读到的原值（厂商默认，例如 300MHz），
  # 而不是频率表最低档 —— 压到最低档会让人以为「GPU 最小频率」设错了。
  case "$gpu_min_norm" in ''|*[!0-9]*) GPU_MIN_TARGET="" ;; *) GPU_MIN_TARGET=$gpu_min_norm ;; esac
  log "原始限制快照: CPU=$ORIG_CPU_MAXS GPU_MAX=${ORIG_GPU_MAX:-?} GPU_MIN_RAW=${ORIG_GPU_MIN:-?} GPU_MIN_UNIT=$gpu_min_unit GPU_MIN_HZ=$gpu_min_norm PWRLEVEL=${ORIG_GPU_PWRLEVEL:-?}"
}

# 模块自己写过的值（查 OUR_CPU_MAXS_FILE），没有记录输出空
_our_cpu_val() {
  local want="$1" path val
  [ -f "$OUR_CPU_MAXS_FILE" ] || return 0
  while read -r path val; do
    [ "$path" = "$want" ] && { printf '%s' "$val"; return 0; }
  done < "$OUR_CPU_MAXS_FILE"
}

# 异常退出后凭持久化快照恢复 CPU 上限（旧版只存内存，强杀后只能等重启）
restore_cpu_maxs_from_file() {
  local line item pol orig node got ours
  [ -f "$ORIG_CPU_MAXS_FILE" ] || return 0
  read -r line < "$ORIG_CPU_MAXS_FILE" 2>/dev/null
  [ -n "$line" ] || { rm -f "$ORIG_CPU_MAXS_FILE" 2>/dev/null; return 0; }
  for item in $line; do
    pol=${item%:*}; orig=${item##*:}
    [ -n "$pol" ] && [ -n "$orig" ] && [ "$pol" != "$item" ] || continue
    node="$CPUFREQ/$pol/scaling_max_freq"
    [ -e "$node" ] || continue
    # 同样只在节点仍是模块写的值时才动
    got=$(cat "$node" 2>/dev/null)
    ours=$(_our_cpu_val "$node")
    if [ -n "$ours" ] && [ "$got" != "$ours" ]; then
      log "  $pol 上限保持 $got（非模块写入，跳过恢复）"
      continue
    fi
    cpu_perm_snap "$node"
    chmod 644 "$node" 2>/dev/null
    printf '%s\n' "$orig" > "$node" 2>/dev/null
    got=$(cat "$node" 2>/dev/null)
    [ "$got" = "$orig" ] \
      && log "  $pol 上限恢复(异常退出) -> $orig" \
      || log "  WARN: $pol 上限恢复失败 want=$orig got=$got"
  done
  rm -f "$ORIG_CPU_MAXS_FILE" 2>/dev/null
}

restore_cpu_caps() {
  local item pol orig node cur ours
  for item in $ORIG_CPU_MAXS; do
    pol=${item%:*}; orig=${item##*:}
    node="$CPUFREQ/$pol/scaling_max_freq"
    [ -e "$node" ] || continue
    cur=""
    read -r cur < "$node" 2>/dev/null
    case "$cur" in ''|*[!0-9]*) cur="" ;; esac
    ours=$(_our_cpu_val "$node")
    # 只还原自己写过的：当前值仍等于模块写过的值才还原，被系统改过的不动。
    # 边界：系统恰好设成同一数值时无法区分来源，按模块痕迹处理（不留限制）。
    if [ -n "$cur" ] && [ -n "$ours" ] && [ "$cur" = "$ours" ]; then
      cpu_perm_snap "$node"
      chmod 644 "$node" 2>/dev/null
      printf '%s\n' "$orig" > "$node" 2>/dev/null
      log "  $pol 上限还原 -> $orig（模块写过 $ours）"
    else
      [ -n "$cur" ] && log "  $pol 上限保持 $cur（非模块当前值，不还原）"
    fi
    cpu_perm_snap "$CPUFREQ/$pol/scaling_governor"
    chmod 644 "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
  done
}

unlock_cpu_game() {
  local node pol hw got
  for node in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -r "$node" ] || continue
    pol=${node%/cpuinfo_max_freq}; pol=${pol##*/}
    hw=""
    read -r hw < "$node" 2>/dev/null
    case "$hw" in ''|*[!0-9]*) continue ;; esac
    node="$CPUFREQ/$pol/scaling_max_freq"
    [ -e "$node" ] || continue
    hw=$(snap_freq "$pol" "$hw")
    cpu_perm_snap "$node"
    chmod 644 "$node" 2>/dev/null
    printf '%s\n' "$hw" > "$node" 2>/dev/null
    got=$(cat "$node" 2>/dev/null)
    if [ "$got" = "$hw" ] || { [ -n "$got" ] && [ "$got" -gt "$hw" ]; }; then
      log "  $pol 游戏 CPU 解锁 -> hw=$hw got=$got"
    elif [ -n "$got" ] && [ "$got" -gt 0 ]; then
      # 写 hw 最高频后被系统压回是常态（perfd/温控自己还有闸门），按设计不绕过，如实记录
      if [ "$GAME_MODE_ACTIVE" = "fas" ]; then
        log "  $pol 解锁被系统闸门压回 $got（请求 $hw，FAS 将按帧时间重设）"
      else
        log "  $pol 解锁被系统闸门压回 $got（请求 $hw，权限已交系统接管）"
      fi
    else
      log "  WARN: $pol 游戏 CPU 解锁失败 want=$hw got=${got:-?}"
    fi
  done
}

# 风驰检测：只认 hmbird / scx；非风驰由 apply_game 切默认游戏调速器
is_fengchi_governor() {
  local pol gov
  for pol in $POLICIES; do
    [ -f "$CPUFREQ/$pol/scaling_governor" ] || continue
    gov=""
    read -r gov < "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    case "$gov" in
      hmbird*|scx*) return 0 ;;
    esac
  done
  return 1
}

apply_game_fallback_governor() {
  local pol avail cur got target
  case "$SOC" in
    mt*) set -- sugov_ext walt schedutil performance ;;
    sm*|*) set -- walt sugov_ext schedutil performance ;;
  esac

  for pol in $POLICIES; do
    [ -f "$CPUFREQ/$pol/scaling_governor" ] || continue
    cur=""
    read -r cur < "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    case "$cur" in
      hmbird*|scx*) log "  $pol 风驰调速器 $cur，跳过"; continue ;;
    esac

    target=""
    avail=$(cat "$CPUFREQ/$pol/scaling_available_governors" 2>/dev/null)
    for g in "$@"; do
      case " $avail " in *" $g "*) target=$g; break ;; esac
    done
    [ -n "$target" ] || { log "  WARN: $pol 无可用游戏调速器 (SoC=$SOC 可用: $avail)"; continue; }
    [ "$cur" = "$target" ] && continue
    cpu_perm_snap "$CPUFREQ/$pol/scaling_governor"
    chmod 644 "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    printf '%s\n' "$target" > "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    got=$(cat "$CPUFREQ/$pol/scaling_governor" 2>/dev/null)
    [ "$got" = "$target" ] \
      && log "  $pol 游戏调速器 -> $target" \
      || log "  WARN: $pol 游戏调速器写入失败 want=$target got=$got"
  done
}

# 将 GPU_MIN 写回基准值（优先启动时读到的原值，其次硬件最低档）；
# 按节点单位自动换算 raw 值；调用方自行判断 GPU_BOOST_CONTROL
gpu_min_to_floor() {
  local want target="${GPU_MIN_TARGET:-$GPU_MIN_HZ}"
  [ -n "$GPU_MIN" ] && [ -e "$GPU_MIN" ] && [ -n "$target" ] || return 1
  if [ "$GPU_MIN_IS_MHZ" = "1" ]; then
    want=$(( target / 1000000 ))
  else
    want=$target
  fi
  gpu_write_node "$GPU_MIN" "$want"
}

# ---- GPU 下限压回：日志汇总 + 退避（仅常态调用；游戏态/宽限期不碰 GPU 下限）----
GPUMIN_HITS=0      # 连续压回次数（距上次压回超过 GPUMIN_WIN 秒才清零）
GPUMIN_BACKOFF=1   # 当前巡检间隔（周期数）：1 / 2 / 4 / 6
GPUMIN_SKIP=0      # 退避期内剩余跳过的周期数
GPUMIN_SUM=0       # 当前 10 分钟窗口内未记日志的压回次数
GPUMIN_SUM_TS=0    # 当前汇总窗口起点（$SECONDS）
GPUMIN_LAST_TS=0   # 上次压回时刻（$SECONDS）；10 分钟内再次压回算“连续”
GPUMIN_WIN=600     # 连续判定 / 汇总 / 退避结束的时间窗口（秒）

gpumin_flush_sum() {
  [ "$GPUMIN_SUM" -gt 0 ] && log "GPU_MIN 压回汇总: ${GPUMIN_SUM} 次/10min"
  GPUMIN_SUM=0
}

# 退出退避并清零连续计数；$1=quiet 时不记“退避结束”（进游戏时调用）
gpumin_reset() {
  [ "$GPUMIN_BACKOFF" -gt 1 ] && [ "$1" != "quiet" ] && log "GPU_MIN 退避结束"
  gpumin_flush_sum
  GPUMIN_HITS=0
  GPUMIN_BACKOFF=1
  GPUMIN_SKIP=0
}

# GPU 上限守卫：perfd / fpsgo 会持续把 max_gpuclk、max_pwrlevel 顶回最高档，
# 只在状态切换时写一次是守不住的 —— 表现为「配置的 GPU 上限不生效 / 退出游戏回不到配置值」。
# 必须每轮检查，和 CPU 的 patrol_cpu_caps 一个思路。
patrol_gpu_max() {
  [ "${LIMIT_MODE:-advanced}" = "off" ] && return 1
  [ "$STATE" = "game" ] && return 1
  [ "$GPU_OK" = "1" ] && [ -n "$GPU" ] && [ -n "$GPU_NORMAL" ] || return 0
  local cur="" norm=""
  read -r cur < "$GPU" 2>/dev/null
  case "$cur" in ''|*[!0-9]*) return 0 ;; esac
  case "$GPU" in
    */gpu_max_clock|*/max_clock_mhz|*/custom_boost_gpu_freq|*/custom_upbound_gpu_freq) norm=$(( cur * 1000000 )) ;;
    *) norm=$cur ;;
  esac
  if [ "$norm" -gt "$GPU_NORMAL" ]; then
    write_gpu "$GPU_NORMAL" cap >/dev/null 2>&1
    GPUMIN_SKIP=0   # 上限被顶回来通常伴随下限被抬，顺手解除退避
  fi
  return 0
}

patrol_gpu_min() {
  [ "${GPU_BOOST_CONTROL:-1}" = "1" ] || return 0
  [ -n "$GPU_MIN" ] && [ -e "$GPU_MIN" ] && [ -n "$GPU_MIN_HZ" ] || return 0
  if [ "$GPUMIN_SKIP" -gt 0 ]; then
    GPUMIN_SKIP=$((GPUMIN_SKIP - 1))
    return 0
  fi
  local cur="" norm raw_after="" after nb now=${NOW_SEC:-$SECONDS}
  local floor="${GPU_MIN_TARGET:-$GPU_MIN_HZ}"
  read -r cur < "$GPU_MIN" 2>/dev/null
  case "$cur" in ''|*[!0-9]*) return 0 ;; esac
  if [ "$GPU_MIN_IS_MHZ" = "1" ]; then norm=$(( cur * 1000000 )); else norm=$cur; fi
    # 系统常隔 1~2 分钟才抬一次，需满 GPUMIN_WIN 未再被抬才退出退避
  if [ "$GPUMIN_HITS" -gt 0 ] && [ $(( now - GPUMIN_LAST_TS )) -ge "$GPUMIN_WIN" ]; then
    gpumin_reset
  fi
  [ "$norm" -gt "$floor" ] || return 0
  gpu_min_to_floor || return 1
  GPUMIN_HITS=$((GPUMIN_HITS + 1))
  GPUMIN_LAST_TS=$now
  # 连续压回超过 3 次进入退避：第 4 次 2 周期，第 5 次 4 周期，之后 6 周期封顶
  nb=1
  if [ "$GPUMIN_HITS" -ge 6 ]; then nb=6
  elif [ "$GPUMIN_HITS" -eq 5 ]; then nb=4
  elif [ "$GPUMIN_HITS" -eq 4 ]; then nb=2
  fi
  if [ "$nb" != "$GPUMIN_BACKOFF" ]; then
    GPUMIN_BACKOFF=$nb
    log "GPU_MIN 退避: 间隔=${nb} 周期"
  fi
  GPUMIN_SKIP=$((GPUMIN_BACKOFF - 1))
  if [ "$GPUMIN_HITS" -gt 1 ]; then
    # 同一轮连续压回只记首条完整日志，其余每 10 分钟最多汇总一条
    [ "$GPUMIN_SUM" -eq 0 ] && GPUMIN_SUM_TS=$now
    GPUMIN_SUM=$((GPUMIN_SUM + 1))
    [ $(( now - GPUMIN_SUM_TS )) -ge "$GPUMIN_WIN" ] && gpumin_flush_sum
    return 0
  fi
  read -r raw_after < "$GPU_MIN" 2>/dev/null
  case "$raw_after" in ''|*[!0-9]*) return 1 ;; esac
  if [ "$GPU_MIN_IS_MHZ" = "1" ]; then after=$(( raw_after * 1000000 )); else after=$raw_after; fi
  [ "$after" -lt "$norm" ] && \
    log "RESTORE GPU_MIN Boost: raw=$raw_after normalized=${norm}Hz -> target=${floor}Hz"
}

patrol_cpu_caps() {
  local item pol cap cur state="$STATE"
  for item in $CPU_CAPS; do
    pol=${item%:*}; cap=${item##*:}
    cur=""
    read -r cur < "$CPUFREQ/$pol/scaling_max_freq" 2>/dev/null
    case "$cur" in ''|*[!0-9]*) continue ;; esac
    if [ "$state" != "game" ]; then
      if [ "$cur" -gt "$cap" ]; then
        log "RESTORE $pol: $cur -> $cap"
        write_lock "$CPUFREQ/$pol/scaling_max_freq" "$cap"
      fi
      apply_governor "$pol"
    fi
  done
  [ "$state" != "game" ] && apply_gov_tunables
}

set_state() {
  # 状态文件只在变化时落盘；内存镜像供主循环/巡检直接判断，避免每轮 fork cat
  [ "$STATE" = "$1" ] && return 0
  STATE="$1"
  printf '%s\n' "$1" > "$STATE_FILE" 2>/dev/null
}

# 风驰激活后：未在 fengchi.conf 中显式保存的参数，写入参考默认值
apply_fengchi_defaults() {
  local gov base pol path name val plist changed=0
  for gov in hmbird scx; do
    case "$gov" in
      hmbird) plist="target_loads up_threshold down_threshold freq_step sampling_rate soft_freq_min soft_freq_max soft_freq_min_ua soft_freq_max_ua apply_freq_immediately" ;;
      scx) plist="target_loads up_threshold down_threshold freq_step sampling_rate" ;;
    esac
    for base in /sys/devices/system/cpu/cpufreq/policy*; do
      [ -d "$base/$gov" ] || continue
      pol=${base##*/}
      for name in $plist; do
        path="$base/$gov/$name"
        [ -f "$path" ] || continue
        grep -q "^${path}=" "$FENGCHI_FILE" 2>/dev/null && continue
        case "$gov:$name" in
          hmbird:target_loads) val=90 ;;
          hmbird:up_threshold) val=85 ;;
          hmbird:down_threshold) val=80 ;;
          hmbird:freq_step) val=1 ;;
          hmbird:sampling_rate) val=8000 ;;
          hmbird:soft_freq_min) val=0 ;;
          hmbird:soft_freq_max) val=max ;;
          hmbird:soft_freq_min_ua|hmbird:soft_freq_max_ua) val=-1 ;;
          hmbird:apply_freq_immediately) val=1 ;;
          scx:target_loads) val=80 ;;
          scx:up_threshold) val=90 ;;
          scx:down_threshold) val=80 ;;
          scx:freq_step) val=1 ;;
          scx:sampling_rate) val=8000 ;;
          *) continue ;;
        esac
        [ -w "$path" ] || chmod 644 "$path" 2>/dev/null
        cur=$(cat "$path" 2>/dev/null | tr -d '\n\r')
        [ "$cur" = "$val" ] && continue
        printf '%s\n' "$val" > "$path" 2>/dev/null && changed=$((changed+1))
      done
    done
  done
  [ "$changed" -gt 0 ] && log "  风驰默认参数已应用（$changed 项，未保存项才写入）"
  return 0
}

# 应用 WebUI 保存的风驰参数（hmbird/scx governor 参数 + hmbird-II 全局）
apply_fengchi_tunables() {
  apply_fengchi_defaults
  [ -f "$FENGCHI_FILE" ] || return 0
  local line path val cur
  while IFS= read -r line || [ -n "$line" ]; do
    case "$line" in ''|'#'*) continue ;; esac
    case "$line" in *=*) ;; *) continue ;; esac
    path=${line%%=*}; val=${line#*=}
    if [ "$path" = LLCC_MAX_FREQ ]; then
      case "$val" in ''|*[!0-9]*) continue ;; esac
      for f in /sys/devices/system/cpu/bus_dcvs/LLCC/*/max_freq; do
        [ -f "$f" ] || continue
        chmod 644 "$f" 2>/dev/null
        printf '%s\n' "$val" > "$f" 2>/dev/null
        chmod 444 "$f" 2>/dev/null
      done
      continue
    fi
    case "$path" in
      /sys/devices/system/cpu/cpufreq/policy*/hmbird/*|/sys/devices/system/cpu/cpufreq/policy*/scx/*|/proc/sys/hmbird_II/*) ;;
      *) continue ;;
    esac
    printf '%s' "$val" | grep -Eq '^[A-Za-z0-9.;:_-]+$' || continue
    [ -f "$path" ] || continue
    [ -w "$path" ] || chmod 644 "$path" 2>/dev/null
    cur=$(cat "$path" 2>/dev/null | tr -d '\n\r')
    [ "$cur" = "$val" ] && continue
    printf '%s\n' "$val" > "$path" 2>/dev/null || log "  WARN: 风驰参数写入失败 $path"
  done < "$FENGCHI_FILE"
}

# 风驰是否具备接管能力：厂商节点或可用 hmbird/scx 调速器
fengchi_available() {
  local pol avail
  for pol in $POLICIES; do
    avail=$(cat "$CPUFREQ/$pol/scaling_available_governors" 2>/dev/null)
    case " $avail " in *" hmbird "*|*" scx "*) return 0 ;; esac
  done
  [ -d /proc/game_opt ] || return 1
  [ -d /proc/sys/hmbird_II ] || [ -d /proc/hmbird_sched ] || [ -d /proc/sys/oplus_sched_ext ] || return 1
  return 0
}

# 本局实际使用哪种后端：auto 有风驰走风驰，没有风驰走 FAS
game_mode_effective() {
  case "$GAME_TAKEOVER" in
    auto) if fengchi_available; then echo system; else echo fas; fi ;;
    fengchi|system) echo system ;;
    fas) echo fas ;;
    *) echo system ;;
  esac
}

# FAS 独占：让厂商不要压 CPU 频率上限；退出时还原
fas_suppress_on() {
  node=/proc/game_opt/disable_cpufreq_limit
  [ -w "$node" ] || return 0
  [ -f "$FAS_SUPPRESS_FILE" ] || cat "$node" > "$FAS_SUPPRESS_FILE" 2>/dev/null
  printf '1\n' > "$node" 2>/dev/null && FAS_SUPPRESSED=1
}
fas_suppress_off() {
  node=/proc/game_opt/disable_cpufreq_limit
  [ "$FAS_SUPPRESSED" = "1" ] || return 0
  if [ -f "$FAS_SUPPRESS_FILE" ]; then
    cat "$FAS_SUPPRESS_FILE" > "$node" 2>/dev/null
    rm -f "$FAS_SUPPRESS_FILE"
  else
    printf '0\n' > "$node" 2>/dev/null
  fi
  FAS_SUPPRESSED=0
}

# ---- 辅助调速器：保持当前 governor，只搬 scaling_max_freq 天花板 ----
aux_pids() {
  # auxgov 由 mksh 执行，comm 是 sh；只认 pid 文件里的进程并校验命令行，
  # 不能用 pgrep -f（会把调用方自己的命令行也匹配进来）。
  local p cmd
  p=$(cat "$RUN_DIR/aux.pid" 2>/dev/null)
  case "$p" in ''|*[!0-9]*) return 0 ;; esac
  [ -r "/proc/$p/cmdline" ] || return 0
  cmd=$(tr '\000' ' ' < "/proc/$p/cmdline" 2>/dev/null)
  case "$cmd" in *" $MODDIR/bin/auxgov.sh "*) echo "$p" ;; esac
}
aux_stop() {
  local p
  p=$(aux_pids)
  [ -n "$p" ] && kill $p 2>/dev/null
  rm -f "$RUN_DIR/aux.pid"
  AUX_PID=""; AUX_ACTIVE=0
}

# 辅助调速内联实现：不再启动 auxgov 子进程。
aux_snapshot() {
  # 按 CPU 逐行读一次 /proc/stat，按簇累加；只做 shell 内建读取，不 fork
  local name u n sc i w irq sirq st rest cpu pol cpus pb pi
  for pol in $AUX_POLICIES; do
    eval "AUX_BUSY_$pol=0; AUX_IDLE_$pol=0"
  done
  while read -r name u n sc i w irq sirq st rest; do
    case "$name" in cpu[0-9]*) ;; *) continue ;; esac
    cpu=${name#cpu}
    for pol in $AUX_POLICIES; do
      eval "cpus=\" \$AUX_CPUS_$pol \""
      case "$cpus" in
        *" $cpu "*) ;;
        *) continue ;;
      esac
      eval "pb=\$AUX_BUSY_$pol; pi=\$AUX_IDLE_$pol"
      eval "AUX_BUSY_$pol=$((pb + u + n + sc + irq + sirq)); AUX_IDLE_$pol=$((pi + i + w))"
    done
  done < /proc/stat
}

aux_write_max() {
  local pol=$1 idx=$2 freqs f node cur
  eval "freqs=\"\$AUX_FREQS_$pol\""
  set -- $freqs
  eval "f=\${$idx}"
  [ -n "$f" ] || return 0
  node="$CPUFREQ/$pol/scaling_max_freq"
  [ -e "$node" ] || return 0
  read -r cur < "$node" 2>/dev/null
  [ "$cur" = "$f" ] && return 0
  printf '%s\n' "$f" > "$node" 2>/dev/null || {
    chmod 644 "$node" 2>/dev/null
    printf '%s\n' "$f" > "$node" 2>/dev/null
  }
}

aux_init() {
  local item pol cap freqs n f cap_i floor_i fl cpus
  AUX_POLICIES=""; AUX_ACTIVE=0; AUX_TICK=0; AUX_LAST_SAMPLE=0; AUX_LAST_GOV=0
  for item in $CPU_CAPS; do
    pol=${item%%:*}; cap=${item##*:}
    [ -d "$CPUFREQ/$pol" ] || continue
    freqs=$(cat "$CPUFREQ/$pol/scaling_available_frequencies" 2>/dev/null)
    [ -n "$freqs" ] || continue
    n=0; cap_i=1; floor_i=1
    for f in $freqs; do n=$((n+1)); [ "$f" -le "$cap" ] && cap_i=$n; done
    fl=$(( cap * AUX_FLOOR / 100 ))
    n=0
    for f in $freqs; do n=$((n+1)); [ "$f" -le "$fl" ] && floor_i=$n; done
    [ "$floor_i" -gt "$cap_i" ] && floor_i=$cap_i
    cpus=""
    read -r cpus < "$CPUFREQ/$pol/affected_cpus" 2>/dev/null
    [ -n "$cpus" ] || cpus=""
    eval "AUX_FREQS_$pol=\"\$freqs\"; AUX_CAPIDX_$pol=$cap_i; AUX_FLOORIDX_$pol=$floor_i; AUX_IDX_$pol=$cap_i; AUX_CPUS_$pol=\"\$cpus\"; AUX_SMOOTH_$pol=50; AUX_LASTCHG_$pol=0"
    AUX_POLICIES="$AUX_POLICIES $pol"
    aux_write_max "$pol" "$cap_i"
  done
  [ -n "$AUX_POLICIES" ] || return 1
  # prime 簇 = 硬件最高频所在 policy（AUX_PRIME_BIAS 用）
  AUX_PRIME_POL=""
  local _maxhw=0 _hw
  for item in $CPU_CAPS; do
    pol=${item%%:*}
    _hw=$(cat "$CPUFREQ/$pol/cpuinfo_max_freq" 2>/dev/null)
    case "$_hw" in ''|*[!0-9]*) continue ;; esac
    if [ "$_hw" -gt "$_maxhw" ]; then _maxhw=$_hw; AUX_PRIME_POL=$pol; fi
  done
  [ "$AUX_PRIME_BIAS" -gt 0 ] && log "  AUX prime 簇: ${AUX_PRIME_POL:-none}（升档阈值 +${AUX_PRIME_BIAS}%）"
  {
    printf 'UP=%s\nDOWN=%s\nFLOOR=%s\nINTERVAL=%s\n' "$AUX_UP" "$AUX_DOWN" "$AUX_FLOOR" "$AUX_SAMPLE_SEC"
    printf 'CAPS="%s"\n' "$CPU_CAPS"
  } > "$AUX_CFG" 2>/dev/null
  aux_snapshot
  for pol in $AUX_POLICIES; do
    eval "AUX_PREV_BUSY_$pol=\$AUX_BUSY_$pol; AUX_PREV_IDLE_$pol=\$AUX_IDLE_$pol"
  done
  AUX_ACTIVE=1
  log "  辅助调速启动（内联/按簇/2s）：governor 不变，上下限 ${AUX_FLOOR}%..${CPU_CAPS}"
}

# CPU 温度（℃）：扫 thermal_zone 里 CPU/GPU/SoC 类热区取最大值（单点会低估大核温度）
read_cpu_temp_c() {
  local z t max=0 type
  for z in /sys/class/thermal/thermal_zone*; do
    [ -e "$z/temp" ] || continue
    type=$(cat "$z/type" 2>/dev/null)
    case "$type" in
      *cpu*|*cpullc*|*gpuss*|*gpu*|*soc*|*apcc*) ;;
      *) continue ;;
    esac
    t=$(cat "$z/temp" 2>/dev/null)
    case "$t" in ''|*[!0-9-]*) continue ;; esac
    [ "$t" -gt 1000 ] && t=$(( t / 1000 ))
    [ "$t" -gt "$max" ] && max=$t
  done
  echo "$max"
}

aux_step() {
  [ "$AUX_ACTIVE" = "1" ] || return 0
  [ "$STATE" = "normal" ] || { AUX_ACTIVE=0; return 0; }
  AUX_TICK=$((AUX_TICK + 1))
  # 温度保护：只有配了 AUX_TEMP_C 才读，省掉每轮几个 cat
  [ "${AUX_TEMP_C:-0}" -gt 0 ] && AUX_TEMP_MAX=$(read_cpu_temp_c)
  # 15 秒才检查一次风驰，避免每秒读 governor
  if [ $((AUX_TICK - AUX_LAST_GOV)) -ge "$AUX_GOV_CHECK" ]; then
    AUX_LAST_GOV=$AUX_TICK
    if is_fengchi_governor; then
      AUX_ACTIVE=0
      [ "$AUX_SKIP_LOGGED" = "1" ] || { log "  检测到风驰调速器，辅助调速让位"; AUX_SKIP_LOGGED=1; }
      return 0
    fi
  fi
  # 2 秒采样一次，其余每秒只做一次 tick 判断
  if [ $((AUX_TICK - AUX_LAST_SAMPLE)) -lt "$AUX_SAMPLE_SEC" ]; then
    return 0
  fi
  AUX_LAST_SAMPLE=$AUX_TICK
  aux_snapshot
  local pol idx hi lo old pb pi db di tot load smooth dwell
  for pol in $AUX_POLICIES; do
    eval "pb=\$AUX_PREV_BUSY_$pol; pi=\$AUX_PREV_IDLE_$pol"
    eval "db=\$AUX_BUSY_$pol; di=\$AUX_IDLE_$pol"
    db=$((db - pb)); di=$((di - pi))
    eval "AUX_PREV_BUSY_$pol=\$AUX_BUSY_$pol; AUX_PREV_IDLE_$pol=\$AUX_IDLE_$pol"
    tot=$((db + di))
    [ "$tot" -le 0 ] && continue
    load=$((db * 100 / tot))
    eval "smooth=\$(( ( \$AUX_SMOOTH_$pol * 3 + load ) / 4 ))"
    eval "AUX_SMOOTH_$pol=$smooth"
    eval "idx=\$AUX_IDX_$pol; hi=\$AUX_CAPIDX_$pol; lo=\$AUX_FLOORIDX_$pol; old=\$AUX_IDX_$pol"
    # 频率表是升序（idx 越大频率越高）：
    #   hi = 日用封顶档（不能超过）、lo = 允许的最低档（不能低于）
    # 超温快通道：无视负载与最小驻留，直接降 AUX_STEP_DOWN 档
    if [ "${AUX_TEMP_C:-0}" -gt 0 ] && [ "${AUX_TEMP_MAX:-0}" -ge "${AUX_TEMP_C}" ]; then
      idx=$((idx - ${AUX_STEP_DOWN:-1}))
      [ "$idx" -lt "$lo" ] && idx=$lo
      if [ "$idx" != "$old" ]; then
        eval "AUX_IDX_$pol=$idx; AUX_LASTCHG_$pol=$AUX_TICK"
        aux_write_max "$pol" "$idx"
        log "  AUX $pol 超温降档 (${AUX_TEMP_MAX}℃ >= ${AUX_TEMP_C}℃) $old -> $idx"
      fi
      continue
    fi
    # 最小驻留 4 秒，避免来回抖
    eval "dwell=\$AUX_LASTCHG_$pol"
    [ $((AUX_TICK - dwell)) -lt "$AUX_MIN_DWELL" ] && continue
    # AUX_PRIME_BIAS：prime 簇升档阈值上浮，大核更难被抬高
    local up_thr="$AUX_UP" dn_thr="$AUX_DOWN"
    [ "$pol" = "$AUX_PRIME_POL" ] && up_thr=$((AUX_UP + ${AUX_PRIME_BIAS:-0}))
    # AUX_HYST：降档滞回，负载要明显低于 down 才降
    [ "${AUX_HYST:-0}" -gt 0 ] && dn_thr=$((AUX_DOWN - AUX_HYST))
    if [ "$smooth" -ge "$up_thr" ]; then
      local step="${AUX_STEP_UP:-1}"
      [ "$smooth" -ge $((up_thr + 10)) ] && step=$((step + 1))   # 远超阈值时翻倍
      idx=$((idx + step))
      [ "$idx" -gt "$hi" ] && idx=$hi
    elif [ "$smooth" -le "$dn_thr" ]; then
      idx=$((idx - ${AUX_STEP_DOWN:-1}))
      [ "$idx" -lt "$lo" ] && idx=$lo
    fi
    if [ "$idx" != "$old" ]; then
      eval "AUX_IDX_$pol=$idx; AUX_LASTCHG_$pol=$AUX_TICK"
      aux_write_max "$pol" "$idx"
    fi
  done
}

aux_start() {
  [ "${AUX_ENABLED:-0}" = "1" ] || return 0
  [ "$STATE" = "game" ] && return 0
  [ "$AUX_ACTIVE" = "1" ] && return 0
  if is_fengchi_governor; then
    AUX_ACTIVE=0
    [ "$AUX_SKIP_LOGGED" = "1" ] || { log "  检测到风驰调速器（hmbird/scx），辅助调速让位"; AUX_SKIP_LOGGED=1; }
    return 0
  fi
  AUX_SKIP_LOGGED=0
  aux_init || log "  WARN: 辅助调速初始化失败（无可用 policy）"
}

# 主循环把原来的 sleep N 换成 1 秒 tick，辅助调速与主逻辑共用进程
sleep_aux() {
  local n="${1:-0}" i=0
  case "$n" in ''|*[!0-9]*) n=0 ;; esac
  # 未启用/未激活 AUX 时也要按秒醒来守 GPU 上限：
  # perfd/fpsgo 顶回 max_gpuclk 的速度比 INTERVAL 快得多（实测 1~2 秒一次），
  # 一次睡满 INTERVAL 就只能和它拉锯，用户看到的是「配置的上限不生效」。
  # 游戏态放权给系统，不守，直接睡满。
  if [ "${AUX_ENABLED:-0}" != "1" ] || [ "$AUX_ACTIVE" != "1" ]; then
    if [ "$STATE" = "game" ] || [ -z "$GPU" ] || [ -z "$GPU_NORMAL" ]; then
      sleep "$n"
      return 0
    fi
    # 0.5 秒一档：perfd 回写很快，1 秒仍会有约 40% 时间被抓回去
    local k=0 lim=$(( n * 2 ))
    while [ "$k" -lt "$lim" ]; do
      sleep 0.5 2>/dev/null || sleep 1
      k=$((k + 1))
      patrol_gpu_max
    done
    return 0
  fi
  while [ "$i" -lt "$n" ]; do
    aux_step
    sleep 1
    i=$((i + 1))
    patrol_gpu_max
  done
}

# ---- FAS：帧感知接管（游戏配置选择 fas 时启用）----
fas_pids() {
  local d c
  for d in /proc/[0-9]*; do
    [ -r "$d/comm" ] || continue
    read -r c < "$d/comm" 2>/dev/null || continue
    [ "$c" = "fas-rs" ] && echo "${d#/proc/}"
  done
}
fas_gen_cfg() {
  local pkg first=1
  {
    printf '[config]\nkeep_std = false\nscene_game_list = false\n\n[game_list]\n'
    for pkg in $GAME_PKGS; do
      if [ "$FAS_TARGET_FPS" -gt 60 ]; then
        printf '"%s" = [60, %s]\n' "$pkg" "$FAS_TARGET_FPS"
      else
        printf '"%s" = [30, %s]\n' "$pkg" "$FAS_TARGET_FPS"
      fi
    done
    for m in powersave balance performance fast; do
      printf '\n[%s]\nmargin_fps = %s\ncore_temp_thresh = %s\n' "$m" "$FAS_MARGIN_FPS" "$((FAS_TEMP_C * 1000))"
    done
  } > "$FAS_CFG.tmp"
  mv -f "$FAS_CFG.tmp" "$FAS_CFG" 2>/dev/null
  # fas-rs 固定读取 /sdcard/Android/fas-rs/games.toml；写前备份用户原配置
  [ -f "$FAS_USER_BAK" ] || cp "$FAS_USER_CFG" "$FAS_USER_BAK" 2>/dev/null
  cp "$FAS_CFG" "$FAS_USER_CFG" 2>/dev/null
}
fas_reset_cpu() {
  local node pol hw lo
  for node in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
    [ -r "$node" ] || continue
    pol=${node%/cpuinfo_max_freq}; pol=${pol##*/}
    hw=""; lo=""
    read -r hw < "$node" 2>/dev/null
    read -r lo < "$CPUFREQ/$pol/cpuinfo_min_freq" 2>/dev/null
    [ -e "$CPUFREQ/$pol/scaling_max_freq" ] || continue
    [ -n "$lo" ] && printf '%s\n' "$lo" > "$CPUFREQ/$pol/scaling_min_freq" 2>/dev/null
    [ -n "$hw" ] && printf '%s\n' "$hw" > "$CPUFREQ/$pol/scaling_max_freq" 2>/dev/null
  done
}
fas_stop() {
  local p
  p=$(fas_pids)
  [ -n "$p" ] && kill $p 2>/dev/null
  [ "$FAS_ACTIVE" = "1" ] && fas_reset_cpu
  fas_suppress_off
  FAS_ACTIVE=0
  FAS_PID=""
  # 还原用户自己的 FAS 配置，避免模块永久覆盖
  [ -f "$FAS_USER_BAK" ] && cp "$FAS_USER_BAK" "$FAS_USER_CFG" 2>/dev/null
}
fas_start() {
  [ "$GAME_MODE_ACTIVE" = "fas" ] || return 1
  [ "$FAS_FAILED" = "1" ] && return 1
  [ -x "$FAS_BIN" ] || { log "  WARN: 未找到 fas-rs，回退系统接管"; return 1; }
  [ -d /sys/fs/bpf ] || { log "  WARN: 内核无 bpf，回退系统接管"; return 1; }
  # 清掉旧原型留下的回调插件，避免它去操作已停用的模块
  rm -f /dev/fas_rs/extensions/hybrid_arbiter.lua
  if [ -n "$(fas_pids)" ]; then
    printf '%s\n' "$FAS_MODE" > /dev/fas_rs/mode 2>/dev/null
    FAS_ACTIVE=1
    return 0
  fi
  fas_gen_cfg
  setsid "$FAS_BIN" run "$FAS_CFG" > "$RUN_DIR/fas.log" 2>&1 </dev/null &
  FAS_PID=$!
  sleep 2
  fas_pids | grep -q . || { log "  WARN: FAS 启动失败（见 run/fas.log），回退系统接管"; return 1; }
  printf '%s\n' "$FAS_MODE" > /dev/fas_rs/mode 2>/dev/null
  FAS_ACTIVE=1
  FAS_OK=0
  FAS_TS=$SECONDS
  log "  FAS 已接管：目标 ${FAS_TARGET_FPS}fps 裕量 ${FAS_MARGIN_FPS} 温控 ${FAS_TEMP_C}℃ 档位 ${FAS_MODE}"
  return 0
}

# ══ SoC 基线档案 ═════════════════════════════════════════════════════════════
# 与二进制引擎 soc_profile.cpp 同源同语义：
#   文件 <模块>/profiles/<SoC>.toml，先按 <soc>.toml 精确找，再用 [soc] aliases 扫全部 toml。
#   soft_limit 是日常红线：和百分比封顶取更小者，游戏态自动解除（游戏走 unlock_cpu_game）。
#   target_loads / hispeed_freq / up_rate_limit_us / down_rate_limit_us 写
#   policy*/<当前调速器>/ 同名节点，节点不存在就跳过（不同 governor 参数名不一样，不报错）。
#   参考 CSet 的 profiles 分层思路；只写硬件基线，用户开关一律在 powerd.conf。

profile_soc_keys() {
  # 与二进制 detect_soc_key 对齐：board.platform + soc.model + hardware
  local a b c
  a=$(getprop ro.board.platform 2>/dev/null)
  b=$(getprop ro.soc.model 2>/dev/null)
  c=$(getprop ro.hardware 2>/dev/null)
  printf '%s %s %s\n' "$a" "$b" "$c"
}

# aliases 行是否命中本机 SoC 标识；命中返回 0
profile_alias_match() {
  local f="$1" keys="$2" al k
  al=$(sed -n 's/^[[:space:]]*aliases[[:space:]]*=[[:space:]]*//p' "$f" 2>/dev/null | head -1)
  [ -n "$al" ] || return 1
  al=$(printf '%s' "$al" | tr -d '[]",' | tr 'A-Z' 'a-z')
  for k in $keys; do
    [ -n "$k" ] || continue
    k=$(printf '%s' "$k" | tr 'A-Z' 'a-z')
    case " $al " in *" $k "*) return 0 ;; esac
  done
  return 1
}

# 解析 profile 文件 → PROFILE_SOC / PROFILE_SOFT / PROFILE_GOV_ROWS
# 行格式：policy|key|value ，便于 IFS='|' 稳定切分
profile_parse() {
  local f="$1" line sec="" key val pol soft="" rows="" soc=""
  while IFS= read -r line || [ -n "$line" ]; do
    line=${line%$CR}
    # 行内注释（' #' 之后全部丢弃），再跳过空行与纯注释
    case "$line" in *' #'*) line=${line%%' #'*} ;; esac
    case "$line" in ''|'#'*) continue ;; esac
    case "$line" in
      '['*']')
        sec=${line#\[}
        sec=${sec%\]}
        continue
        ;;
    esac
    case "$line" in *=*) ;; *) continue ;; esac
    key=$(printf '%s' "${line%%=*}" | tr -d ' \t')
    val=${line#*=}
    # 去首尾空白（toml 的 "key = value" 两侧都是空格）
    val=$(printf '%s' "$val" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
    case "$val" in
      \"*\") val=${val#\"}; val=${val%\"} ;;
    esac
    case "$sec" in
      soc)
        [ "$key" = "soc" ] && soc=$val
        ;;
      policy.*)
        pol=${sec#policy.}
        [ -n "$pol" ] || continue
        case "$key" in
          soft_limit|cset_soft_limit)
            case "$val" in ''|*[!0-9]*) continue ;; esac
            [ "$val" -gt 0 ] && soft="$soft $pol:$val"
            ;;
          target_loads)
            [ -n "$val" ] && rows="${rows}${pol}|${key}|${val}
"
            ;;
          hispeed_freq|up_rate_limit_us|down_rate_limit_us)
            case "$val" in ''|*[!0-9-]*) continue ;; esac
            [ "$val" = "-1" ] && continue
            rows="${rows}${pol}|${key}|${val}
"
            ;;
        esac
        ;;
    esac
  done < "$f"
  PROFILE_SOC=$soc
  PROFILE_SOFT=${soft# }
  PROFILE_GOV_ROWS=$rows
}

profile_load() {
  PROFILE_LOADED=0
  PROFILE_SOC=""
  PROFILE_SOFT=""
  PROFILE_GOV_ROWS=""
  [ "${PROFILE_AUTO:-1}" = "1" ] || { log "SoC 基线: PROFILE_AUTO=0，不加载"; return 0; }
  local dir="${PROFILE_DIR:-$MODDIR/profiles}"
  [ -d "$dir" ] || { log "SoC 基线: 目录不存在 $dir"; return 0; }
  local keys f="" lo f2 cand
  keys=$(profile_soc_keys)
  # 精确查找：文件名大小写各试一次（profiles/SM8850.toml 与 sm8850.toml 都要认）
  for lo in $keys; do
    [ -n "$lo" ] || continue
    for cand in "$dir/$lo.toml" \
                "$dir/$(printf '%s' "$lo" | tr 'A-Z' 'a-z').toml" \
                "$dir/$(printf '%s' "$lo" | tr 'a-z' 'A-Z').toml"; do
      [ -f "$cand" ] && { f=$cand; break 2; }
    done
  done
  if [ -z "$f" ]; then
    for f2 in "$dir"/*.toml; do
      [ -f "$f2" ] || continue
      profile_alias_match "$f2" "$keys" && { f=$f2; break; }
    done
  fi
  [ -n "$f" ] || { log "SoC 基线: 未匹配 soc=[$keys] dir=$dir"; return 0; }
  profile_parse "$f"
  PROFILE_LOADED=1
  log "SoC 基线: 已加载 ${PROFILE_SOC:-?}（$f）soft=[$PROFILE_SOFT]"
}

# 日常红线：把 CPU_CAPS 压到 soft_limit 以内（游戏态不受影响，游戏走 unlock_cpu_game）
profile_apply_soft() {
  [ "$PROFILE_LOADED" = "1" ] || return 0
  [ -n "$PROFILE_SOFT" ] || return 0
  local item pol cap sl x ncaps=""
  for item in $CPU_CAPS; do
    pol=${item%:*}
    cap=${item##*:}
    sl=0
    for x in $PROFILE_SOFT; do
      if [ "${x%%:*}" = "$pol" ]; then sl=${x##*:}; break; fi
    done
    if [ "$sl" -gt 0 ] && [ "$cap" -gt "$sl" ]; then
      cap=$(snap_freq "$pol" "$sl")
      [ "$cap" -gt "$sl" ] && cap=$sl
      log "  SoC 基线压制 $pol -> ${cap}kHz（红线 ${sl}kHz）"
    fi
    ncaps="$ncaps $pol:$cap"
  done
  CPU_CAPS="${ncaps# }"
  BASE_CAPS="$CPU_CAPS"
}

# 调速器参数：写 policy*/<当前governor>/ 同名节点
profile_apply_gov() {
  [ "$PROFILE_LOADED" = "1" ] || return 0
  [ "${PROFILE_GOV_PARAMS:-1}" = "1" ] || return 0
  [ -n "$PROFILE_GOV_ROWS" ] || return 0
  local pol key val gov node wrote=0
  while IFS='|' read -r pol key val; do
    [ -n "$pol" ] || continue
    [ -n "$key" ] || continue
    gov=""
    read -r gov < "$CPUFREQ/$pol/scaling_governor" 2>/dev/null
    [ -n "$gov" ] || continue
    # 参数可能在 <policy>/<gov>/ 下，也可能直接挂在 <policy>/（各 ROM 不同）
    node="$CPUFREQ/$pol/$gov/$key"
    [ -e "$node" ] || node="$CPUFREQ/$pol/$key"
    [ -e "$node" ] || continue
    if printf '%s\n' "$val" > "$node" 2>/dev/null; then wrote=$((wrote + 1)); fi
  done <<PEOF
$PROFILE_GOV_ROWS
PEOF
  [ "$wrote" -gt 0 ] && log "  SoC 基线调速器参数: 写入 $wrote 项"
  return 0
}

# ---- 场景化日用（参考 CSet daily_efficiency）：在日用封顶之上再夹一层 ----
scene_detect() {
  local app="$FG_APPS"
  [ "$FG_SLEEP" = "1" ] && { echo static; return; }
  [ -n "$app" ] || { echo interactive; return; }
  case " $SCENE_CAMERA_PKGS " in *" $app "*) echo camera; return ;; esac
  case " $SCENE_NAV_PKGS " in *" $app "*) echo navigation; return ;; esac
  case " $SCENE_READING_PKGS " in *" $app "*) echo reading; return ;; esac
  case " $SCENE_SOCIAL_PKGS " in *" $app "*) echo social; return ;; esac
  case " $SCENE_MUSIC_PKGS " in *" $app "*) echo music; return ;; esac
  case " $SCENE_MEDIA_PKGS " in *" $app "*) echo media; return ;; esac
  echo interactive
}

scene_pct() {
  case "$1" in
    interactive) echo "$SCENE_INTERACTIVE_PCT" ;;
    static) echo "$SCENE_STATIC_PCT" ;;
    media) echo "$SCENE_MEDIA_PCT" ;;
    music) echo "$SCENE_MUSIC_PCT" ;;
    social) echo "$SCENE_SOCIAL_PCT" ;;
    reading) echo "$SCENE_READING_PCT" ;;
    navigation) echo "$SCENE_NAV_PCT" ;;
    camera) echo "$SCENE_CAMERA_PCT" ;;
    *) echo 0 ;;
  esac
}

# 顶档削频：非 prime 簇夹掉最顶 N 个频点（CSet top_bin_shave_bins 思路）
scene_shave() {
  local pol="$1" cap="$2" is_prime="$3" freqs n i idx target
  [ "$TOP_SHAVE" -gt 0 ] || { echo "$cap"; return; }
  [ "$is_prime" = "1" ] && [ "$TOP_SHAVE_PROTECT_PRIME" = "1" ] && { echo "$cap"; return; }
  freqs=$(cat "$CPUFREQ/$pol/scaling_available_frequencies" 2>/dev/null)
  [ -n "$freqs" ] || { echo "$cap"; return; }
  n=0; idx=0
  for i in $freqs; do
    n=$((n+1))
    [ "$i" -le "$cap" ] && idx=$n
  done
  target=$((idx - TOP_SHAVE))
  [ "$target" -lt 1 ] && target=1
  n=0
  for i in $freqs; do
    n=$((n+1))
    [ "$n" = "$target" ] && { echo "$i"; return; }
  done
  echo "$cap"
}

scene_apply() {
  local scene="$1" pct caps="" item pol cap hw is_prime maxhw=0 f
  # prime 簇 = 硬件最高频所在 policy
  for item in $BASE_CAPS; do
    pol=${item%:*}
    f=$(cat "$CPUFREQ/$pol/cpuinfo_max_freq" 2>/dev/null)
    case "$f" in ''|*[!0-9]*) continue ;; esac
    [ "$f" -gt "$maxhw" ] && maxhw=$f
  done
  pct=$(scene_pct "$scene")
  for item in $BASE_CAPS; do
    pol=${item%:*}; cap=${item##*:}
    is_prime=0
    hw=$(cat "$CPUFREQ/$pol/cpuinfo_max_freq" 2>/dev/null)
    case "$hw" in ''|*[!0-9]*) hw=0 ;; esac
    [ "$hw" -gt 0 ] && [ "$hw" = "$maxhw" ] && is_prime=1
    if [ "$pct" -gt 0 ] && [ "$hw" -gt 0 ]; then
      local p=$pct
      [ "$is_prime" = "1" ] && p=$(( pct - SCENE_BIG_OFFSET ))
      [ "$p" -lt 20 ] && p=20
      local sc=$(( hw * p / 100 ))
      sc=$(snap_freq "$pol" "$sc")
      [ "$sc" -lt "$cap" ] && cap=$sc
    fi
    cap=$(scene_shave "$pol" "$cap" "$is_prime")
    caps="$caps $pol:$cap"
  done
  CPU_CAPS="${caps# }"
}

update_scene() {
  local scene now
  [ "$SCENE_ENABLED" = "1" ] || return 0
  scene=$(scene_detect)
  now=$SECONDS
  [ "$scene" = "$SCENE_CUR" ] && return 0
  # static 立即生效；其余需要最小驻留，避免来回切
  if [ -n "$SCENE_CUR" ] && [ "$scene" != "static" ] && [ "$SCENE_CUR" != "static" ]; then
    [ $((now - SCENE_SINCE)) -lt "$SCENE_MIN_DWELL_SEC" ] && return 0
  fi
  SCENE_CUR="$scene"; SCENE_SINCE=$now
  scene_apply "$scene"
  log "  日用场景 -> $scene，上限=$CPU_CAPS"
  apply_cpu_caps
  [ "${AUX_ENABLED:-0}" = "1" ] && [ "$STATE" = "normal" ] && { AUX_ACTIVE=0; aux_init; }
}

apply_normal() {
  local prev="$STATE"
  # LIMIT_MODE=off：完全不限频。守护仍活着，方便 WebUI/APP 随时切回来。
  if [ "$LIMIT_MODE" = "off" ]; then
    if [ "$prev" != "off" ]; then
      fas_stop
      aux_stop
      GAME_MODE_ACTIVE=""
      restore_game_perms
      restore_cpu_caps
      restore_gpu_nodes 2>/dev/null
      [ "$GPU_OK" = "1" ] && restore_gpu_nodes
      APPLIED_GAME_PKG=""
      GAME_PKG=""
      log "→ 限频已关闭（LIMIT_MODE=off），CPU/GPU 恢复系统默认"
      set_state off
    fi
    return 0
  fi
  if [ "$prev" != "normal" ]; then
    # 离开游戏：先停 FAS/辅助调速，再恢复日用上限
    fas_stop
    aux_stop
    FAS_FAILED=0
    FAS_OK=0
    GAME_MODE_ACTIVE=""
    log "→ 常态 GPU=${GPU_NORMAL} CPU: $CPU_CAPS"
    # 收权：先恢复游戏期间交给系统的节点权限，再施加常态限制
    restore_game_perms
    if [ "${GPU_BOOST_CONTROL:-1}" = "1" ] && [ "$prev" = "game" ]; then
      gpu_min_to_floor 2>/dev/null
    fi
    apply_cpu_caps
    # 无可写 GPU 节点时不再空写；有节点也只向下夹（尊重系统更低的设置）
    [ "$GPU_OK" = "1" ] && force_gpu_max
    APPLIED_GAME_PKG=""
    GAME_PKG=""
    set_state normal
  else
    patrol_cpu_caps
    if [ -n "$GPU" ]; then
      local cur_gpu=""
      read -r cur_gpu < "$GPU" 2>/dev/null
      case "$cur_gpu" in ''|*[!0-9]*) ;; *)
        case "$GPU" in
          */gpu_max_clock|*/max_clock_mhz|*/custom_boost_gpu_freq|*/custom_upbound_gpu_freq) cur_gpu=$(( cur_gpu * 1000000 )) ;;
        esac
        [ "$cur_gpu" -gt "$GPU_NORMAL" ] && write_gpu "$GPU_NORMAL"
      ;; esac
    fi
    patrol_gpu_max
    patrol_gpu_min
  fi
  # 日用辅助调速：governor 不变，只动态搬上限；未启用时完全不介入
  aux_start
}

apply_game() {
  # 任何接管模式进入/保持游戏，辅助调速都必须停止，避免继续压游戏频率上限
  aux_stop
  [ -z "$GAME_MODE_ACTIVE" ] && GAME_MODE_ACTIVE=$(game_mode_effective)
  if [ "$STATE" = "game" ] &&
     [ "$APPLIED_GAME_PKG" = "$GAME_PKG" ] && [ "$GAME_REENTER" = "0" ]; then
    # FAS 异常退出时在游戏内重新拉起；已判定无帧数据则不再重试
    if [ "$GAME_MODE_ACTIVE" = "fas" ] && [ "$FAS_ACTIVE" != "1" ]; then
      fas_start || log "  WARN: FAS 重启失败"
    fi
    return 0
  fi
  local was_reenter="$GAME_REENTER"
  gpumin_reset quiet
  GAME_MODE_ACTIVE=$(game_mode_effective)
  [ "$GAME_TAKEOVER" = "auto" ] && log "  auto 后端选择: $GAME_MODE_ACTIVE"
  [ "$APPLIED_GAME_PKG" != "$GAME_PKG" ] && { FAS_FAILED=0; FAS_OK=0; }
  APPLIED_GAME_PKG=$GAME_PKG
  GAME_REENTER=0
  if [ "$STATE" = "game" ] && [ "$was_reenter" = "1" ]; then
    log "  游戏回到前台(宽限期内恢复): $GAME_PKG"
  else
    log "  游戏前台进入: $GAME_PKG"
    case "$GAME_MODE_ACTIVE" in
      fas) log "→ 游戏解锁到硬件最高频率，交由 FAS 帧感知接管（压制厂商限频）" ;;
      *) log "→ 游戏解锁到硬件最高频率 GPU_MAX=${GPU_MAX_HZ:-?}Hz GPU_MIN=${GPU_MIN_HZ:-?}Hz，交还系统（风驰）接管" ;;
    esac
  fi

  unlock_cpu_game
  if [ "$GPU_OK" = "1" ] && [ -n "$GPU_MAX_HZ" ]; then
    write_gpu "$GPU_MAX_HZ" unlock
  fi
  if [ -n "$GPU_PWRLEVEL" ]; then
    gpu_write_node "$GPU_PWRLEVEL" 0 || log 'WARN: 游戏 GPU pwrlevel 写入失败'
  fi
  if [ "${GPU_BOOST_CONTROL:-1}" = "1" ] && [ -n "$GPU_MIN" ] && [ -n "$GPU_MIN_HZ" ]; then
    local game_min_write
    if [ "$GPU_MIN_IS_MHZ" = "1" ]; then
      game_min_write=$(( GPU_MIN_HZ / 1000000 ))
    else
      game_min_write=$GPU_MIN_HZ
    fi
    gpu_write_node "$GPU_MIN" "$game_min_write"
    log "  游戏 GPU_MIN -> raw=$game_min_write normalized=${GPU_MIN_HZ}Hz"
  fi
  # FAS 接管时不把节点交给系统，避免厂商服务与帧感知控制器互相覆盖
  if [ "$GAME_MODE_ACTIVE" = "fas" ]; then
    :
  else
    # 权限交换：先解锁频率值，再把节点写权限交给系统，让厂商框架真正接管
    loosen_game_perms
  fi

  set_state game

  if [ "$GAME_MODE_ACTIVE" = "fas" ]; then
    aux_stop
    fas_suppress_on
    fas_start && return 0
    fas_suppress_off
    log "  FAS 接管失败，降级为系统接管"
    loosen_game_perms
  fi

  # 系统（风驰）接管：只解锁并交还系统，不启用 FAS，也不强制写厂商节点
  log "  系统（风驰）接管：不启用 FAS，不强制切换 governor"
  return 0
}

# ============ 游戏判定：前台窗口 + 退出宽限 ============
# 只看前台焦点（后台进程不算），窗口暂失交给退出宽限

# games.txt -> GAME_PKGS（去注释/空行/重复/CR），按 mtime 缓存，改动立即生效
CR=$(printf '\r')
load_game_pkgs() {
  local mtime _p
  mtime=$(stat -c '%Y' "$GAME_LIST" 2>/dev/null)
  if [ -n "$GAME_PKGS_LOADED" ] && [ -n "$mtime" ] && \
     [ "$mtime" = "$GAME_PKGS_MTIME" ]; then
    return 0
  fi
  GAME_PKGS=""
  if [ -f "$GAME_LIST" ]; then
    while IFS= read -r _p || [ -n "$_p" ]; do
      _p=${_p%$CR}
      _p=${_p%%[	 ]*}
      case "$_p" in
        \#*|"") continue ;;
      esac
      case " $GAME_PKGS " in
        *" $_p "*) continue ;;
      esac
      GAME_PKGS="$GAME_PKGS $_p"
    done < "$GAME_LIST"
  fi
  GAME_PKGS="${GAME_PKGS# }"
  GAME_PKGS_MTIME=$mtime
  GAME_PKGS_LOADED=1
}

game_exit_due() {
  if [ -z "$GAME_MISSING_SINCE" ]; then
    GAME_MISSING_SINCE=$NOW_SEC
    return 1
  fi
  [ $((NOW_SEC - GAME_MISSING_SINCE)) -ge "$GAME_EXIT_GRACE_SEC" ]
}

# WebUI 最近是否在轮询：30 秒内有 status 调用就保持快速检测
ui_active() {
  local mt now
  [ -f "$RUN_DIR/ui_seen" ] || return 1
  mt=$(stat -c '%Y' "$RUN_DIR/ui_seen" 2>/dev/null)
  case "$mt" in ''|*[!0-9]*) return 1 ;; esac
  now=$(date +%s)
  [ $((now - mt)) -le 30 ]
}

# ── 深度睡眠（force-idle）───────────────────────────────────────────────
# 与二进制引擎同一套条件：熄屏满 DS_IDLE_SEC 秒 + 未充电 + 非游戏。
# 复用同一份 deep_sleep.sh，所以两套引擎的深睡行为完全一致。
ds_charging_now() {
  local st=""
  st=$(cat /sys/class/power_supply/battery/status 2>/dev/null)
  case "$st" in Charging|Full|charging|full) return 0 ;; esac
  local on=""
  on=$(cat /sys/class/power_supply/battery/online 2>/dev/null)
  [ "$on" = "1" ] && return 0
  # 部分双电池机型：任一 usb/pc 口在线即视为充电
  for p in /sys/class/power_supply/usb/online /sys/class/power_supply/ac/online; do
    [ "$(cat "$p" 2>/dev/null)" = "1" ] && return 0
  done
  return 1
}

ds_stop() {
  [ -n "$DS_PID" ] || return 0
  kill "$DS_PID" 2>/dev/null
  local i=0
  while [ -d "/proc/$DS_PID" ] && [ "$i" -lt 10 ]; do sleep 1; i=$((i+1)); done
  [ -d "/proc/$DS_PID" ] && kill -9 "$DS_PID" 2>/dev/null
  DS_PID=""
  rm -f "$RUN_DIR/dsleep.pid" 2>/dev/null
}

ds_tick() {
  local now="$1" game="$2" should=0
  # dsleep.conf 的 enable= 与二进制引擎同源，10 秒缓存一次，避免每轮都读文件
  if [ $((now - DS_CFG_TS)) -ge 10 ]; then
    DS_CFG_TS=$now
    local e=""
    e=$(sed -n 's/^[[:space:]]*enable[[:space:]]*=[[:space:]]*//p' "$MODDIR/dsleep.conf" 2>/dev/null | tr -d ' \r' | tail -1)
    case "$e" in 0) DS_ENABLED=0 ;; 1) DS_ENABLED=1 ;; esac
  fi
  # 攒够 DS_IDLE_SEC 秒熄屏且未充电且非游戏才进深睡
  if [ "$DS_ENABLED" = "1" ] && [ "$FG_SLEEP" = "1" ] && [ "$game" = "0" ] && [ -x "$DS_SCRIPT" ]; then
    ds_charging_now || should=1
  fi
  if [ "$should" = "1" ]; then
    [ "$DS_OFF_SINCE" = "0" ] && DS_OFF_SINCE=$now
    if [ -z "$DS_PID" ] && [ $((now - DS_OFF_SINCE)) -ge "$DS_IDLE_SEC" ]; then
      if command -v setsid >/dev/null 2>&1; then
        setsid /system/bin/sh "$DS_SCRIPT" </dev/null >/dev/null 2>&1 &
      else
        nohup /system/bin/sh "$DS_SCRIPT" </dev/null >/dev/null 2>&1 &
      fi
      DS_PID=$!
      printf '%s\n' "$DS_PID" > "$RUN_DIR/dsleep.pid" 2>/dev/null
      log "  熄屏满 ${DS_IDLE_SEC} 秒：已启动深度睡眠守护 pid=$DS_PID"
    fi
  else
    DS_OFF_SINCE=0
    if [ -n "$DS_PID" ]; then
      ds_stop
      log "  深度睡眠守护已停止（亮屏/充电/进游戏）"
    fi
  fi
}

publish_status() {
  local body tmp scr=on shown_pkg="${GAME_PKG:-}" ls_seen soc_up
  [ "$FG_SLEEP" = "1" ] && scr=off
  # GAME_LAST_SEEN 初始是 0，:-, 不会替换 0，这里显式兜底成当前秒数
  ls_seen=${GAME_LAST_SEEN:-0}
  { [ "$ls_seen" = "0" ] || [ -z "$ls_seen" ]; } && ls_seen=$SECONDS
  soc_up=$(printf '%s' "${SOC:-}" | tr 'a-z' 'A-Z')
  # 游戏宽限期内保持显示当前未退出的游戏包名
  [ "$STATE" = "game" ] && [ -z "$shown_pkg" ] && shown_pkg="${APPLIED_GAME_PKG:-}"
  body="state=${STATE:-unknown}
engine=sh
pid=$$
game_proc=none
game_pkg=$shown_pkg
game_pid=
last_seen=$ls_seen
gpu_result=${GPU_MODEL:-${GPU_RESULT:-unknown}}
screen=$scr
scene=${SCENE_CUR:-}
soc=$soc_up"
  # 内容没变就不落盘：常态下每轮都写一次纯属浪费 IO
  [ "$body" = "$LAST_STATUS" ] && return 0
  LAST_STATUS="$body"
  tmp="$STATUS_FILE.tmp.$$"
  printf '%s\n' "$body" > "$tmp" 2>/dev/null && mv -f "$tmp" "$STATUS_FILE" 2>/dev/null
}

  # 优先 `dumpsys window displays`（约全量 1/3 CPU），解析不到焦点再退回全量。
  # 仅在解析出非空包名时锁定，防副屏 mCurrentFocus=null 遮蔽主屏。
  # 输出 "ok sleeping app"：ok=1 有焦点字段；sleeping=1 息屏；app=前台包名。
probe_window_dump() {
  { timeout 2 dumpsys window $1 2>/dev/null || :; } | awk '
    BEGIN { sleeping = 0; seen = 0 }
    function package_of(line) {
      if (!match(line, / u[0-9]+ [a-zA-Z0-9._]+\//)) return ""
      line = substr(line, RSTART, RLENGTH)
      sub(/^ u[0-9]+ /, "", line)
      sub(/\/$/, "", line)
      return line
    }
    /mCurrentFocus=/ {
      seen = 1
      if (!have_focus) {
        p = package_of($0)
        if (p != "") { focus = p; have_focus = 1 }
      }
    }
    /mFocusedApp=/ {
      seen = 1
      if (!have_app) {
        p = package_of($0)
        if (p != "") { app = p; have_app = 1 }
      }
    }
    /mTopFullscreenOpaqueWindowState=/ {
      if (!have_top) {
        p = package_of($0)
        if (p != "") { top = p; have_top = 1 }
      }
    }
    /mSleeping=/ && !have_sleep { have_sleep = 1; if ($0 ~ /mSleeping=true/) sleeping = 1 }
    END {
      result = have_focus ? focus : (have_app ? app : top)
      if (result ~ /^(com\.omarea\.vtools|bin\.mt\.plus|bin\.mt\.plus\.canary)$/ && top != "") result = top
      print (seen ? 1 : 0) " " sleeping " " result
    }'
}

refresh_foreground() {
  local out ok slp app _bl="" _f _ts _pkg _sl _now
  # fgd 守护写好的 app_fg 优先（纯 root，无无障碍）
  _f="$RUN_DIR/app_fg"
  if [ -s "$_f" ]; then
    read -r _ts _pkg _sl < "$_f" 2>/dev/null
    case "$_ts" in ''|*[!0-9]*) _ts=0 ;; esac
    _now=$(date +%s)
    if [ -n "$_pkg" ] && [ $((_now - _ts)) -le 4 ]; then
      FG_APPS="$_pkg"
      FG_SLEEP=${_sl:-0}
      FG_PROBE_TS=$NOW_SEC
      return 0
    fi
  fi
  # 息屏零 fork 快判：已校准息屏背光为 0 时，背光仍为 0 就直接跳过 dumpsys
  if [ "$FG_SLEEP" = "1" ] && [ "$BACKLIGHT_SLEEP_OK" = "1" ] && [ -n "$BACKLIGHT_NODE" ]; then
    read -r _bl < "$BACKLIGHT_NODE" 2>/dev/null
    if [ "$_bl" = "0" ] && [ "$BACKLIGHT_SKIPS" -lt "$BACKLIGHT_SKIP_MAX" ]; then
      # 兜底：部分 OLED 亮屏最低亮度/DC 调光时背光也读 0，连续命中满 N 轮强制真探测一次
      BACKLIGHT_SKIPS=$((BACKLIGHT_SKIPS + 1))
      FG_APPS=""
      FG_PROBE_TS=$NOW_SEC
      return 0
    fi
  fi
  BACKLIGHT_SKIPS=0
  out=$(probe_window_dump d)
  set -- $out
  ok=${1:-0}; slp=${2:-0}; app=${3:-}
  if [ "$ok" = "0" ]; then
    out=$(probe_window_dump "")
    set -- $out
    ok=${1:-0}; slp=${2:-0}; app=${3:-}
  fi
  FG_APPS="$app"
  FG_SLEEP=$slp
  FG_PROBE_TS=$NOW_SEC
  # 脚本引擎也写同一份 run/app_fg，App 只读这一份，切到 sh 引擎时仍能统一检测
  if [ -n "$app" ]; then
    printf '%s %s %s\n' "$NOW_SEC" "$app" "$slp" > "$RUN_DIR/app_fg.tmp" 2>/dev/null \
      && mv -f "$RUN_DIR/app_fg.tmp" "$RUN_DIR/app_fg" 2>/dev/null
  fi
  if [ "$slp" = "1" ] && [ -n "$BACKLIGHT_NODE" ]; then
    _bl=""
    read -r _bl < "$BACKLIGHT_NODE" 2>/dev/null
    [ "$_bl" = "0" ] && BACKLIGHT_SLEEP_OK=1 || BACKLIGHT_SLEEP_OK=0
  fi
}

# 屏幕上还有游戏的可见窗口吗（小窗/分屏/画中画把焦点抢走时，游戏窗口仍 isVisible）
# 只在「焦点不是游戏」时调用；dumpsys window windows 较慢，调用方按 VIS_GAME_TS 限流。
vis_game_pkg() {
  [ "${GAME_KEEP_VISIBLE:-1}" = "1" ] || return 1
  [ -n "$GAME_PKGS" ] || return 1
  local line pkg hit=""
  # 同 bg_game_pkg：不能靠 `... | while ... | head` 的退出码判命中
  while IFS= read -r line; do
    case "$line" in
      *"Window #"*) pkg="" ;;
      *"package="*)
        pkg=${line#*package=}
        pkg=${pkg%% *}
        ;;
      *"isVisible=true"*)
        [ -n "$pkg" ] || continue
        case " $GAME_PKGS " in
          *" $pkg "*) hit=$pkg; break ;;
        esac
        pkg=""
        ;;
    esac
  done <<EOF
$(timeout 4 dumpsys window windows 2>/dev/null)
EOF
  [ -n "$hit" ] || return 1
  printf '%s\n' "$hit"
}

# 游戏进程还活着（且未被 cached）吗——用来在小窗/后台时维持游戏态。
# 只看当前已在游戏态时的「续命」，不主动把非游戏态拽进游戏（避免常驻游戏中心误判）。
# 一次 ps 拿全部进程名（~60ms），再只对**疑似匹配**的进程读 oom。
# 之前逐 /proc/<pid>/cmdline 开文件要 1.7s，每轮都跑会明显拖累主循环。
bg_game_pkg() {
  [ "${GAME_KEEP_BG:-1}" = "1" ] || return 1
  [ -n "$GAME_PKGS" ] || return 1
  local pid name adj hit="" issub=0
  # 注意：不能写成 `... | while ... done | head -1` 后直接用 if 判退出码 ——
  # 命令替换的退出码来自管道最后一个命令（head 恒为 0），空结果也会被当成命中。
  # 这里先写进变量，最后显式判空。
  while read -r pid name; do
    case "$pid" in ''|*[!0-9]*) continue ;; esac
    issub=0
    case "$name" in *:*) issub=1; name=${name%%:*} ;; esac   # com.pkg:sub 取主进程名
    case "$name" in */*) name=${name##*/} ;; esac        # 去掉路径前缀
    [ -n "$name" ] || continue
    case " $GAME_PKGS " in
      *" $name "*) ;;
      *) continue ;;
    esac
    # 忽略常驻包（厂商游戏中心等常驻内存，不排除会永远卡在游戏态）
    case " ${GAME_BG_IGNORE:-} " in
      *" $name "*) continue ;;
    esac
    adj=$(cat "/proc/$pid/oom_score_adj" 2>/dev/null)
    case "$adj" in ''|*[!0-9-]*) continue ;; esac
    [ "$adj" -ge "${GAME_BG_OOM_MAX:-200}" ] && continue   # 超过阈值 = 已退出
    # 子进程单独宽松判定会让游戏态永远退不出去：游戏退到后台后主进程被回收、
    # :unity / :remote 这类子进程却常残留且 adj 偏低。子进程只认可感知及以上。
    [ "$issub" = "1" ] && [ "$adj" -gt 100 ] && continue
    hit="$name"
    break
  done <<EOF
$(ps -A -o PID,NAME 2>/dev/null)
EOF
  [ -n "$hit" ] || return 1
  printf '%s\n' "$hit"
}

is_game() {
  local app previous="$GAME_PKG"
  GAME_PKG=""
  load_game_pkgs
  # 2 秒内的探测结果直接复用：进入游戏时 apply_game 会紧接再判定一次，避免重复 dump
  [ $((NOW_SEC - FG_PROBE_TS)) -ge 2 ] && refresh_foreground
  app="$FG_APPS"
  case " $GAME_PKGS " in
    *" $app "*)
      [ -n "$app" ] || return 1
      GAME_PKG=$app
      GAME_MISSING_SINCE=""
      return 0
      ;;
  esac
  # 兜底一：游戏进程还活着（小窗/分屏/切后台）。便宜，每轮都查。
  local bg
  if bg=$(bg_game_pkg); then
    GAME_PKG=$bg
    GAME_MISSING_SINCE=""
    return 0
  fi
  # 兜底二：还在游戏态时，用可见窗口再确认一次（ROM 的 oom 策略差异兜底）。
  # dumpsys window windows 较慢，限流 1 秒，且只在已经处于游戏态时跑。
  if [ "$STATE" = "game" ]; then
    if [ $((NOW_SEC - VIS_GAME_TS)) -ge 1 ]; then
      VIS_GAME_TS=$NOW_SEC
      VIS_GAME_HIT=$(vis_game_pkg)
    fi
    if [ -n "$VIS_GAME_HIT" ]; then
      case " $GAME_PKGS " in
        *" $VIS_GAME_HIT "*)
          GAME_PKG=$VIS_GAME_HIT
          GAME_MISSING_SINCE=""
          return 0
          ;;
      esac
    fi
  fi
  # Record the observation here, including the delayed governor recheck.
  NOW_SEC=$SECONDS
  if [ "$STATE" = "game" ]; then
    [ -n "$GAME_MISSING_SINCE" ] || GAME_MISSING_SINCE=$NOW_SEC
    [ -z "$previous" ] || log "  游戏离开前台: $previous，开始退出宽限"
    GAME_REENTER=1
  fi
  return 1
}

cleanup() {
  [ "$LOCK_OWNED" = "1" ] || return 0
  log "停止，恢复模块启动前状态"
  # 还原期间禁止产生新快照；CPU 权限还原必须排在所有写节点动作之后
  RESTORING=1
  fas_stop
  aux_stop
  ds_stop
  restore_governor
  restore_cpu_caps
  restore_game_perms
  restore_gpu_nodes
  restore_cpu_perms
  rm -f "$STATE_FILE" "$STATUS_FILE" "$ORIG_GOVS_FILE" "$ORIG_CPU_MAXS_FILE" "$OUR_CPU_MAXS_FILE"
  release_lock
}

main() {
  # 配置必须在日志重定向前解析：LOG_FILE 只能来自白名单校验后的值
  init_conf
  acquire_lock || return 1
  case "$LOG_FILE" in
    "$MODDIR"/*) case "$LOG_FILE" in *..*) LOG_FILE="$MODDIR/powerd.log" ;; esac ;;
    *) LOG_FILE="$MODDIR/powerd.log" ;;
  esac
  mkdir -p "${LOG_FILE%/*}" 2>/dev/null
  : # 不再清空日志：每次启动清空会让「重启后查上次崩溃原因」变成不可能
  # （需要清就手动 > $LOG_FILE）
  exec 2>>"$LOG_FILE"
  log "===== powerd v1.2.3 start pid=$$ $(ts_now) ====="
  # TERM/INT 必须显式 exit，否则 cleanup 后继续主循环（旧版 stop/kill 形同虚设）
  trap 'cleanup' EXIT
  trap 'exit 0' INT TERM
  validate_config
  # 启动依赖检查：缺工具时给出明确 WARN，而不是静默行为异常
  for _tool in awk timeout dumpsys stat; do
    command -v "$_tool" >/dev/null 2>&1 || log "WARN: 缺少工具 $_tool，部分功能可能受限"
  done

  i=0
  while [ "$(getprop sys.boot_completed 2>/dev/null)" != "1" ]; do
    sleep 5; i=$((i+5)); [ "$i" -ge 120 ] && break
  done
  sleep 3

  # 与 powerd.conf 一致：优先 ro.soc.model（如 sm8850/mt6991），回退 ro.board.platform
  init_conf
  # 第二次 init_conf 会从文件重读 SCENE_ENABLED/AUX_ENABLED，
  # 把 validate_config 里按 LIMIT_MODE 强制的开关又覆盖回去，所以必须再规范化一次。
  validate_config

  detect_backlight
  detect_cpu_caps
  detect_gpu
  [ -z "$CPU_CAPS" ] && log "WARN: 未探测到 cpufreq policy"
  # Recover interrupted GPU writes / CPU permissions before the new baseline snapshot.
  restore_cpu_perms
  restore_gpu_nodes || log "WARN: 启动时 GPU 快照恢复失败，继续但保留恢复日志"

  # Foreground windows control mode; no process-event monitor is started.
  mkdir -p "$RUN_DIR" 2>/dev/null
  # 快照或旧 lock 还在 → 上次未走 cleanup：标记异常退出，供残留判定使用
  if [ -f "$ORIG_CPU_MAXS_FILE" ] || [ -f "$ORIG_GOVS_FILE" ] || [ -d "$LOCK_DIR" ]; then
    UNCLEAN_EXIT=1
  fi
  restore_cpu_maxs_from_file
  restore_governors_from_file
  # 上次异常退出可能留下厂商限频抑制，先还原
  if [ -f "$FAS_SUPPRESS_FILE" ]; then
    cat "$FAS_SUPPRESS_FILE" > /proc/game_opt/disable_cpufreq_limit 2>/dev/null
    rm -f "$FAS_SUPPRESS_FILE"
  fi
  apply_fengchi_tunables
  load_game_pkgs
  log "游戏判定: 前台窗口 白名单=$(printf '%s' "$GAME_PKGS" | wc -w) 个包 迟滞=${GAME_EXIT_GRACE_SEC}s 背光节点=${BACKLIGHT_NODE:-none}"

  snapshot_governors
  snapshot_limits
  log "GPU=$GPU  检测间隔=日常${INTERVAL}s/游戏$((INTERVAL*2))s/息屏最长$((INTERVAL*SCREEN_OFF_MULT))s"

  rm -f "$STATE_FILE"
  STATE=""
  apply_normal

  while :; do
    NOW_SEC=$SECONDS
    # LIMIT_MODE=off：不做任何限频判定，只维持状态发布与较低频率的巡检
    if [ "$LIMIT_MODE" = "off" ]; then
      apply_normal
      ds_tick "$NOW_SEC" "0"       # 限频关闭也照常深睡（省电与限频是两件事）
      publish_status
      sleep_aux "$(( INTERVAL + 2 ))"
      continue
    fi
    if is_game; then
      GAME_MISSING_SINCE=""
      GRACE_LOGGED=0
      GAME_LAST_SEEN=$NOW_SEC
      apply_game
      [ "$GAME_MODE_ACTIVE" = "system" ] && apply_fengchi_tunables
      # FAS 10 秒内没有拿到帧缓冲 → 本局回退系统接管，避免空转
      if [ "$GAME_MODE_ACTIVE" = "fas" ] && [ "$FAS_ACTIVE" = "1" ] && [ "$FAS_OK" = "0" ]; then
        if grep -q "New fas buffer" "$RUN_DIR/fas.log" 2>/dev/null; then
          FAS_OK=1
        elif [ $((NOW_SEC - FAS_TS)) -ge 10 ]; then
          log "  FAS 10 秒内未取得帧数据，回退系统接管"
          fas_stop
          FAS_FAILED=1
          loosen_game_perms
          apply_game_fallback_governor
        fi
      fi
      # 游戏态不巡检 GPU 下限：放权后交由系统（ged/fpsgo 等）接管
      ds_tick "$NOW_SEC" "1"      # 进游戏立刻撤销深睡
      publish_status
      # GAME_MISSING_SINCE 在本分支入口已清空，游戏态固定用 2 倍间隔巡检
      sleep_aux "$INTERVAL"
    else
      if [ "$STATE" = "game" ]; then
        # 精确迟滞:$SECONDS 单调秒,0 fork
        if ! game_exit_due; then
          if [ "$GRACE_LOGGED" = "0" ]; then
            log "  游戏离开前台，宽限 ${GAME_EXIT_GRACE_SEC}s 内保持解锁"
            GRACE_LOGGED=1
          fi
          publish_status
          sleep_aux "$INTERVAL"
          continue
        fi
        GAME_LAST_SEEN=0
        GRACE_LOGGED=0
        log "  游戏已离开前台（首次检测丢失后 $((NOW_SEC - GAME_MISSING_SINCE))s），复位"
        apply_normal
      else
        apply_normal
        update_scene
      fi
      # GPU 上限守卫：perfd/fpsgo 会持续把上限顶回最高档，必须每轮压一次
      # （只在 apply_normal 里写一次是守不住的）
      patrol_gpu_max
      # 深睡：常态下每轮判一次（熄屏满 DS_IDLE_SEC + 未充电 + 非游戏）
      ds_tick "$NOW_SEC" "0"
      publish_status
      # 息屏拉长巡检间隔；刚息屏 60s 内仍用正常间隔（便于立刻亮屏回游戏）
      if [ "$FG_SLEEP" = "1" ]; then
        SLEEP_TICKS=$((SLEEP_TICKS + 1))
        if [ "$SLEEP_TICKS" -le 12 ]; then
          sleep_aux "$INTERVAL"
        else
          sleep_aux $(( INTERVAL * SCREEN_OFF_MULT ))
        fi
      else
        SLEEP_TICKS=0
        if ui_active; then sleep_aux "$INTERVAL"; else sleep_aux $(( INTERVAL + 2 )); fi
      fi
    fi
  done
}

case "${1:-start}" in
  start)
    [ -f "$PAUSE_FILE" ] && { echo "paused (remove $PAUSE_FILE to resume)"; exit 0; }
    main
    ;;
  stop)
    : > "$PAUSE_FILE"
    pid=""
    [ -f "$LOCK_DIR/pid" ] && read -r pid _ < "$LOCK_DIR/pid" 2>/dev/null
    case "$pid" in ''|*[!0-9]*) echo "not running" ;; *)
      if [ -d "/proc/$pid" ]; then
        kill "$pid" 2>/dev/null
        # 等退出（cleanup 要逐个恢复节点，可能需要几秒）；否则紧接着的 start 会撞锁失败
        _w=0
        while [ -d "/proc/$pid" ] && [ "$_w" -lt 10 ]; do sleep 1; _w=$((_w+1)); done
        echo "stopped"
      else
        rm -rf "$LOCK_DIR" 2>/dev/null
        echo "not running"
      fi
    esac
    ;;
  restore)
    : > "$PAUSE_FILE"
    pid=""
    [ -f "$LOCK_DIR/pid" ] && read -r pid _ < "$LOCK_DIR/pid" 2>/dev/null
    case "$pid" in ''|*[!0-9]*) echo "not running" ;; *)
      if [ -d "/proc/$pid" ]; then
        kill -TERM "$pid" 2>/dev/null
        _w=0
        while [ -d "/proc/$pid" ] && [ "$_w" -lt 10 ]; do sleep 1; _w=$((_w+1)); done
        echo "restore requested"
      else
        rm -rf "$LOCK_DIR" 2>/dev/null
        echo "not running"
      fi
    esac
    ;;
  status)
    if [ -f "$STATUS_FILE" ]; then
      cat "$STATUS_FILE"
    else
      printf 'state=%s\n' "$(cat "$STATE_FILE" 2>/dev/null || echo unknown)"
      printf 'game_proc=none\n'
      printf 'game_pkg=\n'
      printf 'game_pid=\n'
      printf 'last_seen=\n'
      printf 'gpu_result=unknown\n'
    fi
    ;;
  probe)
    echo "=== cpufreq policies ==="
    for p in "$CPUFREQ"/policy*/cpuinfo_max_freq; do
      [ -f "$p" ] || continue
      d=${p%/cpuinfo_max_freq}
      printf "  %-10s hw_max=%-10s cur_max=%s\n" "${d##*/}" \
        "$(cat "$p" 2>/dev/null)" "$(cat "$d/scaling_max_freq" 2>/dev/null)"
    done
    echo "=== 将要应用的封顶(按频点表吸附后) ==="
    detect_cpu_caps >/dev/null 2>&1
    for item in $CPU_CAPS; do
      printf "  %-10s cap=%s\n" "${item%:*}" "${item##*:}"
    done
    echo "=== GPU ==="
    detect_gpu >/dev/null 2>&1
    echo "  platform=$GPU_PLATFORM"
    echo "  node=$GPU"
    echo "  max=$(cat "$GPU" 2>/dev/null)"
    [ -n "$GPU_MIN" ] && echo "  min=$(cat "$GPU_MIN" 2>/dev/null) (unit=$([ "$GPU_MIN_IS_MHZ" = "1" ] && echo MHz || echo Hz))"
    echo "  freqs(hz)=$GPU_FREQS"
    echo "  max_hz=$GPU_MAX_HZ min_hz=$GPU_MIN_HZ normal=$GPU_NORMAL"
    ;;
  gpu-probe)
    echo "=== MTK / Mali GPU 节点探测 ==="
    echo "=== boost / FPS controls are diagnostic only; units and semantics unverified ==="
    for p in \
      /sys/class/devfreq/13000000.mali/available_frequencies \
      /sys/class/devfreq/13000000.mali/max_freq \
      /sys/class/devfreq/13000000.mali/min_freq \
      /sys/class/devfreq/13000000.mali/cur_freq \
      /sys/class/devfreq/13000000.mali/governor \
      /sys/class/devfreq/mtk-mali/available_frequencies \
      /sys/class/devfreq/gpufreq/available_frequencies \
      /sys/class/misc/mali0/device/devfreq/available_frequencies \
      /sys/devices/platform/soc/13000000.mali/devfreq/available_frequencies \
      /sys/kernel/ged/hal/custom_boost_gpu_freq \
      /sys/kernel/ged/hal/custom_upbound_gpu_freq \
      /sys/kernel/ged/hal/gpu_freq \
      /sys/kernel/ged/hal/gpu_utilization \
      /proc/gpufreqv2/gpu_working_opp_table \
      /proc/gpufreqv2/fix_target_opp_index \
      /proc/gpufreqv2/stack_opp_table \
      /proc/gpufreqv2/fix_fps_cap \
      /proc/gpufreqv2/gpu_boost \
      /proc/gpufreq/gpufreq_boost \
      /proc/gpufreq/gpufreq_opp_freq \
      /proc/gpufreq/gpufreq_opp_dump \
      /sys/class/kgsl/kgsl-3d0/freq_table_mhz \
      /sys/class/kgsl/kgsl-3d0/max_clock_mhz \
      /sys/class/kgsl/kgsl-3d0/max_gpuclk; do
      if [ -e "$p" ]; then
        v=$(cat "$p" 2>/dev/null | tr -s '[:space:]' ' ' | head -c 300)
        printf "  %s  %s = %s\n" "$([ -w "$p" ] && echo RW || echo RO)" "$p" "${v:-<empty>}"
      else
        printf "  MISS  %s\n" "$p"
      fi
    done
    ;;
  *)  echo "用法: powerd.sh [start|stop|restore|status|probe|gpu-probe]" ;;
esac
#By Ktwo
