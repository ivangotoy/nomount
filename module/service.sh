#!/system/bin/sh

MODDIR=${0%/*}
. "$MODDIR/common.sh"

EXCLUSION_JSON="$NOMOUNT_DATA/.exclusion_list.json"
ISOLATED_FLAG="$NOMOUNT_DATA/.block_isolated_uids"
DISABLE_FLAG="$NOMOUNT_DATA/disable"
PACKAGES_LIST="${PACKAGES_LIST:-/data/system/packages.list}"

[ -x "$LOADER" ] || exit 0
# in Safe Mode only for a driver that is there all the same (built in, or just loaded by customize.sh): a module can be
# injected once it is off, without a reboot
[ ! -f "$DISABLE_FLAG" ] || "$LOADER" version >/dev/null 2>&1 || exit 0

# $1, the saved list, with the uid Android has for each package now: an app that is installed again gets another one.
# packages.list has a line "name uid ..." per package, the uid without the user (100000 for each). The page writes an
# entry as {"uid":"..","label":"..","pkg":".."}; a quote in a label is escaped, so "},{"uid":" is only between two of them.
# BusyBox takes a bare { in a pattern for a repeat count.
current_uids() {
    printf '%s\n' "$1" | awk -v list="$PACKAGES_LIST" '
        BEGIN { while ((getline line < list) > 0) { split(line, f, " "); if (f[2] ~ /^[0-9]+$/) app[f[1]] = f[2] } }
        {
            head = "[{\"uid\":\""
            if (index($0, head) != 1) { print; next }
            n = split(substr($0, length(head) + 1), entry, /"[}],[{]"uid":"/)
            for (i = 1; i <= n; i++) {
                e = entry[i]
                if (match(e, /^[0-9]+"/)) {
                    uid = substr(e, 1, RLENGTH - 1); rest = substr(e, RLENGTH)
                    pkg = rest; sub(/"[}]\]$/, "", pkg)
                    if (sub(/.*","pkg":"/, "", pkg) && pkg in app && app[pkg] % 100000 != uid % 100000)
                        e = sprintf("%.0f", uid - uid % 100000 + app[pkg] % 100000) rest
                }
                printf "%s%s", (i > 1 ? "\"},{\"uid\":\"" : head), e
            }
            print ""
        }'
}

list_uids() { printf '%s\n' "$1" | grep -o '"uid":"[0-9]*"' | cut -d'"' -f4 | awk '!seen[$0]++'; }

if [ -f "$EXCLUSION_JSON" ]; then
    saved=$(cat "$EXCLUSION_JSON")
    list=$saved
    [ ! -r "$PACKAGES_LIST" ] || list=$(current_uids "$saved") && [ -n "$list" ] || list=$saved
    uids=$(list_uids "$list")
    if [ "$list" != "$saved" ]; then
        tmp="$EXCLUSION_JSON.tmp$$"
        # on the disk before the rename: a power cut would leave an empty list. boot-completed.sh clears a leftover
        printf '%s' "$list" > "$tmp" && [ "$(cat "$tmp")" = "$list" ] && sync && mv -f "$tmp" "$EXCLUSION_JSON" || rm -f "$tmp"
        # after a soft restart the driver still has the old one, which can be the uid of another app now
        for uid in $(list_uids "$saved"); do
            echo "$uids" | grep -qx "$uid" || "$LOADER" uid del "$uid" >/dev/null 2>&1
        done
    fi
    if [ -n "$uids" ]; then
        set -f
        # nm refuses the whole call for one uid it cannot parse: then each on its own, so that one drops only itself
        if ! try "$LOADER" uid add $uids; then
            for uid in $uids; do [ "$uid" = "$uids" ] || "$LOADER" uid add "$uid" >/dev/null 2>&1; done
        fi
    elif [ "$saved" != "[]" ]; then
        klogerr "$EXCLUSION_JSON is damaged: no app is excluded"
    fi
fi

if [ -f "$ISOLATED_FLAG" ]; then
    try "$LOADER" uid block_isolated on
fi
