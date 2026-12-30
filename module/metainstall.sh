ui_print "- Using NoMount metainstall"
install_module
ui_print "- Installation complete"

nm_rules() { "$NM_INTERNAL" rule list 2>/dev/null; }
# how many rules of the list $1 lead into the folder $2
nm_rules_into() { printf '%s\n' "$1" | grep -cF -- " -> $2/"; }

# a full second copy of the module in $1 for modules_update, made in $2 and moved in one step. Hard links need no space,
# only module.prop is a file of its own: the manager writes the live one
nm_stage_copy() {
	rm -rf "$2"
	busybox cp -al "$1" "$2" && rm "$2/module.prop" && busybox cp -p "$1/module.prop" "$2/module.prop" || return 1
	# cp makes the folders anew, without their label and opaque mark (through toybox: before Android 15 there is no getfattr command)
	( cd "$1" && find . -type d ) | while IFS= read -r dir; do
		for attr in security.selinux trusted.overlay.opaque; do
			value=$(/system/bin/toybox getfattr -n "$attr" --only-values "$1/$dir" 2>/dev/null)
			[ -z "$value" ] || /system/bin/toybox setfattr -n "$attr" -v "$value" "$2/$dir"
		done
	done
	sync
	busybox mv "$2" "$MODPATH_INTERNAL"
}

# injects the module as at boot (metamount.sh): not in Safe Mode, not one that is disabled/removed/skipped. A module that
# comes later at boot wins a path both have: it is loaded again when this one took a rule of it
nm_hot_load() {
	[ ! -f "$NMDATA_INTERNAL/disable" ] && [ ! -f "$MODDIR_INTERNAL/disable" ] &&
		[ ! -f "$MODDIR_INTERNAL/remove" ] && [ ! -f "$MODDIR_INTERNAL/skip_mount" ] || return 0
	loaded=true
	later=false
	had=$(nm_rules)
	"$NM_INTERNAL" module load "$MODDIR_INTERNAL" >/dev/null 2>&1 || loaded=false
	have=$(nm_rules)
	for dir in /data/adb/modules/*; do
		if [ "$later" = true ] && [ "$(nm_rules_into "$have" "$dir")" -lt "$(nm_rules_into "$had" "$dir")" ]; then
			"$NM_INTERNAL" module load "$dir" >/dev/null 2>&1 || loaded=false
		fi
		[ "$dir" != "$MODDIR_INTERNAL" ] || later=true
	done
	[ "$loaded" = true ]
}

metamodule_hot_install() {

	# ksu only for now, verify on apatch later
	if [ ! "$KSU" = true ]; then
		return
	fi

	if [ -z "$MODID" ]; then
		return
	fi

	MODDIR_INTERNAL="/data/adb/modules/$MODID"
	MODPATH_INTERNAL="/data/adb/modules_update/$MODID"
	NMDATA_INTERNAL="${NOMOUNT_DATA:-/data/adb/nomount}"
	# boot-completed.sh clears a leftover
	MODCOPY_INTERNAL="$NMDATA_INTERNAL/.hot_install_$MODID"
	NM_INTERNAL="/data/adb/modules/nomount/bin/nm"

	if [ ! -d "$MODDIR_INTERNAL" ] || [ ! -d "$MODPATH_INTERNAL" ]; then
		return
	fi

	# the old rules go while their files are there. A module that was not injected at boot has none: a rule that was set
	# by hand for one of its paths stays
	injected=true
	driver=
	[ "$MODID" = nomount ] || ! "$NM_INTERNAL" version >/dev/null 2>&1 || driver=true
	if [ -n "$driver" ] && { [ "$(nm_rules_into "$(nm_rules)" "$MODDIR_INTERNAL")" -gt 0 ] ||
		{ [ ! -f "$MODDIR_INTERNAL/skip_mount" ] && [ ! -f "$NMDATA_INTERNAL/disable" ]; }; }; then
		"$NM_INTERNAL" module unload "$MODDIR_INTERNAL" >/dev/null 2>&1 || injected=false
	fi

	# hot install. The next boot replaces the module by what is in modules_update: only a whole module may ever be there, and
	# it has to be on the disk before the old version goes
	mkdir -p "$NMDATA_INTERNAL"
	sync
	busybox rm -rf "$MODDIR_INTERNAL"
	if ! busybox mv "$MODPATH_INTERNAL" "$MODDIR_INTERNAL"; then
		# the update stays in modules_update and is installed at the next boot
		ui_print "! Hot install failed, reboot to finish the installation"
		return
	fi

	# run script requested, blocking, just fork it yourselves if you want it on background
	if [ ! -z "$MODULE_HOT_RUN_SCRIPT" ]; then
		[ -f "$MODDIR_INTERNAL/$MODULE_HOT_RUN_SCRIPT" ] && sh "$MODDIR_INTERNAL/$MODULE_HOT_RUN_SCRIPT"
	fi

	# we do this dance to satisfy kernelsu's ensure_file_exists; after the script, so that a restart keeps what it changed
	if ! nm_stage_copy "$MODDIR_INTERNAL" "$MODCOPY_INTERNAL"; then
		rm -rf "$MODCOPY_INTERNAL"
		busybox mv "$MODDIR_INTERNAL" "$MODPATH_INTERNAL"
		ui_print "! Hot install failed, reboot to finish the installation"
		return
	fi

	[ -z "$driver" ] || nm_hot_load || injected=false

	# out of modules_update in one step: a deletion that is cut off would leave half a module there
	( sleep 3 ; 
		sync
		busybox mv "$MODPATH_INTERNAL" "$MODCOPY_INTERNAL" && rm -rf "$MODDIR_INTERNAL/update" "$MODCOPY_INTERNAL"
	) & # fork in background

	ui_print "- Module hot install requested!"
	ui_print "- Refresh module page after installation!"
	if [ "$injected" = true ]; then
		ui_print "- No need to reboot!"
	else
		ui_print "! Not all files are injected, reboot to finish the installation"
	fi
}

if [ "$KSU_HAS_HOT_INSTALL" != true ] && [ "$MODULE_HOT_INSTALL_REQUEST" = true ]; then
	metamodule_hot_install
fi

