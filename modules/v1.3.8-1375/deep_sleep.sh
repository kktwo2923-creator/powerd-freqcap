#!/system/bin/sh
# 深度睡眠守护 v2（功耗优化版，对齐 SOC智能限频 V2.3 的深睡实现）
#
# 只做一件事：熄屏且未充电满 60 秒后把系统压进 Doze（cmd deviceidle force-idle deep），
# 之后按 1/5/30/60 分钟复查，掉出 IDLE 立刻重新收口；亮屏或插电立即撤销并退出。
#
# ── 与 v1 的差别：只改功耗，接口不动 ─────────────────────────────────────
# v1 收口后每 15 秒醒一次，每次 fork 一串 cat/sed/date。实测本机（SM8850）
# 深睡中稳定吃掉一个核的 ~3%：一边把系统压进 Doze，一边自己按 15 秒把 CPU 拉醒。
# v2 按 Soc 模块的做法改三处：
#   1. 收口后不再定时轮询：阻塞等「背光节点被写」这个内核事件（inotifyd），
#      亮屏瞬间就醒；最长 DS_ACTIVE_TICK(300) 秒醒一次做维护 —— 夜里 12 次/小时，
#      不再是 240 次。inotifyd 不可用时退回 logcat screen_toggled，再不行退回定时。
#   2. 熄屏/充电判定不再 fork：cat → read 内建，只读本机真有的节点；
#      dumpsys power 只在节点不可信时用，且最多 60 秒问一次（system_server 往返最贵）。
#   3. 配置/游戏态每轮只解析一次，纯内建，不再反复 sed。
# 对外接口与 v1 完全一致：dsleep.conf / run/dsleep.pid / run/ds_state /
# dsleep.log / run/ds_snap.conf / 环境变量 DS_ARMED，powerd 与 api.sh 零改动。
#
# 等待一律走「后台子壳 + wait」：信号能立刻打断 wait 进 trap。直接把主壳
# 阻塞 5 分钟会让 powerd 的 ds_stop（等 10 秒后 kill -9）绕过 trap，留下
# forced Doze 和白名单没还原 —— 比多耗几毫安糟得多。

MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
case "$MODDIR" in */run) MODDIR=${MODDIR%/run} ;; esac

CONF="$MODDIR/dsleep.conf"
RUN="$MODDIR/run"
LOG="$MODDIR/dsleep.log"
SNAP="$RUN/ds_snap.conf"
PIDFILE="$RUN/dsleep.pid"
STATE="$RUN/ds_state"
STATUS="$RUN/status"
EVT="$RUN/ds_event.tmp"
FIFO="$RUN/ds_event.fifo"
COOLDOWN_FILE="$RUN/ds_cooldown"

SCREEN_OFF_DELAY=20      # 熄屏后多少秒开始守（被 powerd 拉起时自动跳过）
DOZE_AT=60               # 熄屏满多少秒收口
CHECK_MIN="1 5 30 60"    # 复查点（分钟），走完后每 60 分钟一次
ALARM_GUARD=1800         # 有 30 分钟内要响的闹钟就不收口
ALARM_RETRY=60           # 被闹钟挡下后多久再试
COOLDOWN=${DS_COOLDOWN:-120}   # 退出后冷却：这段时间内不再 force-idle
# 维护轮：已收口时的最长睡眠。亮屏是事件驱动（不等这个），所以这个值只决定
# 「充电/游戏/名单变更」的最迟发现时间；powerd 每轮自己判熄屏/充电并直接
# 停掉本进程，这里放大到 5 分钟是安全的（Soc 模块同值）。
ACTIVE_TICK=${DS_ACTIVE_TICK:-300}
WAIT_TICK=${DS_WAIT_TICK:-10}     # 熄屏未收口（60 秒窗口内）的检查间隔
IDLE_TICK=${DS_IDLE_TICK:-15}     # 亮屏等待期（powerd 会先杀本进程，仅兜底）
CHARGE_ASK=30            # 充电节点的最小复查间隔（秒）
MAX_LOG=262144

CR=$(printf '\r')
BL_NODE=""
for n in /sys/class/backlight/*/brightness /sys/class/leds/lcd-backlight/brightness; do
  [ -r "$n" ] && { BL_NODE="$n"; break; }
done
mkdir -p "$RUN" 2>/dev/null

# ── 小工具 ──────────────────────────────────────────────────────────────
log_ds() {
  printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >> "$LOG" 2>/dev/null
  LOG_N=$(( ${LOG_N:-0} + 1 ))
  [ "$LOG_N" -ge 20 ] && { LOG_N=0; log_trim; }
}
log_trim() {
  sz=$(wc -c < "$LOG" 2>/dev/null)
  case "$sz" in ''|*[!0-9]*) sz=0 ;; esac
  [ "$sz" -gt "$MAX_LOG" ] || return 0
  tail -c 131072 "$LOG" > "$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
}

# read 内建读一行：不 fork，比 cat 便宜两个数量级
rd() { RD=""; IFS= read -r RD < "$1" 2>/dev/null; }
# 去首尾空白（纯参数展开，不 fork）
trim() { v=${1%$CR}; v=${v%"${v##*[! ]}"}; v=${v#"${v%%[! ]*}"}; }

# ── 配置：每轮解析一次，纯内建 ──────────────────────────────────────────
conf_load() {
  DS_EN=1; DS_WHITE=""; DS_PUSH=""; DS_NICE=""
  [ -f "$CONF" ] || return 0
  while IFS= read -r line; do
    line=${line%%#*}
    case "$line" in *=*) ;; *) continue ;; esac
    trim "${line%%=*}"; k=$v
    trim "${line#*=}";  val=$v
    [ -n "$val" ] || continue
    case "$k" in
      enable) case "$val" in 0) DS_EN=0 ;; *) DS_EN=1 ;; esac ;;
      white)  DS_WHITE="${DS_WHITE:+$DS_WHITE,}$val" ;;
      push)   DS_PUSH="${DS_PUSH:+$DS_PUSH,}$val" ;;
      nice)   DS_NICE="${DS_NICE:+$DS_NICE,}$val" ;;
    esac
  done < "$CONF"
}
# 逗号串里是否包含某包（纯内建）
in_list() { case ",$1," in *",$2,"*) return 0 ;; esac; return 1; }

# ── 屏幕：节点优先；节点不可信才问系统，且最多 60 秒一次 ────────────────
# 返回 0 = 亮屏
screen_on() {
  # 背光为 0 一定是熄屏；背光 >0 可能是 AOD/息屏常亮，必须问系统。
  # 系统口径最多 15 秒问一次，避免每轮 fork dumpsys。
  if [ -n "$BL_NODE" ]; then
    rd "$BL_NODE"
    case "$RD" in
      ''|*[!0-9]*) ;;
      *) if [ "$RD" -eq 0 ]; then SCR_LAST_ON=1; return 1; fi ;;
    esac
  fi
  [ $(( NOW - SCR_ASKED )) -lt 15 ] && return "$SCR_LAST_ON"
  SCR_ASKED=$NOW
  if sys_awake; then SCR_LAST_ON=0; return 0; fi
  SCR_LAST_ON=1
  return 1
}
# 系统口径：0=Awake，非 0=Asleep/Dozing/读不到
sys_awake() {
  w=$(timeout 2 dumpsys power 2>/dev/null | sed -n 's/.*mWakefulness=\([A-Za-z]*\).*/\1/p' | head -1)
  case "$w" in Awake) return 0 ;; esac
  return 1
}

# ── 充电：只读本机真有的节点，type=Battery 跳过（纯内建）────────────────
charging() {
  [ $(( NOW - CHG_ASKED )) -lt "$CHARGE_ASK" ] && return "$CHG_LAST"
  CHG_ASKED=$NOW
  for d in /sys/class/power_supply/*; do
    [ -r "$d/online" ] || continue
    rd "$d/type"
    [ "$RD" = "Battery" ] && continue
    rd "$d/online"
    [ "$RD" = "1" ] && { CHG_LAST=0; return 0; }
  done
  rd /sys/class/power_supply/battery/status
  case "$RD" in Charging|Full|charging|full) CHG_LAST=0; return 0 ;; esac
  CHG_LAST=1
  return 1
}

# ── 游戏在前台（熄屏挂机）不收口：Doze 会把游戏挂住 ──────────────────────
game_active() {
  [ -s "$STATUS" ] || return 1
  g=""
  while IFS= read -r line; do
    case "$line" in game_pkg=*) g=${line#game_pkg=} ;; esac
  done < "$STATUS"
  [ -n "$g" ] && return 0
  return 1
}

# 30 分钟内有闹钟就不收口（Doze 会把闹钟广播压到维护窗口）
# 只认时钟类应用（alarmclock/deskclock）的 Alarm{} 行，取 origWhen（墙钟时间）；
# 旧实现匹配所有 when= 字段：when 可能是 elapsed realtime，与 NOW 的 epoch 不同基准，
# 且会命中非闹钟 alarm，导致「永远有闹钟」或「闹钟快响却不拦」。
alarm_soon() {
  timeout 8 dumpsys alarm 2>/dev/null | tr -d '\r' | awk -v now="$NOW" -v win="$ALARM_GUARD" '
    /Alarm\{/ {
      if ($0 !~ /alarmclock|deskclock|AlarmClock/) next
      if (!match($0, /origWhen[ =][0-9]+/)) next
      s = substr($0, RSTART, RLENGTH)
      sub(/^origWhen[ =]/, "", s)
      t = s + 0
      # 有的 ROM 打毫秒、有的打秒
      if (t > 100000000000) t = t / 1000
      if (t > now && t - now <= win) { found = 1; exit }
    }
    END { exit(found ? 0 : 1) }'
}

# ── Doze 白名单：一次 dumpsys 取全量快照，后面全是内建比对 ───────────────
white_snapshot() {
  WS=$(timeout 3 dumpsys deviceidle whitelist 2>/dev/null | tr -d '\r' | tr ',' '\n' \
       | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | grep -v '^$' | tr '\n' ',')
  WS=",$WS"
}
white_add() {   # $1=pkg
  case "${WS:-}," in *",$1,"*) return 0 ;; esac
  timeout 2 dumpsys deviceidle whitelist "+$1" >/dev/null 2>&1 || return 1
  WS="${WS}$1,"
  DS_ADDED="$DS_ADDED $1"
  return 0
}
white_del_added() {
  for p in $DS_ADDED; do
    in_list "$DS_WHITE" "$p" && continue
    timeout 2 dumpsys deviceidle whitelist "-$p" >/dev/null 2>&1
  done
  DS_ADDED=""
}

# ── Doze 原语 ───────────────────────────────────────────────────────────
doze_enter() {
  if timeout 3 cmd deviceidle force-idle deep >/dev/null 2>&1; then
    DS_SENT=1; return 0
  fi
  if timeout 3 dumpsys deviceidle force-idle deep >/dev/null 2>&1; then
    DS_SENT=1; return 0
  fi
  log_ds "收口失败：force-idle 不可用（system_server 忙或接口被裁）"
  return 1
}
doze_state() {
  DS_ST=$(timeout 3 dumpsys deviceidle get deep 2>/dev/null | head -1 | tr -d '\r\n ' | head -c 24)
}

# ── 账本 ────────────────────────────────────────────────────────────────
snap_write() {
  {
    for p in $DS_ADDED; do echo "added=$p"; done
    echo "dozed=${DS_SENT:-0}"
  } > "$SNAP" 2>/dev/null
}
snap_restore() {
  [ -f "$SNAP" ] || return 0
  c_dozed=0
  while IFS='=' read -r k v; do
    case "$k" in
      added) [ -n "$v" ] && timeout 2 dumpsys deviceidle whitelist "-$v" >/dev/null 2>&1 ;;
      dozed) c_dozed="$v" ;;
    esac
  done < "$SNAP" 2>/dev/null
  [ "$c_dozed" = "1" ] && timeout 2 dumpsys deviceidle unforce >/dev/null 2>&1
  rm -f "$SNAP"
}

# ── 收口 / 退出 ─────────────────────────────────────────────────────────
doze_on() {
  white_snapshot
  # push= 临时加白（white= 是永久豁免，只进系统，不记本账）
  for e in $(printf '%s' "$DS_PUSH" | tr ',' ' '); do
    p=${e%%:*}
    case "$p" in ''|*[!A-Za-z0-9._]*) continue ;; esac
    in_list "$DS_WHITE" "$p" && continue
    white_add "$p"
  done
  if ! doze_enter; then
    white_del_added
    NEXT_TRY=$(( NOW + ALARM_RETRY ))
    return 1
  fi
  # 下发成功 ≠ 收口成功：部分 ROM 立刻拉回 ACTIVE，读一次实际状态
  doze_state
  case "$DS_ST" in
    *IDLE*) ;;
    *)
      log_ds "收口未生效（${DS_ST:-unknown}），60 秒后重试"
      doze_off
      NEXT_TRY=$(( NOW + 60 ))
      return 1 ;;
  esac
  DS_ACTIVE=1
  snap_write
  log_ds "进入深度睡眠：force-idle deep 已生效（白名单 +$(echo $DS_ADDED | wc -w)）"
  printf 'dozing\n' > "$STATE" 2>/dev/null
  # 复查阶梯 1/5/30/60 分钟：入口先排 1 分钟这档，下一档从第 2 项起算
  CHECK_IDX=2
  NEXT_CHECK=$(( NOW + 60 ))
  return 0
}

doze_off() {
  rm -f "$STATE" 2>/dev/null
  white_del_added
  if [ "${DS_SENT:-0}" = "1" ]; then
    timeout 2 dumpsys deviceidle unforce >/dev/null 2>&1
    # 退出冷却：刚 unforce 后短时间内不再 force，避免亮一下又熄屏导致反复收口
    printf '%s\n' "$(( $(date +%s) + COOLDOWN ))" > "$COOLDOWN_FILE" 2>/dev/null
    log_ds "退出深度睡眠：已 unforce 并撤销临时白名单（冷却 ${COOLDOWN}s）"
  else
    log_ds "退出深度睡眠：未 force 过，只清理临时白名单"
  fi
  DS_SENT=0; DS_ACTIVE=0; DS_ADDED=""
  rm -f "$SNAP" 2>/dev/null
}

# ── 等待：阻塞到「背光节点被写」或超时；返回 0 = 期间有事件 ──────────────
# 生产者按能力选：inotifyd（首选，零数据流）＞ logcat screen_toggled ＞ 定时。
# 整个消费链放在后台子壳里，主壳 wait —— 信号能立刻打断。
event_wait() {
  wmax=$1
  [ "$wmax" -lt 1 ] && wmax=1
  if [ "$EV_MODE" = "sleep" ]; then
    sleep "$wmax" &
    wait $!
    return 1
  fi
  : > "$EVT" 2>/dev/null
  w0=$NOW
  stamp=""
  [ "$EV_MODE" = "logcat" ] && stamp=$(date '+%m-%d %H:%M:%S.000')
  (
    rm -f "$FIFO" 2>/dev/null
    mkfifo "$FIFO" 2>/dev/null || exit 0
    if [ "$EV_MODE" = "inotify" ]; then
      inotifyd - $WATCH_LIST > "$FIFO" 2>/dev/null &
    else
      logcat -b events -s screen_toggled -T "$stamp" > "$FIFO" 2>/dev/null &
    fi
    lp=$!
    # 用 timeout 卡住读端，而不是再起一个 ( sleep; kill ) 子壳：
    # 那个子壳阻塞在 sleep 上时收不到 TERM（shell 要等前台子进程结束才处理信号），
    # 会让整轮 wait 一直挂到超时 —— 亮屏就再也不是"立刻醒"了。
    timeout "$wmax" head -n 1 "$FIFO" > "$EVT" 2>/dev/null
    kill "$lp" 2>/dev/null
    wait "$lp" 2>/dev/null
    rm -f "$FIFO" 2>/dev/null
  ) &
  EVW=$!
  wait "$EVW" 2>/dev/null
  EVW=""
  [ -s "$EVT" ] && return 0
  # 立刻返回空 = 事件源不可用（inotifyd 缺/logcat 受限），逐级退化
  if [ $(( $(date +%s) - w0 )) -lt 2 ]; then
    if [ "$EV_MODE" = "inotify" ] && [ "$EV_LOG_OK" = "1" ]; then
      EV_MODE=logcat
      log_ds "inotifyd 不可用，改用 logcat 事件"
    else
      EV_MODE=sleep
      log_ds "事件源不可用，深睡维护改为 ${ACTIVE_TICK} 秒定时巡检"
    fi
  fi
  return 1
}

cleanup_exit() {
  [ -n "$EVW" ] && kill "$EVW" 2>/dev/null
  rm -f "$FIFO" 2>/dev/null
  # 子壳被杀后它拉起的监听会被 reparent，按命令行精确清掉（只清自己这条）
  [ -n "$BL_NODE" ] && pkill -f "inotifyd - $BL_NODE" 2>/dev/null
  pkill -f "logcat -b events -s screen_toggled" 2>/dev/null
  [ "$DS_ACTIVE" = "1" ] || [ -n "$DS_ADDED" ] && doze_off
  rm -f "$PIDFILE" "$EVT" 2>/dev/null
  log_ds "收到停止信号，已还原并退出"
  exit 0
}

# ── 事件源选择 ──────────────────────────────────────────────────────────
WATCH_LIST=""
EV_MODE="sleep"
if command -v inotifyd >/dev/null 2>&1; then
  [ -n "$BL_NODE" ] && WATCH_LIST="$BL_NODE:w"
  [ -f "$CONF" ] && WATCH_LIST="${WATCH_LIST:+$WATCH_LIST }$CONF:w"
  [ -n "$WATCH_LIST" ] && EV_MODE="inotify"
fi
EV_LOG_OK=0
command -v logcat >/dev/null 2>&1 && EV_LOG_OK=1
[ "$EV_MODE" = "sleep" ] && [ "$EV_LOG_OK" = "1" ] && EV_MODE="logcat"

# ── 主流程 ──────────────────────────────────────────────────────────────
NOW=$(date +%s)
SCR_NODE_OK=1; SCR_BAD=0; SCR_ASKED=0; SCR_HOLD=0; SCR_LAST_ON=1
CHG_ASKED=0; CHG_LAST=1
DS_ACTIVE=0; DS_SENT=0; DS_ADDED=""; DS_WHITE=""; DS_PUSH=""
EVW=""
CHECK_IDX=0; NEXT_CHECK=0; NEXT_TRY=0
armed=0; off_ts=0
LOG_N=0

log_trim
snap_restore                     # 上次没正常退出 → 先还原
# 退出冷却：powerd 可能每 60 秒重新拉起；冷却内直接退出，不再 force-idle
if [ -f "$COOLDOWN_FILE" ]; then
  _cd=$(cat "$COOLDOWN_FILE" 2>/dev/null)
  case "$_cd" in ''|*[!0-9]*) _cd=0 ;; esac
  _now=$(date +%s)
  if [ "$_cd" -gt "$_now" ]; then
    log_ds "退出冷却中（剩余 $(( _cd - _now ))s），跳过本次收口"
    rm -f "$PIDFILE" 2>/dev/null
    exit 0
  fi
  rm -f "$COOLDOWN_FILE" 2>/dev/null
fi
log_ds "深度睡眠守护启动 pid=$$（v2 事件驱动/${EV_MODE}，维护轮 ${ACTIVE_TICK}s）"
printf '%s\n' "$$" > "$PIDFILE" 2>/dev/null

# 由 powerd 在「熄屏满 60 秒」拉起：跳过自己的 20/60 秒计时，立刻收口
if [ "${DS_ARMED:-0}" = "1" ]; then
  armed=1
  off_ts=$(( NOW - DOZE_AT ))
  log_ds "由 powerd 按需拉起（已熄屏 60 秒），直接收口"
fi

trap 'cleanup_exit' TERM INT HUP

while :; do
  NOW=$(date +%s)

  if [ -f "$MODDIR/disable" ] || [ -f "$MODDIR/pause" ]; then
    [ "$DS_ACTIVE" = "1" ] && doze_off
    log_ds "模块已禁用/暂停，守护退出"
    rm -f "$PIDFILE" 2>/dev/null
    exit 0
  fi

  conf_load
  if [ "$DS_EN" != "1" ]; then
    if [ "$DS_ACTIVE" = "1" ] || [ -n "$DS_ADDED" ]; then doze_off; fi
    armed=0
    sleep 20 &
    wait $!
    continue
  fi

  if screen_on || charging || game_active; then
    if [ "$DS_ACTIVE" = "1" ] || [ -n "$DS_ADDED" ]; then doze_off; fi
    armed=0; off_ts=0
    # 亮屏/充电/游戏：powerd 会先 TERM 本进程，这里只是兜底
    event_wait "$IDLE_TICK"
    continue
  fi

  if [ "$armed" != "1" ]; then
    armed=1; off_ts=$NOW
    event_wait "$WAIT_TICK"
    continue
  fi

  if [ "$DS_ACTIVE" != "1" ]; then
    if [ "$NOW" -lt "$NEXT_TRY" ]; then
      event_wait "$WAIT_TICK"
      continue
    fi
    if [ $(( NOW - off_ts )) -lt "$DOZE_AT" ]; then
      event_wait "$WAIT_TICK"
      continue
    fi
    if alarm_soon; then
      log_ds "30 分钟内有闹钟，暂不收口（${ALARM_RETRY}s 后重试）"
      NEXT_TRY=$(( NOW + ALARM_RETRY ))
      event_wait "$WAIT_TICK"
      continue
    fi
    doze_on
    continue
  fi

  # ---- 已收口：只在复查点/维护轮醒 ----
  if [ "$NOW" -ge "$NEXT_CHECK" ]; then
    doze_state
    case "$DS_ST" in
      *IDLE*) log_ds "复查：仍在深度空闲（$DS_ST）" ;;
      *) log_ds "复查：已掉出深度空闲（${DS_ST:-unknown}），重新收口"
         doze_enter
         doze_state
         case "$DS_ST" in
           *IDLE*) snap_write ;;
           *) log_ds "重新收口未生效（${DS_ST:-unknown}），本轮放弃并退出深睡态"
              doze_off
              NEXT_TRY=$(( $(date +%s) + 120 ))
              event_wait "$WAIT_TICK"; continue ;;
         esac ;;
    esac
    idx=0; i=0
    for m in $CHECK_MIN; do
      i=$(( i + 1 ))
      if [ "$i" -ge "$CHECK_IDX" ]; then idx=$m; break; fi
    done
    [ "$idx" -eq 0 ] && idx=60
    CHECK_IDX=$(( CHECK_IDX + 1 ))
    NOW=$(date +%s)
    NEXT_CHECK=$(( NOW + idx * 60 ))
  fi

  # 睡到「下一次复查」和「维护轮」里更早的那个；中间只有事件能叫醒
  wait_s=$ACTIVE_TICK
  left=$(( NEXT_CHECK - $(date +%s) ))
  [ "$left" -gt 0 ] && [ "$left" -lt "$wait_s" ] && wait_s=$left
  [ "$wait_s" -lt 5 ] && wait_s=5
  event_wait "$wait_s"
done
