#!/system/bin/sh
# KTU: replace powerd while preserving the powerd_freqcap module contract.
MODDIR=${0%/*}
BIN="$MODDIR/bin/powerd"
[ -x "$BIN" ] && [ ! -e "$MODDIR/disable" ] || exit 0
mkdir -p "$MODDIR/run"
[ ! -f "$MODDIR/app/api.sh" ] || sh "$MODDIR/app/api.sh" saver boot >/dev/null 2>&1 || :
if command -v setsid >/dev/null 2>&1; then
  setsid "$BIN" --daemon --config "$MODDIR/powerd.conf" </dev/null >/dev/null 2>&1 &
else
  "$BIN" --daemon --config "$MODDIR/powerd.conf" </dev/null >/dev/null 2>&1 &
fi
