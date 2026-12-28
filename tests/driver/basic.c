/*
 * The cases that show the model is right on the driver as it is: first the filesystems without a rule, then each
 * kind of rule, its delete, and load and unload. A case ends with an unload and a look for what is left behind.
 */
#include "kernel.h"

static long write_file(const char *path, unsigned int flags, const char *content)
{
    struct file *f = sys_open(path, O_WRONLY | flags, 0644);
    long n;
    if (IS_ERR(f)) return PTR_ERR(f);
    n = sys_write(f, content, strlen(content));
    sys_close(f);
    return n;
}

/* a writable filesystem at /data, as a program finds it */
static void use_filesystem(int kind)
{
    struct kstat st;
    struct file *f;
    struct vm_area_struct *vma;
    char buf[16];

    boot_with(FS_EROFS, kind, 0);
    expect_ok("mkdir", sys_mkdir("/data/d", 0750));
    expect_ok("create", write_file("/data/d/one", O_CREAT | O_EXCL, "first text"));
    expect_error("create it again", write_file("/data/d/one", O_CREAT | O_EXCL, "x"), EEXIST);
    expect_str("read", cat(0, "/data/d/one"), "first text");
    expect_error("a name that is not there", sys_stat("/data/d/two", &st), ENOENT);
    expect_ok("rename to it", sys_rename("/data/d/one", "/data/d/two"));
    expect_str("old name", look(0, "/data/d/one"), "ENOENT");
    expect_str("new name", cat(0, "/data/d/two"), "first text");
    expect_ok("symlink", sys_symlink("../d/two", "/data/d/link"));
    expect_str("the link", look(0, "/data/d/link"), "link to ../d/two");
    expect_str("through the link and ..", cat(0, "/data/d/../d/link"), "first text");
    expect_error("a file is no folder", sys_stat("/data/d/two/x", &st), ENOTDIR);
    if (kind != FS_FUSE) {
        expect_ok("hard link", sys_link("/data/d/two", "/data/d/three"));
        must(sys_stat("/data/d/three", &st));
        expect_int("names of the file", st.nlink, 2);
        expect_ok("delete one of them", sys_unlink("/data/d/three"));
    }
    expect_str("the folder", ls(0, "/data/d"), "link two");
    expect_str("the folder read with small buffers", ls_with(0, "/data/d", 32, false), "link two");
    expect_error("a folder that is not empty", sys_rmdir("/data/d"), ENOTEMPTY);
    /* a FUSE mount without default_permissions leaves the rights to its server */
    expect_str("another uid may not enter", cat(10001, "/data/d/two"), kind == FS_FUSE ? "first text" : "EACCES");
    expect_ok("chmod", sys_chmod("/data/d", 0755));
    expect_str("now it may", cat(10001, "/data/d/two"), "first text");
    expect_ok("chown", sys_chown("/data/d/two", 10001, 10001));
    must(sys_stat("/data/d/two", &st));
    expect_int("the owner", st.uid.val, 10001);
    expect_int("the size", st.size, 10);

    f = sys_open("/data/d/two", O_RDWR, 0);
    expect_ok("open", IS_ERR(f) ? PTR_ERR(f) : 0);
    vma = sys_mmap(f, false, false);
    expect_ok("mmap", IS_ERR(vma) ? PTR_ERR(vma) : 0);
    expect_int("read the mapping", read_mapping(vma, buf, 5, 6), 4);
    expect_ok("delete the open file", sys_unlink("/data/d/two"));
    expect_int("it can still be read", sys_read(f, buf, sizeof(buf)), 10);
    expect_str("its path", file_path(f), "/data/d/two (deleted)");
    sys_munmap(vma);
    sys_close(f);
    drop_caches();
    expect_str("the folder without caches", ls(0, "/data/d"), "link");
    expect_ok("delete the link", sys_unlink("/data/d/link"));
    expect_ok("delete the folder", sys_rmdir("/data/d"));
    expect_str("it is gone", ls(0, "/data"), "mod");
}
CASE(ext4, "model: files, folders, links, rights and mappings of ext4") { use_filesystem(FS_EXT4); }
CASE(f2fs, "model: files, folders, links, rights and mappings of f2fs") { use_filesystem(FS_F2FS); }
CASE(tmpfs, "model: files, folders, links, rights and mappings of tmpfs") { use_filesystem(FS_TMPFS); }
CASE(fuse, "model: files, folders, links, rights and mappings of FUSE") { use_filesystem(FS_FUSE); }

/* one name for each call, in the order of the listing; *@after_first is the position behind the first name */
static const char *names_in_order(struct file *f, loff_t *after_first)
{
    char buf[24] __aligned(8);
    struct dirent64 *one = (struct dirent64 *)buf;
    const char *out = "";
    while (sys_getdents(f, buf, sizeof(buf)) > 0) {
        if (one->d_name[0] == '.') continue;
        if (!*out && after_first) *after_first = one->d_off;
        out = text("%s%s", out, one->d_name);
    }
    return out;
}
CASE(tmpfs_order, "model: a tmpfs lists the newest name first and goes on at the position of a name")
{
    struct file *f;
    loff_t second = 0;
    boot();
    mount_fs(FS_TMPFS, "/data/box", 0);
    must(write_file("/data/box/a", O_CREAT, "a"));
    must(write_file("/data/box/b", O_CREAT, "b"));
    must(write_file("/data/box/c", O_CREAT, "c"));
    f = sys_open("/data/box", O_RDONLY | O_DIRECTORY, 0);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_str("the listing", names_in_order(f, &second), "cba");
    expect_str("at the end", names_in_order(f, NULL), "");
    expect_int("rewinddir", sys_lseek(f, 0, SEEK_SET), 0);
    expect_str("the listing again", names_in_order(f, NULL), "cba");
    expect_int("seekdir", sys_lseek(f, second, SEEK_SET), second);
    expect_str("the rest of it", names_in_order(f, NULL), "ba");
    must(sys_unlink("/data/box/b"));
    expect_int("rewinddir", sys_lseek(f, 0, SEEK_SET), 0);
    expect_str("without the deleted name", names_in_order(f, NULL), "ca");
    sys_close(f);
}

/* the calls that no other case makes, on a file with the text "0123456789" */
static void use_other_calls(const char *path, bool redirected)
{
    static struct pipe_inode_info pipe;
    struct kstatfs fs;
    struct kstat st;
    struct file *f;
    struct vm_area_struct *vma;
    char buf[64] = "";
    u32 flags = 1, handle[4];
    loff_t pos = 4;

    must(sys_chdir("/data"));
    expect_ok("access", sys_access(path, MAY_READ | MAY_WRITE));
    expect_error("execute a file without that right", sys_exec(path), EACCES);
    must(sys_chmod(path, 0755));
    expect_ok("execute", sys_exec(path));
    expect_ok("statfs", sys_statfs(path, &fs));
    expect_int("the kind of filesystem", fs.f_type, EXT4_SUPER_MAGIC);
    expect_ok("set the times", sys_utimes(path, 1000));
    must(sys_stat(path, &st));
    expect_int("the time", st.mtime.tv_sec, 1000);
    expect_ok("set an attribute", sys_setxattr(path, "user.a", "value", 5));
    expect_int("read it", sys_getxattr(path, "user.a", buf, sizeof(buf)), 5);
    expect_int("list the attributes", sys_listxattr(path, buf, sizeof(buf)), sizeof("user.a"));
    expect_ok("remove it", sys_setxattr(path, "user.a", NULL, 0));
    expect_error("it is gone", sys_getxattr(path, "user.a", buf, sizeof(buf)), ENODATA);
    if (!redirected) expect_int("a file handle", sys_name_to_handle(path, handle, 4) > 0, 1);

    f = sys_open(path, O_RDWR, 0);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_int("pread", sys_pread(f, buf, 3, &pos), 3);
    expect_str("its text", text("%.3s", buf), "456");
    expect_int("the end of the file", sys_lseek(f, -2, SEEK_END), 8);
    expect_int("splice from the file", sys_splice_read(f, &pipe, 100), 2);
    expect_int("splice to the file", sys_splice_write(f, &pipe, 100), 2);
    must(sys_fstat(f, &st));
    expect_int("the size", st.size, 12);
    expect_ok("ftruncate", sys_ftruncate(f, 5));
    expect_ok("append from now on", sys_setfl(f, O_APPEND));
    expect_int("write", sys_write(f, "x", 1), 1);
    expect_ok("fsync", sys_fsync(f));
    expect_ok("fallocate", sys_fallocate(f, 0, 0, 100));
    must(sys_fstat(f, &st));
    expect_int("the size", st.size, 100);
    expect_ok("the flags of lsattr", sys_ioctl(f, FS_IOC_GETFLAGS, &flags));
    expect_int("none is set", flags, 0);
    vma = sys_mmap(f, true, false);
    must(IS_ERR(vma) ? PTR_ERR(vma) : 0);
    /* a shared mapping of a redirected file stays read-only */
    expect_str("make the mapping writable", error_name(sys_mprotect_write(vma)), redirected ? "EACCES" : "ok");
    sys_munmap(vma);
    sys_close(f);
    expect_ok("truncate", sys_truncate(path, 6));
    expect_str("the text", cat(0, path), "01234x");
    sys_sync();
    must(sys_chdir("/"));
}
CASE(other_calls, "model: attributes, times, splice, truncate, ioctl and exec, on a stock file and on one behind a rule")
{
    boot_with(FS_EROFS, FS_EXT4, 0);
    mount_fs(FS_EXT4, "/disk", 0);
    make_file("/disk/stock", "0123456789");
    make_file("/data/mod/new", "0123456789");
    must(rule("/disk/added", "/data/mod/new"));
    use_other_calls("/disk/stock", false);
    use_other_calls("/disk/added", true);
    expect_str("the file of the module", cat(0, "/data/mod/new"), "01234x");
}

CASE(casefold, "model: a case-insensitive folder finds each spelling and keeps the first")
{
    boot_with(FS_EROFS, FS_F2FS, CASEFOLD);
    make_casefold("/data/media");
    expect_ok("create", write_file("/data/media/Photo", O_CREAT, "photo"));
    expect_str("another spelling", cat(0, "/data/media/PHOTO"), "photo");
    expect_error("create another spelling", write_file("/data/media/photo", O_CREAT | O_EXCL, "x"), EEXIST);
    expect_str("the listing", ls(0, "/data/media"), "Photo");
}
CASE(overlay, "model: an overlay merges its layers and hides what a whiteout names")
{
    boot();
    make_file("/data/low/dir/a", "low a");
    make_file("/data/low/dir/b", "low b");
    make_file("/data/low/dir/c", "low c");
    make_file("/data/up/dir/b", "up b");
    make_whiteout("/data/up/dir/c");
    mount_overlay("/data/merged", "/data/up", "/data/low");
    expect_str("listing", ls(0, "/data/merged/dir"), "a b");
    expect_str("lower", cat(0, "/data/merged/dir/a"), "low a");
    expect_str("upper", cat(0, "/data/merged/dir/b"), "up b");
    expect_str("hidden", look(0, "/data/merged/dir/c"), "ENOENT");
}
CASE(mounts, "model: a mount hides what is below, a bind mount shows a folder twice, umount ends it")
{
    struct file *f;
    boot();
    make_file("/data/box/below", "below");
    mount_fs(FS_TMPFS, "/data/box", 0);
    make_file("/data/box/inside", "inside");
    expect_str("listing", ls(0, "/data/box"), "inside");
    bind_mount("/system/etc", "/data/etc");
    expect_str("bind", cat(0, "/data/etc/hosts"), "stock hosts");
    expect_str("up out of the bind mount", ls(0, "/data/etc/.."), "box etc mod");
    f = sys_open("/data/etc/hosts", O_RDONLY, 0);
    expect_str("the path of the open file", file_path(f), "/data/etc/hosts");
    expect_error("umount while a file is open", sys_umount("/data/etc"), EBUSY);
    sys_close(f);
    expect_ok("umount", sys_umount("/data/etc"));
    expect_str("nothing is mounted there", ls(0, "/data/etc"), "");
    expect_ok("umount the tmpfs", sys_umount("/data/box"));
    expect_str("what was below", ls(0, "/data/box"), "below");
}

/* the stock view, taken before the rules and compared after them */
static const char *view(uid_t uid)
{
    return text("etc: %s; app: %s; Clock: %s; hosts: %s; passwd: %s; apk: %s; new: %s", ls(uid, "/system/etc"), ls(uid, "/system/app"),
                ls(uid, "/system/app/Clock"), cat(uid, "/system/etc/hosts"), cat(uid, "/system/etc/passwd"),
                cat(uid, "/system/app/Clock/Clock.apk"), look(uid, "/system/etc/new"));
}

CASE(file_rule, "file rule: read, stat, path and mapping show the other file under the stock name")
{
    const char *stock;
    struct file *f;
    struct vm_area_struct *vma;
    struct kstat st;
    char buf[16] = "";

    boot();
    stock = view(0);
    make_file("/data/mod/hosts", "hosts of the module");
    expect_int("add", rule("/system/etc/hosts", "/data/mod/hosts"), 0);
    expect_int("add it again", rule("/system/etc/hosts", "/data/mod/hosts"), 0);
    expect_str("list", rules(), "/system/etc/hosts -> /data/mod/hosts");
    expect_str("read", cat(10001, "/system/etc/hosts"), "hosts of the module");
    expect_str("the listing", ls(10001, "/system/etc"), "hosts passwd");
    must(sys_stat("/system/etc/hosts", &st));
    expect_int("size", st.size, 19);
    f = sys_open("/system/etc/hosts", O_RDONLY, 0);
    expect_str("path of the open file", file_path(f), "/system/etc/hosts");
    vma = sys_mmap(f, false, false);
    expect_ok("mmap", IS_ERR(vma) ? PTR_ERR(vma) : 0);
    expect_int("read the mapping", read_mapping(vma, buf, 5, 0), 5);
    expect_str("its text", text("%.5s", buf), "hosts");
    sys_munmap(vma);
    sys_close(f);
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    expect_int("delete it again", rule_del("/system/etc/hosts"), 0);
    expect_str("after the delete", view(0), stock);
    expect_str("list", rules(), "");
}
CASE(folder_rule, "folder rule: the module's folder stands in the place of the stock one")
{
    const char *stock;
    boot();
    stock = view(0);
    make_file("/data/mod/Clock/extra", "extra");
    make_file("/data/mod/Clock/lib/x.so", "library");
    make_file("/data/mod/one", "a file with a rule of its own");
    expect_int("add", rule("/system/app/Clock", "/data/mod/Clock"), 0);
    expect_str("listing", ls(0, "/system/app/Clock"), "extra lib");
    expect_str("a file of the module", cat(0, "/system/app/Clock/extra"), "extra");
    expect_str("a folder of the module", ls(0, "/system/app/Clock/lib"), "x.so");
    expect_str("a file in it", cat(0, "/system/app/Clock/lib/x.so"), "library");
    expect_str("a stock file", look(0, "/system/app/Clock/Clock.apk"), "ENOENT");
    expect_int("a rule inside of the folder", rule("/system/app/Clock/one", "/data/mod/one"), 0);
    expect_str("listing", ls(0, "/system/app/Clock"), "extra lib one");
    expect_str("the file", cat(0, "/system/app/Clock/one"), "a file with a rule of its own");
    expect_int("delete", rule_del("/system/app/Clock/one"), 0);
    expect_int("delete", rule_del("/system/app/Clock"), 0);
    expect_str("after the delete", view(0), stock);
}
CASE(whiteout, "whiteout: the name is gone for open, stat and listing")
{
    const char *stock;
    struct kstat st;
    boot();
    stock = view(0);
    expect_int("add", rule_hide("/system/etc/hosts"), 0);
    expect_str("list", rules(), "/system/etc/hosts hidden");
    expect_str("open", cat(0, "/system/etc/hosts"), "ENOENT");
    expect_error("stat", sys_stat("/system/etc/hosts", &st), ENOENT);
    expect_str("listing", ls(0, "/system/etc"), "passwd");
    expect_int("hide a folder", rule_hide("/system/app/Clock"), 0);
    expect_str("what is in it", cat(0, "/system/app/Clock/Clock.apk"), "ENOENT");
    expect_int("delete", rule_del("/system/app/Clock"), 0);
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    expect_str("after the delete", view(0), stock);
}
CASE(new_folder, "new folder: a rule below folders that are not there makes them")
{
    const char *stock;
    boot();
    stock = view(0);
    make_file("/data/mod/Radio.apk", "radio");
    expect_int("add", rule("/system/app/Radio/base/Radio.apk", "/data/mod/Radio.apk"), 0);
    expect_str("listing", ls(0, "/system/app"), "Clock Radio");
    expect_str("listing of the new folder", ls(0, "/system/app/Radio"), "base");
    expect_str("the new folder", look(0, "/system/app/Radio/base"), "folder");
    expect_str("the file", cat(0, "/system/app/Radio/base/Radio.apk"), "radio");
    expect_str("back out of it", ls(0, "/system/app/Radio/base/../.."), "Clock Radio");
    expect_int("delete", rule_del("/system/app/Radio/base/Radio.apk"), 0);
    expect_str("the new folder is gone", look(0, "/system/app/Radio"), "ENOENT");
    expect_str("after the delete", view(0), stock);
}
CASE(opaque_folder, "opaque folder rule: only the names with a rule of their own are left")
{
    const char *stock;
    boot();
    stock = view(0);
    make_file("/data/mod/Clock/Clock.apk", "clock of the module");
    make_file("/data/mod/Clock/more", "more");
    /* as nm module load sends a folder with a .replace in it */
    request_begin(NM_CMD_ADD_RULE);
    put_rule("/system/app/Clock", "/data/mod/Clock", REPLACE, EVERYBODY);
    put_rule("/system/app/Clock/more", "/data/mod/Clock/more", 0, EVERYBODY);
    expect_int("add", request_send(), 0);
    expect_str("listing", ls(0, "/system/app/Clock"), "more");
    expect_str("a stock file", look(0, "/system/app/Clock/Clock.apk"), "ENOENT");
    expect_int("a rule for the stock name", rule("/system/app/Clock/Clock.apk", "/data/mod/Clock/Clock.apk"), 0);
    expect_str("listing", ls(0, "/system/app/Clock"), "Clock.apk more");
    expect_str("the file", cat(0, "/system/app/Clock/Clock.apk"), "clock of the module");
    request_begin(NM_CMD_DEL_RULE);
    put_del("/system/app/Clock", EVERYBODY);
    put_del("/system/app/Clock/more", EVERYBODY);
    put_del("/system/app/Clock/Clock.apk", EVERYBODY);
    expect_int("delete", request_send(), 0);
    expect_str("after the delete", view(0), stock);
}
CASE(one_uid, "a rule for one uid, a range and all but a range is seen by those only")
{
    const char *stock;
    boot();
    stock = view(0);
    make_file("/data/mod/hosts", "for one");
    make_file("/data/mod/passwd", "for some");
    make_file("/data/mod/new", "for most");
    expect_int("one", rule_for("/system/etc/hosts", "/data/mod/hosts", 0, ONLY(10001)), 0);
    expect_int("a range", rule_for("/system/etc/passwd", "/data/mod/passwd", 0, UIDS(10001, 10002)), 0);
    expect_int("all but a range", rule_for("/system/etc/new", "/data/mod/new", 0, ALL_BUT(10002, 10003)), 0);
    expect_str("the one", cat(10001, "/system/etc/hosts"), "for one");
    expect_str("another", cat(10002, "/system/etc/hosts"), "stock hosts");
    expect_str("the one once more", cat(10001, "/system/etc/hosts"), "for one");
    expect_str("in the range", cat(10002, "/system/etc/passwd"), "for some");
    expect_str("behind it", cat(10003, "/system/etc/passwd"), "stock passwd");
    expect_str("in the range left out", ls(10002, "/system/etc"), "hosts passwd");
    expect_str("outside of it", ls(10004, "/system/etc"), "hosts new passwd");
    expect_str("the file", cat(10004, "/system/etc/new"), "for most");
    expect_int("delete", rule_del_for("/system/etc/hosts", ONLY(10001)), 0);
    expect_int("delete", rule_del_for("/system/etc/passwd", UIDS(10001, 10002)), 0);
    expect_int("delete", rule_del_for("/system/etc/new", ALL_BUT(10002, 10003)), 0);
    expect_str("after the delete", view(10001), stock);
}
CASE(uid_range_all, "a rule for the range of all uids stays beside the global rule, each is deleted alone")
{
    const struct who all = UIDS(0, UINT_MAX);
    const char *path = "/system/etc/hosts";
    boot();
    make_file("/data/mod/global", "global");
    make_file("/data/mod/all", "all");
    for (int first = 0; first < 2; first++) {
        expect_int("the first", rule_for(path, first ? "/data/mod/all" : "/data/mod/global", 0, first ? all : EVERYBODY), 0);
        expect_int("the second", rule_for(path, first ? "/data/mod/global" : "/data/mod/all", 0, first ? EVERYBODY : all), 0);
        expect_str("the list", rules(), "/system/etc/hosts -> /data/mod/all uids 0-4294967295; /system/etc/hosts -> /data/mod/global");
        expect_str("uid 0", cat(0, path), "all");
        expect_str("another uid", cat(10123, path), "all");
        expect_int("delete the range", rule_del_for(path, all), 0);
        expect_str("behind the delete", cat(10123, path), "global");
        expect_int("delete the global rule", rule_del(path), 0);
        expect_str("the list", rules(), "");
        expect_str("behind both", cat(10123, path), "stock hosts");
    }
}
CASE(excluded_uid, "an excluded uid sees the stock files, the others the rules")
{
    const char *stock;
    boot();
    stock = view(10001);
    make_file("/data/mod/hosts", "hosts of the module");
    make_file("/data/mod/new", "new");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/new", "/data/mod/new"));
    must(rule_hide("/system/etc/passwd"));
    expect_int("exclude", uid_exclude(10001), 0);
    expect_str("the excluded uid", view(10001), stock);
    expect_str("another uid", ls(10002, "/system/etc"), "hosts new");
    expect_str("another uid", cat(10002, "/system/etc/hosts"), "hosts of the module");
    expect_str("the excluded uid once more", view(10001), stock);
    expect_int("include", uid_include(10001), 0);
    expect_str("it sees the rules now", cat(10001, "/system/etc/hosts"), "hosts of the module");
    expect_int("exclude isolated processes", exclude_isolated(1), 0);
    expect_str("an isolated process", view(99001), stock);
}
CASE(listing, "the listing of a big folder with injected and hidden names, each once, with buffers of any size")
{
    static const size_t sizes[] = { 32, 72, 400, 4096, 32768 };
    static const int kinds[] = { FS_EXT4, FS_F2FS, FS_EROFS, FS_TMPFS };
    const char *want[ARRAY_SIZE(kinds)];

    boot_with(FS_EROFS, FS_F2FS, 0);
    for (int i = 0; i < 40; i++) make_file(text("/data/mod/new%03d", i), "new");
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *top = text("/data/disk%d", k);
        mount_fs(kinds[k], top, 0);
        for (int i = 0; i < 200; i++) make_file(text("%s/dir/file%03d", top, i), "stock");
        for (int i = 0; i < 40; i++) must(rule(text("%s/dir/new%03d", top, i), text("/data/mod/new%03d", i)));
        char *names[400];
        int n = 0;
        for (int i = 0; i < 40; i++) names[n++] = text("new%03d", i);
        for (int i = 0; i < 200; i++) {
            const char *name = text("file%03d", i);
            int answer = i % 10 ? 0 : rule_hide(text("%s/dir/%s", top, name));
            /* the driver may refuse to hide a name that a tmpfs has (tmpfs_target.c) */
            bool refused = kinds[k] == FS_TMPFS && (answer == -EOPNOTSUPP || answer == -EXDEV);
            if (!refused) must(answer);
            if (i % 10 || refused) names[n++] = (char *)name;
        }
        want[k] = sorted(names, n, " ");
    }
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++)
        for (int s = 0; s < (int)ARRAY_SIZE(sizes); s++)
            expect_str(text("%s, buffers of %zu", fs_types[kinds[k]].name, sizes[s]), ls_with(0, text("/data/disk%d/dir", k), sizes[s], false), want[k]);
}
CASE(batch, "several rules in one request: a long one, its list and its delete")
{
    boot();
    make_dir("/system/many", 0755);
    make_file("/data/mod/x", "x");
    request_begin(NM_CMD_ADD_RULE);
    for (int i = 0; i < 300; i++) put_rule(text("/system/many/name%03d", i), "/data/mod/x", 0, EVERYBODY);
    expect_int("add", request_send(), 0);
    expect_int("the list", strlen(rules()), 300 * strlen("/system/many/name000 -> /data/mod/x; ") - 2);
    expect_str("the last one", cat(0, "/system/many/name299"), "x");
    request_begin(NM_CMD_DEL_RULE);
    for (int i = 0; i < 300; i++) put_del(text("/system/many/name%03d", i), EVERYBODY);
    expect_int("delete", request_send(), 0);
    expect_str("the folder", ls(0, "/system/many"), "");
    expect_str("the list", rules(), "");
}

CASE(unload_with_rules, "load and unload with all kinds of rules: the stock view is back, nothing is left behind")
{
    const char *stock;
    boot();
    stock = view(0);
    make_file("/data/mod/hosts", "hosts of the module");
    make_file("/data/mod/Clock/more", "more");
    for (int round = 0; round < 2; round++) {
        must(rule("/system/etc/hosts", "/data/mod/hosts"));
        must(rule("/system/etc/sub/new", "/data/mod/hosts"));
        must(rule_hide("/system/etc/passwd"));
        must(rule_replace("/system/app/Clock", "/data/mod/Clock"));
        must(rule("/system/app/Clock/more", "/data/mod/Clock/more"));
        expect_str("the rules work", ls(0, "/system/etc"), "hosts sub");
        expect_str("the rules work", cat(0, "/system/etc/sub/new"), "hosts of the module");
        expect_str("the rules work", ls(0, "/system/app/Clock"), "more");
        expect_ok("unload", unload());
        settle();
        expect_str("after the unload", view(0), stock);
        if (!round) must(load());
    }
}
CASE(unload_open_file, "a file of a rule that is open or mapped keeps the driver loaded, a closed one does not")
{
    struct file *f;
    char buf[16];
    boot();
    make_file("/data/mod/hosts", "hosts of the module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    f = sys_open("/system/etc/hosts", O_RDONLY, 0);
    expect_error("unload", unload(), EAGAIN);
    expect_int("read", sys_read(f, buf, 5), 5);
    sys_close(f);
    expect_ok("unload", unload());
    expect_str("stock", cat(0, "/system/etc/hosts"), "stock hosts");
}
static void read_hosts(void *out) { *(const char **)out = cat(10001, "/system/etc/hosts"); }
CASE(two_callers, "a rule is deleted while another process opens its file: it reads one of the two files")
{
    const char *came = NULL;
    struct flow *f;
    boot();
    make_file("/data/mod/hosts", "hosts of the module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    f = start_until("iget5_locked", 10001, read_hosts, &came);
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    settle();
    finish(f);
    if (strcmp(came, "stock hosts")) expect_str("the other process", came, "hosts of the module");
    expect_str("afterwards", cat(10001, "/system/etc/hosts"), "stock hosts");
}
