#!/system/bin/sh
# Shared functions for NoMount's scripts

NOMOUNT_DATA="${NOMOUNT_DATA:-/data/adb/nomount}"
LOADER="$MODDIR/bin/nm"
# customize.sh keeps the zip's nm here when it puts an older nm back (nm before --try-lock)
LOCKER="$MODDIR/bin/nmlock"
[ -x "$LOCKER" ] || LOCKER="$LOADER"
BOOT_SEMAPHORE="$NOMOUNT_DATA/.booting"
DUMP_RULES_FLAG="$NOMOUNT_DATA/dump_rules"
PROP_FILE="$MODDIR/module.prop"
BASE_DESC="A kernel-level VFS path redirection metamodule for KernelSU and APatch."

klog()      { echo "<6>nomount: $*" > /dev/kmsg; }
klogwarn()  { echo "<4>nomount: $*" > /dev/kmsg; }
klogerr()   { echo "<3>nomount: $*" > /dev/kmsg; }

try() {
    local out
    out=$("$@" 2>&1) && return 0
    klogerr "$1 failed: $(echo "$out" | head -n 3 | tr '\n' ' ')"
    return 1
}

# puts $1 into the description. Not sed -i: BusyBox 1.36 does not notice a full disk there and leaves an empty file,
# so the new text is read back before the rename (cp -p keeps owner and mode, boot-completed.sh clears a leftover)
set_desc() {
    local new tmp="$PROP_FILE.tmp$$"
    new=$(sed "s|^description=.*|description=$1|" "$PROP_FILE") && cp -p "$PROP_FILE" "$tmp" &&
        printf '%s\n' "$new" > "$tmp" && [ "$(cat "$tmp")" = "$new" ] && mv -f "$tmp" "$PROP_FILE" || rm -f "$tmp"
}

# ends NoMount's start for this boot: the reason goes into the description, the boot semaphore is cleared.
# The next boot tries again (a kernel without the driver is a per-boot state).
stop_boot() {
    set_desc "[$1] \\\\n$BASE_DESC"
    rm -f "$BOOT_SEMAPHORE"
    # bootloop_check synced the semaphore: a power cut must not bring it back
    sync
}

# Safe mode: as stop_boot, and every later boot skips NoMount until the WebUI switch, a reinstall or removing
# $NOMOUNT_DATA/disable clears it
disable_module() {
    # no room for a new file (full /data): the semaphore becomes the flag
    touch "$NOMOUNT_DATA/disable" || mv -f "$BOOT_SEMAPHORE" "$NOMOUNT_DATA/disable"
    stop_boot "$1"
}

# the root manager's own module loader, for customize.sh and load_ko: ksud, else apd, each only when its help lists
# insmod; prints nothing when neither has it (lkmloader then)
root_insmod_cmd() {
    if command -v ksud >/dev/null 2>&1 && ksud -h 2>&1 | grep -qE '(^|[[:space:]])insmod([[:space:]]|$)'; then echo ksud
    elif command -v apd >/dev/null 2>&1 && apd -h 2>&1 | grep -qE '(^|[[:space:]])insmod([[:space:]]|$)'; then echo apd; fi
}

load_ko() {
    local root_cmd
    root_cmd=$(root_insmod_cmd)

    if [ -n "$root_cmd" ]; then
        if try "$root_cmd" insmod "$1" && "$LOADER" version >/dev/null 2>&1; then
            return 0
        fi
        # a driver that answers was loaded meanwhile (both boot scripts loading at once): keep it
        "$LOADER" version >/dev/null 2>&1 && return 0
        klogwarn "$root_cmd path failed, falling back to lkmloader"
        rmmod nomount 2>/dev/null
    fi

    if ! { try "$MODDIR/lkm/lkmloader" "$1" && "$LOADER" version >/dev/null 2>&1; }; then
        "$LOADER" version >/dev/null 2>&1 && return 0
        klogerr "lkmloader failed; LKM not loaded"
        return 1
    fi
    return 0
}

_lock_acquire() {
    local n=0 rc out
    command exec 9>>"$1" || return 1
    until out=$("$LOCKER" --try-lock <&9 2>/dev/null); do
        rc=$?
        # an nm without --try-lock answers with its usage: there is no lock to wait for
        case $out in *"NoMount CLI"*) klogwarn "nm has no --try-lock, $1 not locked"; return 0 ;; esac
        if [ "$rc" -ne 1 ] || [ "$((n += 1))" -ge "$2" ]; then
            _lock_release
            return 1
        fi
        sleep 1
    done
}

_lock_release() { exec 9>&-; }

bootloop_check() {
    if ! _lock_acquire "$NOMOUNT_DATA/.boot.flock" 15; then
        klogerr "failed to acquire boot lock"
        return 1
    fi

    if [ -f "$NOMOUNT_DATA/disable" ]; then
        _lock_release
        return 1
    fi

    local current prev
    current=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
    if [ -z "$current" ]; then
        current=$(grep '^btime ' /proc/stat 2>/dev/null | cut -d' ' -f2)
        current="fallback-${current:-unknown}"
    fi

    if [ -f "$BOOT_SEMAPHORE" ] && [ -s "$BOOT_SEMAPHORE" ]; then
        prev=$(cat "$BOOT_SEMAPHORE" 2>/dev/null || echo "MISSING")
        if [ "$prev" != "$current" ]; then
            klogerr "Bootloop detected (prev=$prev current=$current)"
            disable_module "🚨 Bootloop Prevented"
            _lock_release
            return 1
        fi
    else
        klog "NoMount module boot log started"
        # a full /data: NoMount still runs, without the guard
        { echo "$current" > "$BOOT_SEMAPHORE"; } 2>/dev/null
        [ -s "$BOOT_SEMAPHORE" ] ||
            klogerr "cannot write $BOOT_SEMAPHORE (is /data full?): a boot loop will not be noticed"
        # on the disk before the driver is loaded: a panic loses what is only in memory
        sync
    fi

    _lock_release
    return 0
}

ensure_lkm_loaded() {
    if ! _lock_acquire "$NOMOUNT_DATA/.lkm.flock" 60; then
        klogerr "failed to acquire LKM lock"
        return 1
    fi

    if "$LOADER" version >/dev/null 2>&1; then
        _lock_release
        return 0
    fi

    klog "Loading LKM..."
    if ! load_ko "$MODDIR/lkm/nomount.ko"; then
        # kept by customize.sh when the new driver could not be proven at install time
        if [ -f "$NOMOUNT_DATA/nomount-fallback.ko" ] && load_ko "$NOMOUNT_DATA/nomount-fallback.ko"; then
            klogwarn "LKM load failed; loaded the fallback driver and made it the module's driver"
            # no room for a copy (full /data): move it, so the module's ko is the running driver's
            cp "$NOMOUNT_DATA/nomount-fallback.ko" "$MODDIR/lkm/nomount.ko" ||
                mv -f "$NOMOUNT_DATA/nomount-fallback.ko" "$MODDIR/lkm/nomount.ko"
        else
            klogerr "LKM load failed."
            _lock_release
            return 1
        fi
    fi
    klog "LKM loaded and initialized correctly."
    _lock_release
    return 0
}

dump_all_rules_logcat() {
    log -t nomount -p i "rules dump started (triggered $*)"

    if ! "$LOADER" version >/dev/null 2>&1; then
        log -t nomount -p e "rules dump aborted: driver unavailable"
        return 1
    fi

    "$LOADER" rule list 2>/dev/null | {
        buf=""
        n=0
        while IFS= read -r line; do
            [ -n "$line" ] || continue
            if [ -n "$buf" ] && [ $(( ${#buf} + ${#line} + 3 )) -gt 900 ]; then
                log -t nomount -p i "$buf"
                buf="$line"
            else
                buf="${buf:+$buf ; }$line"
            fi
            n=$((n + 1))
        done
        [ -n "$buf" ] && log -t nomount -p i "$buf"
        log -t nomount -p i "rules dump end (total $n rules)"
    }
}
