## NoMount v2.3.1 is here! 🎉

This release is all about making the metamodule as fast and as self-contained as possible. The heavy lifting that used to happen in shell (`find`, one `sh` per batch, `xargs`, `rule-paths.sh`) now lives inside `nm`. Module load, unload and listing are a single native pass, whiteouts / opaque dirs / `.replace` / `.remove` are resolved by the binary, and the WebUI reads everything through that same listing. The module list is now up to 100x faster and boot injection no longer spawns a shell per file.

The kernel also got another hot-path and lifetime pass. The wire protocol is still v23, so there are no ABI changes: the new module works with the 2.3.0 driver and vice versa. Still, there are enough kernel fixes here that you should update both together.

### Small Changelog:
> There are too many changes in this version, so this is sort of a summary of most important changes of this release :)

- kernel/:
  - Rule path hashes are computed once and reused, and the synthetic virtual-parent rule is now shared instead of allocated and copied per operation. This adds up during boot with thousands of rules.
  - Revalidation reuses the directory leaf already bound to the inode instead of probing the hash table again, and `nm_child_matches` short-circuits empty names.
  - Rule validation on add: empty names, `NAME_MAX` overflows, unknown flags, conflicting whiteout/opaque/virtual-dir flags and malformed UID ranges are rejected; trailing slashes are normalized.
  - `.` and `..` path components are rejected and dot entries are skipped in readdir, so a rule can no longer be created for a name that the actor can never match.
  - A rule whose backing path resolves to a virtual inode is rejected (#120), preventing loops. Renaming onto a virtual name, and renaming or hardlinking a virtual inode into a directory NoMount manages, are rejected with `-EPERM` (a hardlink into a directory it does not manage, or a `RENAME_EXCHANGE` started from one, is not).
  - Invalid backing child dentries are dropped during revalidation, so a replaced or removed backing file no longer keeps serving a stale dentry.
  - Virtual inode size is synced from the backing inode on open and write, so `stat`/`fstat` reports the real size after writes.
  - Async direct I/O on virtual files is rejected with `-EOPNOTSUPP`, since the proxy don't handle it.
  - Repeated mmaps no longer dirty the virtual inode `S_PRIVATE` flag (atomic clear), removing a cacheline write from the mmap hot path.
  - Virtual directory entries now emit their real `d_type` (char, block, fifo, socket, symlink, ...), not just dir/reg, so `ls`, `find` and other readdir consumers see the right type.
  - File handles now preserve the native `encode_fh` for real inodes, and refuse to encode virtual inodes (`-ESTALE`) instead of handing them to NFS/FUSE/overlay export paths (thanks @1385721 to report this bug).
  - Superblock hooks are removed on `put_super` before the superblock can be freed, hook/unhook is unified, and fake xattr tables are freed after an RCU grace period. Fixes a class of UAFs on unmount.
  - Hijacked callbacks fall back to the live `i_op`/`f_op` when the original pointer is being restored, closing a race during rule teardown.
  - Leaf hash table grew from 64 to 1024 buckets, and the UID exclusion bloom filter from 256 to 1024 bits. Rule control lookups and `nomount_is_uid_blocked` collide far less on devices with many rules
  - `setup.sh` without arguments now actually follows the newest `v*` tag (fetching tags first) instead of blindly pulling `dev`; an explicit tag or commit still works.
  - `Kconfig` now `select`s `KEYS`. NoMount genuinely needs the keyring, and kernels built with `CONFIG_KEYS=n` no longer fail to compile.

- userspace/:
  - **New `nm module load <mod_path> [--targets=...]` and `nm module unload <mod_path>`.** The whole module tree is walked in C, in one pass, replacing the old `find | sh rule-paths.sh | xargs` pipeline.
    - All partitions are auto-detected (`system`, `system_ext`, `vendor`, `odm`, `product`, `apex`, `my_*`, ...), with `--targets` to override the list.
    - `.replace` with content becomes an opaque rule, `.replace` alone or empty becomes a whiteout, `.remove` becomes a whiteout, character devices become whiteouts, and symlinks are resolved with loop detection.
    - `trusted.overlay.opaque=y` is honored, and a failed xattr probe simply degrades to "not opaque" instead of aborting the module.
    - Whiteouted directories skip their whole subtree on load, while unload still walks them to remove every rule underneath.
    - Reports `nm_load_status` / `nm_unload_status` on stderr so the boot scripts and the WebUI can react.
  - **New `nm module list --json [--only=a,b]`.** Lists `/data/adb/modules` natively, reads the real name from `module.prop`, the `disable` and `skip_mount` markers, and counts the live rules per module (whiteouts are attributed by virtual path). This is what makes the WebUI listing fast and correct.
  - Rule batching was reworked into a single bounded pass, flushing pages as they fill. Per-rule errors no longer abort the rest of the batch, and invalid paths/UIDs are reported with an explicit message.
  - UID and range parsing is overflow-safe and validated; paths are normalized (`//`, `.`/`..`, trailing slashes) before they reach the driver.
  - `nm --try-lock` internal mode lets the module scripts take a `flock` through the binary, with no dependency on the `flock` utility.

- module/:
  - **Boot injection is now one `nm module load "$mod_path"` per module.** `rule-paths.sh` and `dump_rules.sh` are gone, along with the `find`/`xargs`/per-file shell forks. Whiteouts, opaque dirs, `.replace`/`.remove` and char devices are all handled by the binary.
  - **Locks were reworked:** each stage takes a dedicated `.boot.flock` / `.lkm.flock` / `.inject.flock` through `nm --try-lock` (no `flock` binary), and the injection lock is held until the script exits. A killed stage can't leave a stale lock behind because the kernel releases the fd, and `metamount.sh` now aborts cleanly on `SIGINT`/`SIGTERM`.
  - The installer prefers `ksud insmod` / `apd insmod` when the root manager supports it, falling back to `lkmloader`, with clearer error messages.
  - `service.sh` logs failures when applying excluded UIDs and the isolated-UID flag instead of swallowing them.
  - `boot-completed.sh` only clears the boot semaphore (and dumps the rules to logcat when rule dumping is on); the lock files are managed by the flock implementation.

- webui/:
  - **Module listing is a single `nm module list --json` call.** No shell loop, no `find`, no per-file `sh`, no JSON stitching in JS: module cards, file counts, whiteout/opaque attribution and statuses all come from one native listing. It is up to 100x faster and stays correct with `.replace`/`.remove`, whiteouts and opaque dirs.
  - Loading and unloading a module from the WebUI is a single `nm module load` / `nm module unload` call, using the exact same walk as boot.
  - **UI state is read with a single shell command:** UID list, exclusions, safe mode, dump-rules flag and isolated-UID state arrive in one `exec` separated by a marker, instead of one `exec` per value. This makes the webui open more fast.
  - The app list is cached in `localStorage` with a 5-minute TTL and refreshed in the background. The first paint uses the cache, `pm list packages` runs in parallel for multiple users, and the selector re-renders in place when the refresh lands.
  - Home stats and module cards are updated from the cached listing; toggling a module no longer re-lists every module.
  - **Rule-to-module attribution moved into the binary.** The old JS walk over rules, modules and path parents is gone, so listing cost no longer explodes with the number of rules.
  - Material You seed detection was fixed: it reads the live `--primary`, falls back to `cmd overlay lookup` accent tones, and caches the seed, so theme colors are stable and correct.
  - Module ids and paths passed to the shell are quoted, closing an injection/whitespace bug.
  - Removed redundant work from the render paths (cached `scrollTop`, no duplicate lookups), and a missing home cache no longer logs an error.

and a lot of other misc changes :)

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

#### Thanks to everyone who kept testing, contributing and reporting through this one: @ZQZCC, @sohan-f, and the testers on the Telegram group 🫂

**Full Changelog**: https://github.com/maxsteeel/nomount/compare/v2.3.0-720...v2.3.1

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
