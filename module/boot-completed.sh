#!/system/bin/sh
MODDIR=${0%/*}
. "$MODDIR/common.sh"

# left by a boot that ended inside set_desc
rm -f "$PROP_FILE".tmp*
# left by a hot install that a restart cut off (metainstall.sh)
rm -rf "$NOMOUNT_DATA"/.hot_install_*
# left by a boot that ended while service.sh wrote the exclusions
rm -f "$NOMOUNT_DATA"/.exclusion_list.json.tmp*

if [ -f "$BOOT_SEMAPHORE" ]; then
    rm -f "$BOOT_SEMAPHORE"
    # a power cut from here on is no bootloop
    sync
    klog "boot completed safely."
fi

if [ -f "$DUMP_RULES_FLAG" ]; then
    dump_all_rules_logcat "on boot" || true
fi

exit 0
