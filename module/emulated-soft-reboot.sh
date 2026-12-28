#!/system/bin/sh
# KernelSU's soft restart runs the boot scripts again on the same kernel: the driver still has the rules of the start before.
# In Safe Mode too, and only the rules: an excluded app must see no injected file until service.sh runs.
MODDIR=${0%/*}
. "$MODDIR/common.sh"

"$LOADER" version >/dev/null 2>&1 || exit 0
try "$LOADER" rule clear
exit 0
