#!/system/bin/sh
# 深度睡眠守护（移植自 SOC智能限频 V2.2 Beta6 的 deep_sleep.sh，按本模块目录结构改写）
#
# 只做一件事：熄屏且未充电满 20 秒后开始守着，满 60 秒把系统压进 Doze
# （cmd deviceidle force-idle deep），之后按 1/5/30/60 分钟复查，掉出 IDLE 立刻重新收口；
# 亮屏或插电立即撤销（只在本次真的 force 过时才 unforce）并退出。
#
# 不做进程冻结、不碰 CPU 频率/调速器——那些属于 powerd 核心。
# 所有对被系统的改动都写账本（run/ds_snap.conf），崩溃/重启后先按账本还原。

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

SCREEN_OFF_DELAY=20      # 熄屏后多少秒开始守
DOZE_AT=60               # 熄屏满多少秒收口
CHECK_MIN="1 5 30 60"    # 复查点（分钟），走完后每 60 分钟一次
ACTIVE_TICK=15           # 已收口时的轮询间隔（秒）
IDLE_TICK=3              # 未收口时的轮询间隔（秒）
ALARM_GUARD=1800         # 有 30 分钟内要响的闹钟就不收口
ALARM_RETRY=60           # 被闹钟挡下后多久再试
MAX_LOG=262144

mkdir -p "$RUN" 2>/dev/null

log_ds() {
  [ -f "$LOG" ] || : > "$LOG" 2>/dev/null
  printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$*" >> "$LOG" 2>/dev/null
  sz=$(wc -c < "$LOG" 2>/dev/null)
  case "$sz" in ''|*[!0-9]*) sz=0 ;; esac
  if [ "$sz" -gt "$MAX_LOG" ]; then
    tail -c 131072 "$LOG" > "$LOG.tmp" 2>/dev/null && mv -f "$LOG.tmp" "$LOG"
  fi
}

# ── 配置 ────────────────────────────────────────────────────────────────
conf_val() {   # conf_val KEY
  [ -f "$CONF" ] || return 0
  sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$CONF" 2>/dev/null \
    | sed 's/[[:space:]]*#.*$//' | tr -d '\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | tail -1
}
enabled() { [ "$(conf_val enable)" = "1" ]; }
list_of() {  # list_of KEY → 逗号分隔（支持一行一条 或 逗号串 两种写法）
  [ -f "$CONF" ] || return 0
  sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$CONF" 2>/dev/null \
    | sed 's/[[:space:]]*#.*$//' | tr -d '\r' | tr ',' '\n' \
    | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | grep -v '^$' | sort -u | tr '\n' ',' | sed 's/,$//'
}

# ── 屏幕/充电 ───────────────────────────────────────────────────────────
screen_is_off() {
  # 快路径：背光节点为 0 直接判定熄屏
  bl=""
  for n in /sys/class/backlight/*/brightness; do
    [ -r "$n" ] || continue
    v=$(cat "$n" 2>/dev/null)
    case "$v" in ''|*[!0-9]*) continue ;; esac
    bl="$v"; break
  done
  if [ -n "$bl" ] && [ "$bl" -eq 0 ]; then
    dump_ts=0
    return 0
  fi
  # 慢路径：AOD/息屏常亮的 ROM 熄屏后背光不为 0，必须问系统。
  # 只允许每 20 秒问一次，避免 3 秒一轮的 dumpsys。
  now_s=$(date +%s)
  if [ "$(( now_s - ${dump_ts:-0} ))" -ge 20 ]; then
    dump_ts=$now_s
    w=$(timeout 6 dumpsys power 2>/dev/null | tr -d '\r' | sed -n 's/.*mWakefulness=\([A-Za-z]*\).*/\1/p' | head -1)
    case "$w" in
      Asleep|Dozing) dump_off=1; return 0 ;;
      *) dump_off=0 ;;
    esac
  elif [ "${dump_off:-0}" = "1" ]; then
    return 0
  fi
  return 1
}

is_charging() {
  for n in /sys/class/power_supply/*/online /sys/class/power_supply/*/status; do
    [ -r "$n" ] || continue
    case "$n" in
      */status) v=$(cat "$n" 2>/dev/null); case "$v" in Charging|Full) return 0 ;; esac ;;
      */online) v=$(cat "$n" 2>/dev/null); [ "$v" = "1" ] && return 0 ;;
    esac
  done
  return 1
}

# 前台是游戏（熄屏挂机）时不进深睡：Doze 会把游戏挂住
game_active() {
  [ -f "$STATUS" ] || return 1
  g=$(sed -n 's/^game_pkg=//p' "$STATUS" 2>/dev/null | tr -d '\r' | head -1)
  [ -n "$g" ]
}

# 30 分钟内有闹钟就不收口（Doze 会把闹钟广播压到维护窗口）
alarm_soon() {
  now=$(date +%s)
  timeout 8 dumpsys alarm 2>/dev/null | tr -d '\r' | awk -v now="$now" -v win="$ALARM_GUARD" '
    /when=/ {
      while (match($0, /when=[0-9]+/)) {
        t = substr($0, RSTART + 5, RLENGTH - 5) + 0
        s = $0
        sub(/.*when=[0-9]+/, "", s)
        if (t > now && t - now <= win) { found = 1; exit }
        $0 = substr($0, RSTART + RLENGTH)
      }
    }
    END { exit(found ? 0 : 1) }'
}

# ── Doze 原语 ───────────────────────────────────────────────────────────
white_has() {  # white_has PKG
  timeout 3 dumpsys deviceidle whitelist 2>/dev/null | tr -d '\r' | awk -v p="$1" '
    BEGIN { FS = "[,[:space:]]+" }
    NF == 0 { next }
    { if ($1 == p || $2 == p) { found = 1; exit } }
    END { exit(found ? 0 : 1) }'
}

doze_enter() {
  if timeout 3 cmd deviceidle force-idle deep >/dev/null 2>&1; then
    ds_sent=1; return 0
  fi
  if timeout 3 dumpsys deviceidle force-idle deep >/dev/null 2>&1; then
    ds_sent=1; return 0
  fi
  log_ds "收口失败：force-idle 不可用（system_server 忙或接口被裁）"
  return 1
}

doze_state() {
  timeout 3 dumpsys deviceidle get deep 2>/dev/null | head -1 | tr -d '\r\n ' | head -c 24
}

# 账本：本次临时加的白名单 + 是否发过 force-idle
snap_write() {
  {
    for p in $ds_added; do echo "added=$p"; done
    echo "dozed=${ds_sent:-0}"
  } > "$SNAP" 2>/dev/null
}
snap_restore() {
  [ -f "$SNAP" ] || return 0
  c_dozed=0
  while IFS='=' read -r k v; do
    case "$k" in added) [ -n "$v" ] && timeout 2 dumpsys deviceidle whitelist "-$v" >/dev/null 2>&1 ;; dozed) c_dozed="$v" ;; esac
  done < "$SNAP" 2>/dev/null
  [ "$c_dozed" = "1" ] && timeout 2 dumpsys deviceidle unforce >/dev/null 2>&1
  rm -f "$SNAP"
}

# 加临时白名单（push=），white= 是永久豁免，不动
white_add_push() {
  push=$(list_of push)
  [ -n "$push" ] || return 0
  for e in $(echo "$push" | tr ',' ' '); do
    p=${e%%:*}
    case "$p" in ''|*[!A-Za-z0-9._]*) continue ;; esac
    case ",$(list_of white)," in *",$p,"*) continue ;; esac
    case " $ds_added " in *" $p "*) continue ;; esac
    white_has "$p" && continue
    timeout 2 dumpsys deviceidle whitelist "+$p" >/dev/null 2>&1 && ds_added="$ds_added $p"
  done
  return 0
}

white_del_added() {
  for p in $ds_added; do
    case ",$(list_of white)," in *",$p,"*) continue ;; esac
    timeout 2 dumpsys deviceidle whitelist "-$p" >/dev/null 2>&1
  done
  ds_added=""
}

# ── 收口/退出 ───────────────────────────────────────────────────────────
doze_on() {
  white_add_push
  if ! doze_enter; then
    # 失败不记账，避免退出时凭空 unforce
    white_del_added
    next_try=$(( $(date +%s) + ALARM_RETRY ))
    return 1
  fi
  # 下发成功不等于收口成功：部分 ROM（quick doze / 厂商省电）会立刻把状态拉回 ACTIVE。
  # 读一次实际状态，没进 IDLE 就当这次没收住，过一会重试，不留"假深睡"状态。
  st=$(doze_state)
  case "$st" in
    *IDLE*) ;;
    *)
      log_ds "收口未生效（${st:-unknown}），60 秒后重试"
      doze_off
      next_try=$(( $(date +%s) + 60 ))
      return 1
      ;;
  esac
  ds_active=1
  snap_write
  log_ds "进入深度睡眠：force-idle deep 已生效（白名单 +$(echo $ds_added | wc -w)）"
  printf 'dozing\n' > "$STATE" 2>/dev/null
  next_check=$(date +%s)
  check_idx=1
  return 0
}

doze_off() {
  [ -f "$STATE" ] && rm -f "$STATE" 2>/dev/null
  white_del_added
  if [ "${ds_sent:-0}" = "1" ]; then
    timeout 2 dumpsys deviceidle unforce >/dev/null 2>&1
    log_ds "退出深度睡眠：已 unforce 并撤销临时白名单"
  else
    log_ds "退出深度睡眠：未 force 过，只清理临时白名单"
  fi
  ds_sent=0; ds_active=0
  rm -f "$SNAP" 2>/dev/null
}

# ── 主循环 ──────────────────────────────────────────────────────────────
snap_restore              # 上次没正常退出 → 先还原
log_ds "深度睡眠守护启动 pid=$$"
printf '%s\n' "$$" > "$PIDFILE" 2>/dev/null

ds_active=0; ds_sent=0; ds_added=""; armed=0; off_ts=0; next_try=0; next_check=0; check_idx=0

# 由 powerd 在"熄屏满 60 秒"时拉起：跳过自己的 20/60 秒计时，立刻收口
if [ "${DS_ARMED:-0}" = "1" ]; then
  armed=1
  off_ts=$(( $(date +%s) - DOZE_AT ))
  log_ds "由 powerd 按需拉起（已熄屏 60 秒），直接收口"
fi

# 亮屏/充电时 powerd 会 SIGTERM：退出前必须撤销白名单与 force-idle
trap 'doze_off; rm -f "$PIDFILE" 2>/dev/null; log_ds "收到停止信号，已还原并退出"; exit 0' TERM INT HUP

while :; do
  if [ -f "$MODDIR/disable" ] || [ -f "$MODDIR/pause" ]; then
    [ "$ds_active" = "1" ] && doze_off
    log_ds "模块已禁用/暂停，守护退出"
    rm -f "$PIDFILE" 2>/dev/null
    exit 0
  fi
  if ! enabled; then
    if [ "$ds_active" = "1" ] || [ -n "$ds_added" ]; then doze_off; fi
    armed=0
    sleep 20
    continue
  fi

  now=$(date +%s)

  if ! screen_is_off || is_charging || game_active; then
    if [ "$ds_active" = "1" ] || [ -n "$ds_added" ]; then doze_off; fi
    armed=0; off_ts=0
    sleep "$IDLE_TICK"
    continue
  fi

  if [ "$armed" != "1" ]; then
    armed=1; off_ts=$now
    sleep "$IDLE_TICK"
    continue
  fi

  if [ "$ds_active" != "1" ]; then
    [ "$now" -lt "$next_try" ] && { sleep "$IDLE_TICK"; continue; }
    if [ $(( now - off_ts )) -lt "$DOZE_AT" ]; then
      sleep "$IDLE_TICK"; continue
    fi
    if alarm_soon; then
      log_ds "30 分钟内有闹钟，暂不收口（${ALARM_RETRY}s 后重试）"
      next_try=$(( now + ALARM_RETRY ))
      sleep "$IDLE_TICK"; continue
    fi
    doze_on
    sleep "$ACTIVE_TICK"
    continue
  fi

  # 已收口：按 1/5/30/60 分钟复查，掉出 IDLE 立刻重收口
  if [ "$now" -ge "$next_check" ]; then
    st=$(doze_state)
    case "$st" in
      IDLE|*IDLE*)
        log_ds "复查：仍在深度空闲（$st）"
        ;;
      *)
        log_ds "复查：已掉出深度空闲（${st:-unknown}），重新收口"
        doze_enter
        st2=$(doze_state)
        case "$st2" in
          *IDLE*) snap_write ;;
          *)
            log_ds "重新收口未生效（${st2:-unknown}），本轮放弃并退出深睡态"
            doze_off
            next_try=$(( $(date +%s) + 120 ))
            sleep "$IDLE_TICK"; continue
            ;;
        esac
        ;;
    esac
    idx=0; i=0
    for m in $CHECK_MIN; do
      i=$((i + 1))
      if [ "$i" -ge "$check_idx" ]; then idx=$m; break; fi
    done
    [ "$idx" -eq 0 ] && idx=60
    check_idx=$((check_idx + 1))
    next_check=$(( now + idx * 60 ))
  fi
  sleep "$ACTIVE_TICK"
done
