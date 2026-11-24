#!/system/bin/sh
# 统一入口 / 引擎分发器
#
# ENGINE=bin  → bin/powerd      （C++ 二进制引擎，默认，功能全）
# ENGINE=sh   → shell/powerd.sh （脚本引擎，v1.2.5 血统，兼容省内存）
#
# 之所以保留「powerd.sh」这个文件名当分发器：service.sh / watchdog.sh /
# api.sh 的 cmd_restart / uninstall.sh 一共 6 处都是 `sh powerd.sh <start|stop|restart>`，
# 入口不变，上层零改动。
#
# 两套引擎共用同一套锁（powerd.lock/pid 存 "pid starttime"）与状态文件
# （state 单行 + run/status KEY=VALUE），所以存活判定、看门狗、WebUI/APP 都不需要
# 区分引擎，只有 run/status 里的 engine= 字段用于展示。

MODDIR=${0%/*}
[ "$MODDIR" = "$0" ] && MODDIR=.
CONF="$MODDIR/powerd.conf"

# 读 ENGINE（白名单解析，不 source 配置）
engine_read() {
  local line key v=""
  [ -f "$CONF" ] || { printf 'bin'; return; }
  while IFS= read -r line || [ -n "$line" ]; do
    line=$(printf '%s' "$line" | tr -d '\r')
    case "$line" in ''|'#'*) continue ;; esac
    case "$line" in *=*) ;; *) continue ;; esac
    key=${line%%=*}
    key=$(printf '%s' "$key" | tr -d ' \t')
    [ "$key" = "ENGINE" ] || continue
    v=${line#*=}
    v=$(printf '%s' "$v" | sed 's/#.*//' | tr -d ' \t\r')
    case "$v" in
      \"*\") v=${v#\"}; v=${v%\"} ;;
      \'*\') v=${v#\'}; v=${v%\'} ;;
    esac
    break
  done < "$CONF"
  case "$v" in sh|shell) printf 'sh' ;; *) printf 'bin' ;; esac
}

ENGINE=$(engine_read)

case "$ENGINE" in
  sh)
    # shell/powerd.sh 支持 start|stop|restore|status|probe|gpu-probe。
    # 它放在 <模块>/shell/ 下，但配置/锁/状态都在模块根目录，用 POWERD_MODDIR 传进去。
    case "${1:-start}" in
      # 原来只 stop 不 start（restart 之后守护就没了）。WebUI 的 cmd_restart
      # 走自己的「停旧起新」不受影响，但命令行 `powerd.sh restart` 会踩到。
      restart)
        /system/bin/sh "$MODDIR/shell/powerd.sh" stop
        sleep 1
        POWERD_MODDIR=$MODDIR exec /system/bin/sh "$MODDIR/shell/powerd.sh" start
        ;;
    esac
    POWERD_MODDIR=$MODDIR exec /system/bin/sh "$MODDIR/shell/powerd.sh" "$@"
    ;;
  *)
    # 二进制引擎的 stop/restart 用 --stop/--restart 语义；这里做参数归一，
    # 让上层的 `powerd.sh stop` / `powerd.sh restart` 两种写法都能用。
    case "${1:-start}" in
      stop)    set -- --stop ;;
      restart) set -- --restart ;;
      start|"") set -- --daemon ;;
      status)  set -- --status ;;
      probe)   set -- --probe ;;
    esac
    case " $* " in
      *" --config "*) exec "$MODDIR/bin/powerd" "$@" ;;
      *) exec "$MODDIR/bin/powerd" "$@" --config "$CONF" ;;
    esac
    ;;
esac
