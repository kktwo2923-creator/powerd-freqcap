#!/system/bin/sh
# Ktune service: start the daemon and keep it alive.
MODDIR=${0%/*}
BIN="$MODDIR/bin/ktuned"
LOG="$MODDIR/runtime/ktuned.log"

mkdir -p "$MODDIR/runtime"
[ -x "$BIN" ] || exit 0

# stop a previous instance if any
PIDS=$(pidof ktuned 2>/dev/null)
[ -n "$PIDS" ] && kill -TERM $PIDS 2>/dev/null && sleep 1

# setsid: detach from the calling session so the supervisor never waits
setsid "$BIN" --config "$MODDIR/etc/config.json" \
              --status "$MODDIR/runtime/status.json" \
              --orig   "$MODDIR/runtime/orig.env" \
              < /dev/null >> "$LOG" 2>&1 &
