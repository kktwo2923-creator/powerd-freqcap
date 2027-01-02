#!/system/bin/sh
# Ask the daemon to restore only values it still owns.
MODDIR=${0%/*}
[ ! -f "$MODDIR/app/api.sh" ] || sh "$MODDIR/app/api.sh" saver cleanup >/dev/null 2>&1 || :
exec "$MODDIR/bin/powerd" --stop --config "$MODDIR/powerd.conf"
