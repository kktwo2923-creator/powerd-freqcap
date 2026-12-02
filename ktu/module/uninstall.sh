#!/system/bin/sh
# Ktune uninstall: stop the daemon. We never changed permissions or
# persisted any limits, so once it stops the platform takes over.
PIDS=$(pidof ktuned 2>/dev/null)
[ -n "$PIDS" ] && kill -TERM $PIDS 2>/dev/null
rm -rf "${0%/*}/runtime"
