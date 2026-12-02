#!/system/bin/sh
# Ask the daemon to restore only values it still owns.
MODDIR=${0%/*}
if [ -f "$MODDIR/powerd.lock/pid" ]; then
  PID=$(cut -d' ' -f1 "$MODDIR/powerd.lock/pid" 2>/dev/null)
  case "$PID" in ''|*[!0-9]*) ;; *) kill -TERM "$PID" 2>/dev/null ;; esac
fi
rm -rf "$MODDIR/runtime"
