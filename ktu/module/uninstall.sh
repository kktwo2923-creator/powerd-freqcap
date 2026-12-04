#!/system/bin/sh
# Ask the daemon to restore only values it still owns.
MODDIR=${0%/*}
exec "$MODDIR/bin/powerd" --stop --config "$MODDIR/powerd.conf"
