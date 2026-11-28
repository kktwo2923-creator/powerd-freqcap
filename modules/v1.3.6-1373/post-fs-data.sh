#!/system/bin/sh
# Frequency control is fully owned by powerd started from service.sh.
# Do not write sysfs here: a failed main service would leave unrecoverable caps.
exit 0
