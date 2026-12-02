#!/system/bin/sh
# KTU: replace powerd while preserving the powerd_freqcap module contract.
MODDIR=${0%/*}
BIN="$MODDIR/bin/powerd"
[ -x "$BIN" ] || exit 0

if [ -f "$MODDIR/powerd.lock/pid" ]; then
  PID=$(cut -d' ' -f1 "$MODDIR/powerd.lock/pid" 2>/dev/null)
  case "$PID" in ''|*[!0-9]*) ;; *) kill -TERM "$PID" 2>/dev/null ;; esac
  i=0
  while [ -f "$MODDIR/powerd.lock/pid" ] && [ "$i" -lt 20 ]; do
    sleep 0.1
    i=$((i + 1))
  done
fi
mkdir -p "$MODDIR/run"
if command -v setsid >/dev/null 2>&1; then
  setsid "$BIN" --daemon --config "$MODDIR/powerd.conf" </dev/null >/dev/null 2>&1 &
else
  "$BIN" --daemon --config "$MODDIR/powerd.conf" </dev/null >/dev/null 2>&1 &
fi
