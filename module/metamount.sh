#!/system/bin/sh
MODDIR=${0%/*}
. "$MODDIR/common.sh"

MODULES_DIR="${NOMOUNT_MODULES_DIR:-/data/adb/modules}"

[ -d "$NOMOUNT_DATA" ] || mkdir -p "$NOMOUNT_DATA"

if [ -f "$NOMOUNT_DATA/disable" ]; then
    exit 0
fi

if ! bootloop_check; then
    exit 1
fi

if ! ensure_lkm_loaded; then
    stop_boot "❌ Kernel not patched or module failed to load"
    exit 1
fi

if ! _lock_acquire "$NOMOUNT_DATA/.inject.flock" 120; then
    klogerr "failed to acquire injection lock"
    exit 1
fi
trap 'exit 1' INT TERM

klog "Injection started"
set -o pipefail
status=0
# the modules that this boot leaves out, for metainstall.sh: their flags can be newer than the boot
rm -f "$NOMOUNT_DATA/.skipped_modules"

for mod_path in "$MODULES_DIR"/*; do
    [ -d "$mod_path" ] || continue
    mod_name="${mod_path##*/}"
    [ "$mod_name" = "nomount" ] && continue

    if [ -f "$mod_path/disable" ] || [ -f "$mod_path/remove" ] || [ -f "$mod_path/skip_mount" ]; then
        klog "SKIPPED module $mod_name, it is disabled/removed/skipped"
        echo "$mod_name" >> "$NOMOUNT_DATA/.skipped_modules"
        continue
    fi

    klog "loading module $mod_name"
    if ! "$MODDIR/bin/nm" module load "$mod_path"; then
        klogerr "failed loading module $mod_name"
        status=1
    fi
done

if [ "$status" -eq 0 ]; then
    klog "Injection completed"
    set_desc "$BASE_DESC"
else
    klogerr "Injection completed with errors."
    # the boot goes on (the other modules are injected): only the description says so, until a boot without errors
    set_desc "[⚠️ Injection completed with errors (see dmesg)] \\\\n$BASE_DESC"
fi

exit "$status"
