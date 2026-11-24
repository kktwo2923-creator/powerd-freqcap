#!/system/bin/sh
# 前台模式启动 powerd，并用 libfgshim 让 getenv(POWERD_FOREGROUND_PACKAGE) 读取 fgd 写的前台包名。
M=${0%/*}
[ "$M" = "$0" ] && M=.
[ -f "$M/libfgshim.so" ] && export LD_PRELOAD="$M/libfgshim.so"
exec "$M/bin/powerd" --config "$M/powerd.conf" "$@"
