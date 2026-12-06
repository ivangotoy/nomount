#!/system/bin/sh

MODDIR=${0%/*}
. "$MODDIR/common.sh"

EXCLUSION_JSON="$NOMOUNT_DATA/.exclusion_list.json"
ISOLATED_FLAG="$NOMOUNT_DATA/.block_isolated_uids"
DISABLE_FLAG="$NOMOUNT_DATA/disable"

[ -x "$LOADER" ] || exit 0
[ -f "$DISABLE_FLAG" ] && exit 0

if [ -f "$EXCLUSION_JSON" ]; then
    uids=$(grep -o '"uid":"[0-9]*"' "$EXCLUSION_JSON" | cut -d'"' -f4)
    if [ -n "$uids" ]; then
        set -f
        # nm refuses the whole call for one uid it cannot parse: then each on its own, so that one drops only itself
        if ! try "$LOADER" uid add $uids; then
            for uid in $uids; do [ "$uid" = "$uids" ] || "$LOADER" uid add "$uid" >/dev/null 2>&1; done
        fi
    fi
fi

if [ -f "$ISOLATED_FLAG" ]; then
    try "$LOADER" uid block_isolated on
fi
