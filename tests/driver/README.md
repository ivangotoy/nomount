# Driver cases

`kernel.h` is a model of the kernel's file system layer in which the real, whole `kernel/src/nomount.c` runs as a program. Every `*.c` here is a program of cases; `tests/run.sh` finds it and makes one row for each case. A new test is a new file:

```c
#include "kernel.h"   /* another kernel line: first #define LINUX_VERSION_CODE KERNEL_VERSION(6, 12, 0) */

CASE(file_rule, "file rule: the text of the module's file is read")
{
    boot();                                        /* / on erofs, /data on f2fs, the driver loaded */
    make_file("/data/mod/hosts", "module");        /* a rule and its file lie on two filesystems */
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    expect_str("the file", cat(10001, "/system/etc/hosts"), "module");
}
```

`sh tests/driver/cc.sh <file.c> <program>` compiles it, `<program>` names its cases, `<program> <case>` runs one: 0 right, 1 wrong (what was expected, what came), 2 the case itself is wrong. Behind each case the driver is unloaded; what it leaves behind (tables, references, memory, callbacks) makes the case wrong, as do a wrong use of locks, of RCU or of freed memory. Close what you open. The versions 5.10, 5.15, 6.1 (the default), 6.6, 6.12 and 6.18 compile with gcc and clang.

## Helpers (`case.h`; a uid argument says who does it)
- `expect_str(what, got, want)`, `expect_int`, `expect_ok(what, call)`, `expect_error(what, call, ENOENT)`: the checks; `must(call)`: for the preparation
- `text(format, ...)`: a new string; `error_name(result)`: "ok" or "ENOENT"
- `boot()`; `boot_with(root kind, /data kind, /data flags)`: `/system/etc/{hosts,passwd}`, `/system/app/Clock/Clock.apk`, `/data/mod`
- `mount_fs(kind, path, flags)`: `FS_EXT4 FS_F2FS FS_EROFS FS_SQUASHFS FS_TMPFS FS_FUSE FS_PROC FS_SYSFS FS_INCFS FS_VFAT`, flags `RO`, `CASEFOLD`
- `mount_overlay(path, upper or NULL, lower)`, `bind_mount(from, path)`, `sys_umount(path)`; `->mnt_flags` takes `MNT_READONLY`, `MNT_NOEXEC`
- `make_file(path, text)`, `make_file_as(path, text, mode, uid, gid)`, `make_dir(path, mode)`, `make_link(path, target)`, `make_hard_link(path, old)`, `make_whiteout(path)`, `make_casefold(path)`, `set_label(path, label)`: straight on the disk, before the name is used; folders above are made too
- `disk_node(path)`: what is on the disk (`flags` takes `S_IMMUTABLE` and its like); `on_disk(folder, name)`: how often a name is there
- `rule(path, real)`, `rule_hide(path)`, `rule_replace(path, real)`, `rule_del(path)`: for everybody; the driver's answer comes back
- `rule_for(path, real, flags, who)`, `rule_del_for(path, who)`: flags `HIDE`, `REPLACE`; who is `EVERYBODY`, `ONLY(uid)`, `UIDS(a, b)`, `ALL_BUT(a, b)`
- `request_begin(NM_CMD_...)`, `put_rule()`, `put_del()`, `request_put()`, `request_send()`: several rules in one request
- `rules()`: the driver's list as text; `clear_rules()`, `clear_all()`, `uid_exclude(uid)`, `uid_include(uid)`, `exclude_isolated(on)`, `command(cmd, uid, arg)`
- `load()`, `unload()` (`-EAGAIN` while in use); `stays_loaded = true` for a case that must end without the unload
- `cat(uid, path)`, `look(uid, path)` ("file", "folder", "device", "link to x", "ENOENT"), `ls(uid, path)`, `ls_with(uid, path, buffer size, 32-bit)` (both sort the names; `sys_getdents` has the order), `file_path(file)`
- `as(uid)`, `as_process(uid, nr)`, `as_init()`: the task that makes the next calls (the old one comes back); `current->compat`: a 32-bit program
- `sys_open sys_close sys_read sys_pread sys_write sys_lseek sys_getdents sys_mmap read_mapping sys_mprotect_write sys_munmap sys_ioctl sys_fsync sys_setfl sys_fallocate sys_ftruncate sys_splice_read sys_splice_write sys_copy_file_range sys_fstat`: with an open file
- `sys_stat sys_lstat sys_statfs sys_access sys_exec sys_readlink sys_chdir sys_chmod sys_chown sys_utimes sys_truncate sys_getxattr sys_listxattr sys_setxattr sys_name_to_handle sys_mkdir sys_mkfifo sys_symlink sys_link sys_unlink sys_rmdir sys_rename sys_rename2 sys_sync`: with a path; a negative error comes back
- `watch(uid, folder)`: an inotify watch; `events(w)`: what it was told since the last call, `"open x, access x, close_nowrite x"` or `"nothing"`, `/` behind a folder; `unwatch(w)`; `perm_watchers`: from 6.14 on, the value of the event bits in `f_mode` when the driver's open is called
- `drop_caches()`: memory pressure; `settle()`: waiting work and RCU callbacks run; `work_run()`, `rcu_run()`: one round of them
- `start_until(place, uid, function, argument)`: a call that stops at its first `point("place")` (see the headers: `kmalloc`, `mutex_lock`, `iget5_locked`, `lookup`, `readdir`, `fuse request`, ..., `<name> is in the cache`: other calls find the new entry from there on; or the `s_id` of a filesystem: there the driver is about to drop its unused names), `finish(flow)`: it goes on to its end; `start()`: it stops only to wait
- `fail_alloc_at = n`: the driver's n-th allocation from now fails; `user_pages_mapped = n`: the rest of the request is not mapped; `kernel_log`: what the driver printed
- `fuse_no_timeout`, `fuse_plain_readdir`: FUSE entries never stay valid; its listing brings no attributes; `sb->s_writers.frozen`: a frozen filesystem

## What the model does not do
- True parallel running: calls change places only at a `point()` or where they wait, so races of memory order do not show.
- A page cache of its own: reads and mappings show what is on the disk, nothing is written through a mapping, nothing is ever written back.
- Overlayfs is read-only (no copy to the upper layer). FUSE is a server that keeps the tree and lets everybody in. incfs lists its folders as f2fs does and has no pseudo files. vfat stands for every filesystem that the driver does not know by name: it is f2fs without xattrs. Case folding knows ASCII only.
- Rights are owner, group (equal to the uid) and mode; uid 0 may all. SELinux labels are kept, never judged. One mount namespace.
- `RENAME_WHITEOUT`, `O_TMPFILE`, ACLs, quotas, a full disk, file locks and leases. `cat()` ends at the first zero byte.
- inotify tells a folder of open, access, modify, close and attrib of its entries, where each kernel line sends them. Not of create, delete and move, not of the watched folder itself; no watch on a file, no fanotify.
- Without AddressSanitizer in the compiler only a write to freed memory is found, at the end of the case, not a read.
