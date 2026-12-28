## NoMount v2.4.0 is here! 🎉

This release is a big one across the whole stack: kernel, userspace, module scripts, and WebUI!

The wire protocol remains compatible (v24), including backward compatibility for older 4 KB payload callers, but this release includes important kernel fixes and loader/script changes, so updating the module and driver together is recommended.

### Small Changelog:
> There are a lot of changes in this version, so this is a summary of the most important ones.

- kernel/:
  - **Direct backing fast path for read-only files.** Read-only regular files can bypass the proxy backing file open when safe, with expanded native-file support (including read-only ext4/f2fs, tmpfs/ramfs/verity cases) and direct reads for encrypted backings once the key is available. `fsync` and splice-read are served through the shared mapping, `llseek` is delegated to the VFS/generic helpers, and common ioctls can be served without opening the backing file.
  - **Lookup/revalidate/readdir performance pass.** Reduced hot-path overhead in lookup, revalidate, getattr, open/read/write iterators, and directory iteration: cached backing inode/superblock checks, fewer UID/RCU checks when UID filtering is idle, smaller child-array hashing fast path, cheaper virtual child emission, and skipping the readdir proxy when no child needs filtering.
  - **VFS correctness and lifecycle fixes.** Unified `nm_dir_node`/`nm_leaf` into `nm_node`, proxied backing directory lookups, resolved virtual backing paths, rejected rename targets before rebind, rebound replaced backing rules, pinned native parents with full paths, validated backing children from pinned dentries, preserved symlink backings, and invalidated stale cached dentries when rules change.
  - **Stability fixes.** Drained pending node RCU callbacks before unload (fixing rmmod panics on deep trees), skipped dentry invalidation/topology probes under pure virtual parents, avoided aborting rule adds when a parent path cannot be resolved, and others misc fixes.
  - **Security/compat hardening.** Non-capable UIDs now get `-ENODEV` from key preparse, sysfs nodes are removed at load and restored on unload, salt hash is randomized at boot (`get_random_bytes()` fallback), and statx/backport compatibility was fixed for older kernels (including pre-4.11).

- userspace/:
  - **Multipage key payload batching.** `nm` and the kernel now support multipage rule payloads (up to 1 MB for list/startup and 64 KB batched add/del), cutting round trips for large rule sets while keeping compatibility with older 4 KB payload callers.
  - **Faster module scanning/loading.** Module load/unload got multiple fast paths: skip redundant partition symlink walks, reuse dir streams for opaque checks, fold overlay-marker detection into the walk, skip tree walks when rules map directly, retry dangling intra-module symlinks, and faster rule payload packing.
  - **New module/rule CLI conveniences.** Added `nm module load/unload --all` (with `--only`/`--targets`) and `nm rule list --mod=<id|path>` (including JSON output) to filter/list rules by module.

- module/:
  - **Bootloop protector false-positive fix.** Unclean boots (power off mid-boot) and charging-only boots no longer trigger safe mode on the first offense. Charging boots are ignored for marker accounting, and the protector now allows a few unclean boots before disabling injection (while still catching real bootloops).
  - **Android 17 (6.18) KMI selection.** Installer/LKM selection now distinguishes `android17-6.18` `kg5` vs `kg6` builds (using `ksud boot-info current-kmi` when available, with safe fallbacks/guards) to avoid loading the wrong LKM.
  - **Script improving/cleanup.** Deduped preflight checks, tracked disable reasons (`manual|bootloop|lkm`), improved boot/LKM lock handling and fallback logging, and removed the disable flag when flashing a new module version.

- webui/:
  - **M3E UI polish pass.** Refined navigation, switches, buttons, dialogs, FAB, menus/selects, chips, and the app selector sheet with smoother Material 3 Expressive motion (including drag-to-dismiss for the app sheet and cleaner state transitions).
  - **Pull-to-refresh indicator.** Added a real M3E shape-morph pull-to-refresh indicator with progress scrub/continue behavior and a minimum visible time so quick refreshes are still visible.
  - **Faster and more reliable behavior.** Avoided redundant tab loads, deferred app scanning until needed, preferred `ksu.pm()` for UID/app scanning with fallbacks, kept tab/list state consistent, and others misc improvements
  - **Driver-unavailable UX fix.** Driver-dependent UI (modules/exclusions/driver actions) is hidden before first paint when the driver is unavailable, preventing flicker and confusing controls.
  - **External modules in module list.** Modules that inject rules externally (for example, via `nm` in `service.sh`) now appear in the WebUI with an `External` chip and in-session hot unload/load support (no persistent snapshot).

- ci/docs:
  - Release workflow now handles flat artifact layouts for immutable release publishing.
  - README updated with refreshed screenshots, module CLI docs, and the Crowdin translation link.

and a lot of other misc fixes and cleanups :)

#### Thanks to everyone who tested, reported, and helped shape this release: @sohan-f, @ZQZCC, @nleloc and the testers in the Telegram group 🫂

**Full Changelog**: https://github.com/maxsteeel/nomount/compare/v2.3.1...v2.4.0

### Fork fixes (this fork's releases only)
- module/: with a NoMount LKM running and no `.ko` in the zip for this kernel, the installer keeps the running driver's `.ko`; before, the module had no driver at the next boot and disabled itself.
- module/: when the new driver is rejected at install, the new `nm` is kept if it talks to the running driver (the old `nm` only if it does not).
- module/: `service.sh` reads its files from the same data dir as the other boot scripts.
- kernel/: a listing that was in its virtual phase when the directory lost its last injected entry now ends there instead of handing NoMount's cursor to the filesystem (ext4 could list entries twice).
- kernel/: every real position of a directory stream is recorded from its first `getdents`, so a NoMount cursor chosen later does not match a position handed out earlier.
- kernel/setup.sh: re-running it with a branch name fast-forwards an existing clone to that branch (fails, keeping local commits, if they diverged).
- CI: a stalled download in the build fails instead of holding the release job.

Since the previous fork release:
- module/: the installer stops (the installed module stays as it is) when it cannot copy the running driver's `.ko` or move `nm`, `lkmloader` or the loaded `.ko` into place; before, it completed and the module had no driver or no `nm`.
- module/: when the boot falls back to the previous driver and `/data` is full, the fallback `.ko` is moved into the module instead of leaving the rejected one there; the installer saves the boot fallback through a temp file, so a failed save keeps the one that was there.
- module/: the previous `nm` is put back only together with `bin/nmlock`, so boot never runs without its locks.
- module/: when both boot scripts load the driver at once, the one whose load answers "File exists" keeps the driver the other loaded instead of unloading it or disabling the module.
- module/: a hot install that cannot move the update into place keeps it for the next boot instead of losing the module.
- webui/: a failed write of the exclusions or the theme no longer leaves a `.tmp` file.
- kernel/setup.sh: fails when `fs/Kconfig` cannot be rewritten (it used to report success); the usage says what a run without arguments checks out.
- CI: the build user's processes are ended after a failed build too, a draft release request that failed or lost its reply is logged, the job builds the dispatched commit when `main` has moved, and a locale file that cannot be minified fails the build.
- Also in this release: upstream's kernel changes on dev after v2.3.1 (#129, #130, #131, #133 and the rebind of a replaced backing file).

Notes:
- The `x86_64` `.ko` files are built against a generic `x86_64_defconfig` kernel tree without the KMI's `Module.symvers`: they carry no symbol versions, are best-effort and are not load-tested. The `arm64` `.ko` files are built against each KMI's own tree.
- Kernel fixes reach a kernel with NoMount built in (`CONFIG_NOMOUNT=y`) only when that kernel is rebuilt from the new `kernel/src`; this zip updates the loadable `.ko`, `nm`, the scripts and the WebUI, not a built-in driver.

### Fork fixes after v2.3.1-868
- Also in this release: upstream's dev changes after v2.3.1-868. Installing an update clears a safe mode set in the WebUI; without a boot_id or a boot time the bootloop guard uses a fixed value instead of the current time; the rules dump reports a missing driver instead of dumping nothing.
- webui/: removing an exclusion saves the list first and reports a failed save; a failed read of the exclusion list is reported and no longer wipes the saved list; the safe-mode, dump-rules and isolated-UID switches, the module switch and skip button and the multi-select add report a failed write (switches go back) instead of showing the new state; turning isolated-UID blocking off removes its boot marker even when the driver does not answer; turning a module off writes its disable marker before unloading it, and a module that fails to load when turned on keeps its marker.
- webui/: the failure toast of the clear buttons and the loading texts are translated (they showed `save_failed` and `loading`), and a text missing from a locale falls back to English; a chosen Algerian Arabic locale stays after a restart.
- kernel/: a redirected name under `/sys` or a cgroup directory answers `-EOPNOTSUPP` instead of creating an inode whose references kernfs never released; a virtual directory reads its backing directory under that directory's lock; a cached directory rule whose backing directory was deleted is looked up again; `chmod`/`chown`/`truncate` of a virtual file return `-EROFS` for a read-only backing and no longer hand the virtual file to the backing filesystem; the dentry ops NoMount gives real dentries are one copy per original table and filesystem, so a renamed dentry never uses freed ops and rule reloads do not keep per-directory copies; a lookup that runs out of memory reports `-ENOMEM`.
- CI: the build step also refuses hard links in its output directory.
- kernel/ (behaviour change): a redirected file whose backing lives on FUSE, tmpfs or overlayfs can no longer be mapped (`mmap` returns `-ENODEV`, so it cannot be executed or `dlopen`ed from there; `read`/`write` work as before) and no longer shares that filesystem's page cache: page-cache reads handed FUSE NoMount's file as its own and hit the missing `readpage` of tmpfs and overlayfs mappings.

### Fork fixes after v2.3.1-903
- Also in this release: upstream's dev changes after the previous fork release (a direct read path for read-only, ext4, f2fs, tmpfs/ramfs and unlocked encrypted backings, lseek/fsync/splice on it, one rule tree for files and directories, symlink-loop detection in the module scan), merged with the fork's kernel fixes.
- kernel/: the direct read path is not used for fs-verity files (their backing file is opened, so verity checks every page read), for tmpfs backings, when the opener has no read permission on the backing file (the backing file's own open then decides), or for an open without `O_LARGEFILE` of a file over the non-LFS size limit.
- kernel/: on a file read through the direct path, `fsync` runs the backing filesystem's fsync, ioctls reach the backing filesystem instead of failing with `ENOTTY`, and a read after `fcntl(F_SETFL, O_DIRECT)` reads directly from the backing filesystem instead of failing with `EINVAL`.
- kernel/: `lseek(fd, off, SEEK_CUR)` on a redirected file opened with a backing file counts from the file's position.
- kernel/: `open(O_DIRECT)` of a redirected file works where the backing filesystem allows it: from 6.1 for backings that allow it in their own open (ext4, f2fs, tmpfs on newer kernels), and on 5.10/5.15 for FUSE and overlayfs backings.
- module/: when the installer puts the previous driver back, it keeps the new `nm` if that talks to the restored driver.
- nm (behaviour change): an unknown `--` option of `nm rule add` / `nm rule del` is refused with a message; before, it was taken as a relative path and a rule for `<cwd>/--option` was added or deleted.
- kernel/, nm (behaviour change): a directory rule whose backing directory is on the same filesystem as the place it is added to is refused with `EXDEV` (a rename between the virtual directory and its own backing deadlocked); nm says so, and the other rules of the same request are still added. Module rules are not refused where the module directory and the target partition are different filesystems, as with modules under `/data/adb/modules` and targets on the system partitions.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.
- nm (behaviour change): `--uid 0`, `--uid-range 0` / `0-0` and an `--uid-excluded` range starting at 0 are refused with a message; before, uid 0 alone silently became the rule for all UIDs and an excluded `0` silently excluded nothing.

### Fork fixes after v2.3.1-934
- kernel/: `lsattr` and `FS_IOC_FSGETXATTR` of a redirected file report the backing file's flags on 5.15 and newer kernels instead of failing with `ENOTTY`; `lsattr -d` of a redirected directory reports the backing directory's flags on every kernel; `FIEMAP` of a redirected file or directory reports the backing's extents instead of failing with `EOPNOTSUPP`.
- kernel/: `fallocate` of a redirected file opened for writing reaches the backing file instead of failing with `EOPNOTSUPP`, after the append-only, immutable, swapfile and size checks on the backing file.
- kernel/ (behaviour change): an xattr change through a redirected file whose backing is on a read-only mount returns `EROFS` instead of changing the backing file.
- kernel/ (behaviour change): a write, splice write, `fallocate`, `chmod`/`chown`/`utimes`/`truncate` or xattr change through a redirected file holds the backing filesystem's freeze protection: it waits while that filesystem is frozen instead of writing to it behind a completed freeze. Shared writable mappings are not one of these paths; see the next line.
- kernel/ (behaviour change): a shared mapping of a redirected file is read-only: `mmap` with `MAP_SHARED` and `PROT_WRITE`, and `mprotect` of a shared mapping to writable, fail with `EACCES`. Writes through such a mapping skipped the backing filesystem's own page fault handling and were lost at writeback on ext4 (on f2fs, writes into holes). Private mappings and read-only shared mappings are unchanged. Only rules whose target is on a writable filesystem can have such a mapping.
- kernel/, nm (behaviour change): a file rule whose backing file is on the same filesystem as the place it is added to is refused with `EXDEV`, as directory rules already were; nm says so, and the other rules of the same request are still added. Module rules are not refused where the module directory and the target partition are different filesystems.
- Reverting: where these commits overlap, revert newer ones first. The shared-mapping change (20cd5b4), the read-only-mount xattr change (284a370), the 5.10 directory change (b9a4f2c) and the `EXDEV` file-rule change (6c8205f) each revert alone; the NOWAIT trylock on top of the freeze change (e79a552) after 20cd5b4; the directory change (27114b6) after b9a4f2c; the freeze change (da5eecc) after 20cd5b4, e79a552 and 284a370; `fallocate` (a0bd548) after those and 27114b6; `FIEMAP` of files (62d5864) after `fallocate`; `lsattr` of files (7d37bb8) after `FIEMAP`.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-951
- Also in this release: upstream's dev change after v2.3.1-951. A file read through the direct path (opened read-only, no backing file) answers `FS_IOC_GETVERSION` from the inode instead of opening the backing file, and on 5.13 and newer kernels `lsattr` of such a file whose backing filesystem has no flags of its own (squashfs, erofs, ramfs) reports flags made from the inode instead of failing with `ENOTTY`. Before 5.13, `lsattr` still reaches the backing filesystem, which reports all its flags.
- webui/: a manual UID above 4294967295 is refused instead of saved; one such entry made the boot re-apply every saved exclusion fail. A UID typed with leading zeros is saved as the number, and an exclusion saved with them can be removed.
- module/: `service.sh` applies the saved exclusions one by one when applying them together fails, so one UID `nm` refuses no longer leaves the others unapplied.
- webui/: adding, removing and clearing exclusions run one after another: two at once no longer save a list without one of the changes.
- webui/: the isolated-UID switch refuses a change while the previous one runs; a quick on and off could leave blocking on at the next boot with the switch off.
- webui/: pull-to-refresh of the app list ends when the search text changes during the refresh.
- webui/: after a language switch, a text missing from the new language shows the English one instead of the previous language's.
- README: rules whose target is on a writable mount are root-only configuration, and why.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-967
- Also in this release: upstream's dev changes after v2.3.1-967. A virtual child's file type comes from its rule's saved type instead of a read of the backing inode, and a directory with an opaque rule, listed through its own inode while NoMount adds entries to it, lists NoMount's entries without reading its real ones. Upstream's skip of NoMount's filter when no child needs it is not taken: it could list a real entry twice or end the listing before all real entries.
- kernel/: a directory on a filesystem that reads its entries a page at a time (FUSE) lists every real entry when a whole page of them is hidden by rules; before, the listing went on to the virtual children after that page and the real entries after it were never listed.
- kernel/: a directory with an opaque rule, listed through its own inode, lists a child file whose rule was added before the directory had any rule; before, that file was listed nowhere.
- webui/: an exclusion saved with a UID written with leading zeros shows its app's label and package instead of only the UID.
- webui/: a near-gray system theme colour is no longer taken as the Material You seed colour.
- README: the writable-mount note says a write in flight through a redirected file can hang the suspend.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-983
- Also in this release: upstream's dev changes after v2.3.1-983. Weak revalidation of a NoMount dentry returns 0 and the revalidate callbacks are one function per kernel range, an unreachable rebinding helper is removed, and a lookup of a name hidden by a whiteout rule no longer leaves a cached negative dentry.
- CI: a release builds exactly the dispatched commit; upstream changes reach a release only through a merge committed to main beforehand, not by a merge made at release time.
- CI: the kernel-module build images are pinned by digest.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-992
- Also in this release: upstream's dev changes after v2.3.1-992. The android17-6.18 module imports the VFS namespace that kernel requires of filesystems; virtual files and directories that have a backing are no longer hidden from LSMs (their labels come from the backing's xattrs); a virtual inode takes the backing's device number and its immutable, append-only, sync, dirsync and verity flags, and has a link count of 2 (directory) or 1; a rule whose backing is a symlink now shows the symlink itself instead of its target; adding a rule drops a cached dentry of that name; the backing inode is cached per virtual inode. The fork keeps its own open, mmap, setattr and xattr-set handling.
- CI: the release build stops when an arm64 nomount.ko uses a symbol its KMI kernel does not export, or an exported symbol whose namespace the module does not import; the kernel refuses to load such a module.
- module/: a boot on which the NoMount driver is missing or fails to load no longer turns on Safe mode: it sets the module description ("Kernel not patched or module failed to load") for that boot only, and the next boot on a kernel with the driver injects modules again. A previous boot that never completed (the bootloop guard) and the WebUI Safe Mode switch still turn Safe mode on; installing this update clears a Safe mode flag left by an earlier missing-driver boot.
- nm: when no NoMount driver answers, nm says so once on stderr (`nm: no NoMount driver answered: errno N`); rule, uid, clear and version commands that the driver refuses name its errno (`nm: the driver refused the request: errno N`). Before, these commands only exited 1. Standard output and exit codes are unchanged.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-1020
- Also in this release: upstream's dev changes after v2.3.1-1020 (the uid exclusion check is skipped while no uid is excluded, the direct-read filesystem classification is cached per virtual inode, lighter lookup, revalidation and file-operation paths; a symlink rule takes its link target from the backing symlink only). Three upstream hunks are not taken and keep today's behaviour: a directory listing keeps its reference on the directory's rule node (the node can be replaced while the listing waits on the backing filesystem); `stat` still asks the backing filesystem through the VFS (squashfs, ramfs and some tmpfs inodes have no `getattr` of their own, and would show values copied when the virtual inode was made); the backing child's mount is still taken with `path_get` (`mntget` is not in the GKI symbol list of every KMI).
- kernel/ (behaviour change): a `.replace` directory that the module scan reaches through a directory symlink becomes an opaque rule on the directory the symlink points to again. In v2.3.1-1020 such a rule was refused with `EINVAL`, so the directory lost its opacity and `nm module load` exited 1. A file rule whose backing is a symlink still shows the symlink itself.
- kernel/ (behaviour change): a redirected file follows a later `chattr` of its backing file: an immutable, append-only, sync, dirsync or verity flag set or cleared on the backing file applies to the virtual file from its next lookup. Before, the virtual file kept the flags it was created with until it was evicted, so after `chattr -i` writes through it still failed with `EPERM`. Files already open keep the flags they were opened with.
- CI: the release build stops when a KMI's `Module.symvers` is missing or empty, instead of passing every symbol of the module's import check.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-1034
- Also in this release: upstream's dev changes after v2.3.1-1034. The loaded module removes its `/sys/module/nomount` directory and adds it back when it is unloaded; a caller without `CAP_SYS_ADMIN` gets `ENODEV` from the driver instead of `EPERM` (so `nm` run without root says `nm: no NoMount driver answered: errno 19`); the hash of rule names takes a random salt at load.
- kernel/: the random salt is set before the driver takes requests (a rule added in between would never be found again) and comes from `get_random_bytes`: the `get_random_u64` upstream uses is not exported to modules by the android13-5.10 GKI kernel, where the module would not load.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-1041
- Also in this release: upstream's rewritten dev changes after v2.3.1-1041. Unloading the driver no longer crashes the device when its `/sys/module/nomount` directory cannot be added back: the failure is logged, and the directory is re-added only when it is missing. v2.3.1-1041 panicked there.
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-1047
- Also in this release: upstream's dev changes after v2.3.1-1047.
  - One request can now carry up to 1 MiB instead of one page: `nm` asks the driver once and falls back to one page when an older driver refuses. An older `nm` still works with the new driver.
  - `nm module load --all` / `nm module unload --all` load or unload every enabled module in one run. The boot script of this fork still loads the modules one by one: an older `nm` that the installer puts back would not know `--all`.
  - A `.replace` directory whose only children are empty directories now becomes an opaque rule; it was a whiteout before.
  - `nm module load` of a module that is already loaded exits 0 and prints `nm: module load: duplicate entry exists, continuing`.
  - A module with a dangling symlink is walked a second time after its first batch, so a symlink to another file of the same module is found in one load.
  - The `system/<partition>` alias of a partition directory is skipped, and the module walk and the module list are faster.
  - kernel/: revalidation and inode lookups reuse cached rule data, unloading waits for pending node callbacks, and the payload buffer is not checked by the bounds sanitizer.
  - WebUI: fewer reloads, the app list is scanned on demand, and the package list can come from `ksu.pm`.
- kernel/: the fork keeps its own directory-rule revalidation check (a removed backing directory still drops the virtual dentry) and its salt order; a built-in kernel build no longer has an unused variable.
- `nm: out of memory` goes to stderr like the other errors.
- `nm --help` and `nm -h` print the usage and exit 0; they exited 1 like an unknown command, which still does (as does `nm` without a command).
- Kernel changes in this list are checked in the source and compiled for every KMI; they are not load-tested.

### Fork fixes after v2.3.1-1085
- `nm module load` with an older one-page driver: a rule the driver refused on the second walk of a module (a module with a dangling symlink) was hidden behind the rules already added and the load reported `nm_load_status=0`; that walk now sends one rule per request, so the load exits 1 with `nm_load_status=1`, as with the current driver.
- A multipage request that no driver answers prints `nm: no NoMount driver answered: errno <n>` like a one-page request; it printed nothing and exited 1.
- `nm --help` lists `nm clear rules`, `nm clear uid`, `--targets` of `nm module list`, several uids for `nm uid add/del` and the state print of `nm uid block_isolated`.

### Fork fixes after v2.3.1-1098
- A boot whose injection has errors names each module that failed in the kernel log (`nomount: failed loading module <id>`) and says so in the module description: `[⚠️ Injection completed with errors (see dmesg)]`. The description kept the previous boot's text before. The other modules are still injected, and the next boot without errors puts the normal description back.
- `nm module list` without `--json` prints one line per module (`<id>: <name>, files: <count>` and its state); it printed JSON with or without `--json`. `nm module list --json`, which the WebUI runs, prints the same JSON as before.
- Also in this release: upstream's WebUI changes up to 3b1ba84. While no NoMount driver answers, the WebUI hides the tabs and controls that need one; each tab loads once while its data is valid and again after a failed load, and a list that recovers from an error keeps its layout. Upstream's module script changes of that range are not taken: the fork keeps its per-module boot loop, its locks and its boot status descriptions.

### Fork fixes after v2.3.1-1116
- Also in this release: upstream's v2.4.0 changes up to ad478af (the list at the top of this file), except what the next lines name.
- module/: not taken from upstream: the bootloop guard that lets unfinished boots pass before it acts. In this fork one boot that started NoMount and never completed still turns on Safe Mode, charging boots included. The disable reason file and the shared preflight function with its version line in the boot log are not taken either; the fork keeps its per-module boot loop and its boot status descriptions.
- kernel/: not taken from upstream: the copy of the SELinux label through `security_inode_getsecctx` and `security_inode_notifysecctx`. No GKI symbol list names these two functions. The label of a redirected file still comes from its backing file, through the xattr handlers.
- kernel/: not taken from upstream: its directory listing cursor and the listing shortcut for directories that need no filtering; the fork's listing stays.
- kernel/: direct reads leave out tmpfs and files with fs-verity, and `fsync` goes through the backing file, where upstream's list says otherwise.
- kernel/: not taken from upstream: `--uid-range all` as another word for the global rule. It stays a scoped rule that wins over the global one, as README.md says.
- kernel/: `stat` of a redirected file on squashfs or erofs gives the backing file's current size, times and blocks, and does not mark a birth time as valid, since a stock file there has none. On erofs it reports the immutable attribute, as a stock file there does.
- module/: on kernel 6.18 the installer picks the driver of the kernel's KMI generation, kg5 or kg6; the zip has one for each. On android17-6.18 it stops when neither ksud nor the kernel version names the generation, except when NoMount is built into the kernel (KernelSU's ksud answers kg6 for a kernel that names none); on a 6.18 kernel without an Android version in its name it then tries both. A driver of your own named as kernel/README.md says is tried after the shipped one.
- nm: `nm rule list --mod=<id|path>` lists the rules of one module, without its whiteouts (a whiteout names no module) and without files reached through a link that leads out of the module's folder.
- webui/: the new unload and load of a module that another loader injected touches only rules whose files lie in that module's folder, brings all of them back after an unload that failed half way, and does not load anything while Safe Mode is on. Its whiteouts stay as they are.
