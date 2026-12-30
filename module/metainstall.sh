ui_print "- Using NoMount metainstall"
install_module
ui_print "- Installation complete"

# the rules, one in each line: <path>//<file> //<kind>, from the JSON: an app can have any name in a folder that a module links to,
# also one that reads like rules in the text. No path has "//" in it, and "//<folder>/" is found only for files below it. A rule with a line break in a name is left out.
# No pattern is used on a name: awk of BusyBox does not match one that is not valid UTF-8
nm_rules() {
	"$NM_INTERNAL" rule list --json 2>/dev/null | awk '
		function name(    rest, text, i, c) {
			rest = substr($0, index($0, ": \"") + 3)
			while (i = index(rest, "\\")) {
				c = substr(rest, i + 1, 1)
				text = text substr(rest, 1, i - 1)
				if (c == "u") c = sprintf("%c", substr(rest, i + 4, 1) * 16 + index("0123456789abcdef", substr(rest, i + 5, 1)) - 1)
				text = text c
				rest = substr(rest, i + (substr(rest, i + 1, 1) == "u" ? 6 : 2))
			}
			return text substr(rest, 1, index(rest, "\"") - 1)
		}
		$1 == "\"virtual\":" { path = name(); file = kind = "" }
		$1 == "\"real\":" { file = name() }
		$1 ~ /^"(whiteout|opaque|virtual_dir|uid)":$/ { kind = substr($1, 2, length($1) - 3) }
		($1 == "}" || $1 == "},") && !index(path file, "\n") { print path "//" file " //" kind }'
}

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

# true when the file or folder $1 of a module hides its path (nm module load: a 0/0 device, .remove, .replace alone)
nm_hides() {
	[ ! -L "$1" ] || return 1
	[ ! -c "$1" ] || return 0
	[ -d "$1" ] || return 1
	[ ! -e "$1/.remove" ] || return 0
	case $(ls -A "$1") in
		.replace) return 0 ;;
		"") [ "$(/system/bin/toybox getfattr -n trusted.overlay.opaque --only-values "$1" 2>/dev/null)" = y ] ;;
		*) return 1 ;;
	esac
}

# true when a rule for the path $1 with the file $2, or without $2 a rule that hides it, is one that the boot gives to this module
# or takes for it: from this module, or from one that is injected before it. With $3 only from one before it
nm_of_earlier() {
	earlier=1
	before=true
	boot=$(awk '$1 == "btime" { print $2 }' /proc/stat)
	for dir in /data/adb/modules/*; do
		[ -z "$3" ] || [ "$dir" != "$MODDIR_INTERNAL" ] || return "$earlier"
		# a rule with a file of a module that the boot did not inject was set by hand or by a script. One that was
		# switched off since is still injected. KernelSU makes the flag anew at the boot that installs an update of the module:
		# metamount.sh has written down whom it left out
		injects=true
		[ ! -f "$dir/skip_mount" ] || injects=false
		for file in disable remove; do
			[ ! -f "$dir/$file" ] || { [ "$(stat -c %Y "$dir/$file")" -ge "${boot:-0}" ] &&
				! grep -qxF -- "${dir##*/}" "$NMDATA_INTERNAL/.skipped_modules" 2>/dev/null; } || injects=false
		done
		[ "$dir" != "$MODDIR_INTERNAL" ] || injects=true
		for file in "$dir$1" "$dir/system$1"; do
			if [ -n "$2" ]; then
				[ "$2" = "$file" ] || continue
				[ "$before" = true ] && [ "$injects" = true ] || return 1
			else
				[ "$injects" = true ] && nm_hides "$file" || continue
				[ "$before" = true ] || return 1
			fi
			earlier=0
		done
		[ "$dir" != "$MODDIR_INTERNAL" ] || before=false
	done
	return "$earlier"
}

# puts back the rules of the list $1 that are gone. Loading and unloading this module also takes the rules for its paths that
# were set by hand, by a script or by a module that comes later at boot: they win there. With $2 it puts back those of a module
# that comes before, for the paths that have no rule now
nm_put_back() {
	{ nm_rules; echo; printf '%s\n' "$1"; } |
		awk 'old { if ($0 != "" && !($0 in now)) print; next } $0 == "" { old = 1; next } { now[$0] }' | (
		failed=0
		while IFS= read -r rule; do
			opaque=
			case $rule in
				*"//uid"|*"//virtual_dir") continue ;;
				*"//opaque") opaque=--opaque ;;
			esac
			path=${rule%%"//"*}; real=${rule#*"//"}; real=${real%" //"*}
			if [ -n "$2" ]; then
				nm_of_earlier "$path" "$real" before || continue
				! nm_rules | NM_PATH=$path awk 'index($0, ENVIRON["NM_PATH"] "//") == 1 { found = 1 } END { exit !found }' || continue
			else
				nm_of_earlier "$path" "$real" && continue
			fi
			if [ -z "$real" ]; then
				"$NM_INTERNAL" rule add --whiteout "$path"
			elif [ -e "$real" ] || [ -L "$real" ]; then
				"$NM_INTERNAL" rule add $opaque "$path" "$real"
			fi < /dev/null > /dev/null 2>&1 || failed=1
		done
		exit "$failed"
	)
}

# injects the module as at boot (metamount.sh): not in Safe Mode, not one that is disabled/removed/skipped
nm_hot_load() {
	[ ! -f "$NMDATA_INTERNAL/disable" ] && [ ! -f "$MODDIR_INTERNAL/disable" ] &&
		[ ! -f "$MODDIR_INTERNAL/remove" ] && [ ! -f "$MODDIR_INTERNAL/skip_mount" ] || return 0
	loaded=0
	had=$(nm_rules)
	"$NM_INTERNAL" module load "$MODDIR_INTERNAL" >/dev/null 2>&1 || loaded=1
	# from here on it is injected, also when the boot had left it out
	if [ -f "$NMDATA_INTERNAL/.skipped_modules" ]; then
		skipped=$(grep -vxF -- "$MODID" "$NMDATA_INTERNAL/.skipped_modules")
		printf '%s\n' "$skipped" > "$NMDATA_INTERNAL/.skipped_modules"
	fi
	nm_put_back "$had" || loaded=1
	return "$loaded"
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
	had=$(nm_rules)
	taken=
	if [ -n "$driver" ] && { [ ! -f "$MODDIR_INTERNAL/skip_mount" ] && [ ! -f "$NMDATA_INTERNAL/disable" ] ||
		printf '%s\n' "$had" | grep -qF -- "//$MODDIR_INTERNAL/"; }; then
		"$NM_INTERNAL" module unload "$MODDIR_INTERNAL" >/dev/null 2>&1 || injected=false
		taken=$(printf '%s\n' "$had" | grep -vF -- "//$MODDIR_INTERNAL/")
		nm_put_back "$taken" || injected=false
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
	# what the old version and an earlier module both hid, where the new version has nothing
	[ -z "$taken" ] || nm_put_back "$taken" before || injected=false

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

