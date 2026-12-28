/*
 * Rules for a path on a tmpfs. A name of a tmpfs is a dentry and nothing else: it has to outlive a rule for it, and
 * what tmpfs frees with an inode has to be its own. The driver may take a rule for a name that a tmpfs has already, or
 * refuse it with EOPNOTSUPP or EXDEV; a name that is not there yet always takes one.
 */
#include "kernel.h"

static struct super_block *boot_tmpfs(int data_kind)
{
    struct super_block *sb;
    boot_with(FS_EROFS, data_kind, 0);
    sb = mount_fs(FS_TMPFS, "/box", 0);
    make_file("/box/config", "stock");
    make_file("/box/other", "other");
    make_file("/data/mod/new", "module");
    return sb;
}
/* false: the driver refused the rule, which then is not in the list */
static bool taken(int answer)
{
    if (answer != -EOPNOTSUPP && answer != -EXDEV) { expect_str("add", error_name(answer), "ok"); return !answer; }
    expect_str("the list after the refused rule", rules(), "");
    return false;
}
static long write_file(const char *path, unsigned int flags, const char *content)
{
    struct file *f = sys_open(path, O_WRONLY | flags, 0644);
    long n;
    if (IS_ERR(f)) return PTR_ERR(f);
    n = sys_write(f, content, strlen(content));
    sys_close(f);
    return n;
}
static void expect_stock(const char *when, uid_t uid)
{
    expect_str(text("%s: the listing", when), ls(uid, "/box"), "config other");
    expect_str(text("%s: the file", when), cat(uid, "/box/config"), "stock");
    expect_str(text("%s: its neighbour", when), cat(uid, "/box/other"), "other");
}

/* ---- a name that the tmpfs has ---- */
static void rule_and_delete(void)
{
    if (taken(rule("/box/config", "/data/mod/new"))) {
        expect_str("a process", cat(2000, "/box/config"), "module");
        expect_str("the listing", ls(2000, "/box"), "config other");
    } else expect_stock("a refused rule", 2000);
    expect_int("delete", rule_del("/box/config"), 0);
    expect_stock("after the delete", 2000);
    drop_caches();
    settle();
    expect_stock("later", 0);
}
CASE(stock_deleted, "tmpfs: the stock file is back when its rule is deleted") { boot_tmpfs(FS_F2FS); rule_and_delete(); }
CASE(stock_ramfs, "ramfs: the stock file is back when its rule is deleted")
{
    boot_tmpfs(FS_F2FS)->s_magic = RAMFS_MAGIC;
    rule_and_delete();
}
CASE(stock_excluded, "tmpfs: an excluded uid sees the stock file while there is a rule for it")
{
    struct kstat st;
    boot_tmpfs(FS_F2FS);
    must(uid_exclude(10001));
    taken(rule("/box/config", "/data/mod/new"));
    expect_stock("the excluded uid", 10001);
    cat(2000, "/box/config");
    expect_str("the excluded uid behind another one", cat(10001, "/box/config"), "stock");
    as(10001);
    expect_ok("stat", sys_stat("/box/config", &st));
    as(0);
    expect_int("the size", st.size, 5);
}
CASE(stock_one_uid, "tmpfs: with a rule for one uid the others see the stock file")
{
    boot_tmpfs(FS_F2FS);
    if (taken(rule_for("/box/config", "/data/mod/new", 0, ONLY(10001)))) expect_str("the one", cat(10001, "/box/config"), "module");
    expect_stock("another uid", 10002);
    expect_int("delete", rule_del_for("/box/config", ONLY(10001)), 0);
    expect_stock("after the delete", 10001);
}
CASE(stock_cleared, "tmpfs: the stock file is back when all rules are cleared")
{
    boot_tmpfs(FS_F2FS);
    if (taken(rule("/box/config", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/config"), "module");
    expect_int("clear", clear_rules(), 0);
    settle();
    expect_stock("after the clear", 2000);
}
CASE(stock_unloaded, "tmpfs: the stock file is back when the driver is unloaded")
{
    boot_tmpfs(FS_F2FS);
    if (taken(rule("/box/config", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/config"), "module");
    expect_ok("unload", unload());
    settle();
    expect_stock("after the unload", 2000);
}
CASE(stock_replaced, "tmpfs: the stock file is back behind a rule that was changed to another file")
{
    boot_tmpfs(FS_F2FS);
    make_file("/data/mod/newer", "newer");
    if (taken(rule("/box/config", "/data/mod/new"))) expect_str("the first", cat(2000, "/box/config"), "module");
    if (taken(rule("/box/config", "/data/mod/newer"))) expect_str("the second", cat(2000, "/box/config"), "newer");
    expect_int("delete", rule_del("/box/config"), 0);
    expect_stock("after the delete", 2000);
}
static void folder_and_delete(u32 flags)
{
    boot_tmpfs(FS_F2FS);
    make_file("/box/dir/stock", "stock of the folder");
    make_file("/data/mod/dir/more", "more");
    must(uid_exclude(10001));
    if (taken(rule_for("/box/dir", "/data/mod/dir", flags, EVERYBODY))) {
        expect_str("a process", ls(2000, "/box/dir"), flags ? "" : "more");
        settle();
    } else expect_str("a refused rule", ls(2000, "/box/dir"), "stock");
    expect_str("the excluded uid", cat(10001, "/box/dir/stock"), "stock of the folder");
    expect_int("delete", rule_del("/box/dir"), 0);
    expect_str("after the delete", ls(2000, "/box/dir"), "stock");
    expect_str("its file", cat(2000, "/box/dir/stock"), "stock of the folder");
}
CASE(stock_folder, "tmpfs: a stock folder is back when its rule is deleted") { folder_and_delete(0); }
CASE(stock_opaque, "tmpfs: a stock folder is back when its opaque rule is deleted") { folder_and_delete(REPLACE); }
CASE(stock_link, "tmpfs: a stock link is back when its rule is deleted")
{
    boot_tmpfs(FS_F2FS);
    make_link("/box/link", "/system/etc/hosts");
    if (taken(rule("/box/link", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/link"), "module");
    expect_int("delete", rule_del("/box/link"), 0);
    expect_str("after the delete", look(2000, "/box/link"), "link to /system/etc/hosts");
    expect_str("through the link", cat(2000, "/box/link"), "stock hosts");
}
CASE(stock_hidden, "tmpfs: a whiteout does not take the stock file away for ever")
{
    boot_tmpfs(FS_F2FS);
    must(uid_exclude(10001));
    if (taken(rule_hide("/box/config"))) {
        expect_str("open", cat(2000, "/box/config"), "ENOENT");
        expect_str("the listing", ls(2000, "/box"), "other");
    } else expect_stock("a refused whiteout", 2000);
    expect_stock("the excluded uid", 10001);
    expect_int("delete", rule_del("/box/config"), 0);
    expect_stock("after the delete", 2000);
}
CASE(stock_subfolder, "tmpfs: a stock file in a folder of the tmpfs is back when its rule is deleted")
{
    boot_tmpfs(FS_F2FS);
    make_file("/box/a/b/file", "deep");
    make_file("/box/a/b/next", "next");
    if (taken(rule("/box/a/b/file", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/a/b/file"), "module");
    expect_str("its neighbour", cat(2000, "/box/a/b/next"), "next");
    expect_int("delete", rule_del("/box/a/b/file"), 0);
    expect_str("after the delete", cat(2000, "/box/a/b/file"), "deep");
    expect_str("the listing", ls(2000, "/box/a/b"), "file next");
}
CASE(stock_made_later, "tmpfs: a file that a program made where a rule was is a stock file for the next rule")
{
    boot_tmpfs(FS_F2FS);
    expect_int("a rule for a new name", rule("/box/log", "/data/mod/new"), 0);
    expect_str("a process", cat(2000, "/box/log"), "module");
    expect_int("delete", rule_del("/box/log"), 0);
    expect_ok("a program makes the file", write_file("/box/log", O_CREAT | O_EXCL, "log"));
    expect_str("its text", cat(2000, "/box/log"), "log");
    if (taken(rule("/box/log", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/log"), "module");
    expect_int("delete", rule_del("/box/log"), 0);
    expect_str("after the delete", cat(2000, "/box/log"), "log");
}
CASE(stock_beside_rule, "tmpfs: a file that a program made beside a rule for one uid is a stock file for the next rule")
{
    int answer;
    boot_tmpfs(FS_F2FS);
    expect_int("a rule for one uid and a new name", rule_for("/box/log", "/data/mod/new", 0, ONLY(10001)), 0);
    expect_ok("a program without the rule makes the file", write_file("/box/log", O_CREAT | O_EXCL, "log"));
    expect_str("its text", cat(2000, "/box/log"), "log");
    answer = rule_for("/box/log", "/data/mod/new", 0, ONLY(10002));
    if (answer != -EOPNOTSUPP && answer != -EXDEV) {
        expect_str("add", error_name(answer), "ok");
        expect_str("the second uid", cat(10002, "/box/log"), "module");
    }
    expect_str("a uid without a rule", cat(2000, "/box/log"), "log");
    expect_int("delete", rule_del_for("/box/log", ONLY(10002)), 0);
    expect_int("delete", rule_del_for("/box/log", ONLY(10001)), 0);
    expect_str("after the delete", cat(2000, "/box/log"), "log");
}
/* a root manager leaves an empty file on its tmpfs and mounts the stock file on it: a path walk ends in the mount, the
 * name that a rule takes away is the one below */
CASE(stock_mount_point, "tmpfs: a stock file that is mounted on a name of the tmpfs is back when its rule is deleted")
{
    boot_tmpfs(FS_F2FS);
    bind_mount("/system/etc/hosts", "/box/hosts");
    must(uid_exclude(10001));
    expect_str("before", cat(2000, "/box/hosts"), "stock hosts");
    if (taken(rule("/box/hosts", "/data/mod/new"))) expect_str("a process", cat(2000, "/box/hosts"), "module");
    else expect_str("a refused rule", cat(2000, "/box/hosts"), "stock hosts");
    expect_str("the excluded uid", cat(10001, "/box/hosts"), "stock hosts");
    expect_int("delete", rule_del("/box/hosts"), 0);
    expect_str("after the delete", cat(2000, "/box/hosts"), "stock hosts");
    expect_str("the listing", ls(2000, "/box"), "config hosts other");
}
/* the memory runs out in each place of the add, one after the other */
static void add_without_memory(const char *path, const char *real, const char *inside, const char *want)
{
    boot_tmpfs(FS_F2FS);
    make_file("/box/dir/stock", "in the folder");
    make_file("/data/mod/dir/more", "more");
    for (int n = 1, err = -ENOMEM; err == -ENOMEM; n++) {
        if (n > 50) case_error("the add never comes to its end");
        fail_alloc_at = n;
        err = rule(path, real);
        fail_alloc_at = 0;
        if (err == -ENOMEM) expect_str(text("behind the failed allocation %d", n), cat(2000, inside), want);
        if (wrong) return;
    }
}
CASE(no_memory_folder, "tmpfs: a folder rule that fails for want of memory leaves the stock folder there") { add_without_memory("/box/dir", "/data/mod/dir", "/box/dir/stock", "in the folder"); }
CASE(no_memory_file, "tmpfs: a file rule that fails for want of memory leaves the stock file there") { add_without_memory("/box/config", "/data/mod/new", "/box/config", "stock"); }
CASE(same_filesystem, "tmpfs: a rule with its file on the same tmpfs is refused with EXDEV, the stock file stays")
{
    boot_tmpfs(FS_F2FS);
    expect_error("on a stock name", rule("/box/config", "/box/other"), EXDEV);
    expect_error("on a new name", rule("/box/new", "/box/other"), EXDEV);
    expect_str("the list", rules(), "");
    expect_stock("afterwards", 2000);
    mount_fs(FS_TMPFS, "/crate", 0);
    make_file("/crate/file", "another tmpfs");
    expect_int("from another tmpfs", rule("/box/new", "/crate/file"), 0);
    expect_str("its text", cat(2000, "/box/new"), "another tmpfs");
}
CASE(open_stock, "tmpfs: a program with the stock file open reads on while a rule comes and goes")
{
    struct file *f;
    char buf[16] = "";
    boot_tmpfs(FS_F2FS);
    f = sys_open("/box/config", O_RDONLY, 0);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_int("the first bytes", sys_read(f, buf, 2), 2);
    taken(rule("/box/config", "/data/mod/new"));
    cat(2000, "/box/config");
    expect_int("under the rule", sys_read(f, buf + 2, 2), 2);
    expect_int("delete", rule_del("/box/config"), 0);
    settle();
    expect_int("after the delete", sys_read(f, buf + 4, 2), 1);
    expect_str("the text", buf, "stock");
    sys_close(f);
}

/* ---- a name that the tmpfs does not have ---- */
CASE(new_name, "tmpfs: a rule for a new name: read, stat, statfs, listing, exclusion, change and delete")
{
    struct super_block *sb = boot_tmpfs(FS_F2FS);
    struct kstat st;
    struct kstatfs fs;
    make_file("/data/mod/newer", "newer");
    must(uid_exclude(10001));
    expect_str("before", look(2000, "/box/new"), "ENOENT");
    expect_int("add", rule("/box/new", "/data/mod/new"), 0);
    expect_stock("the excluded uid", 10001);
    expect_str("the excluded uid, the new name", look(10001, "/box/new"), "ENOENT");
    expect_str("read", cat(2000, "/box/new"), "module");
    expect_str("listing", ls(2000, "/box"), "config new other");
    expect_str("listing with small buffers", ls_with(2000, "/box", 32, false), "config new other");
    expect_ok("stat", sys_stat("/box/new", &st));
    expect_int("the size", st.size, 6);
    expect_int("the device is the tmpfs", st.dev, sb->s_dev);
    expect_ok("statfs", sys_statfs("/box/new", &fs));
    expect_int("the kind of filesystem", fs.f_type, TMPFS_MAGIC);
    expect_int("the same rule again", rule("/box/new", "/data/mod/new"), 0);
    expect_int("another file for it", rule("/box/new", "/data/mod/newer"), 0);
    expect_str("the other file", cat(2000, "/box/new"), "newer");
    expect_int("a second rule for one uid", rule_for("/box/new", "/data/mod/new", 0, ONLY(10002)), 0);
    expect_str("the one", cat(10002, "/box/new"), "module");
    expect_str("another uid", cat(10003, "/box/new"), "newer");
    expect_int("delete", rule_del_for("/box/new", ONLY(10002)), 0);
    expect_str("the one again", cat(10002, "/box/new"), "newer");
    expect_int("delete", rule_del("/box/new"), 0);
    expect_str("after the delete", look(2000, "/box/new"), "ENOENT");
    expect_stock("after the delete", 2000);
}
CASE(name_free_again, "tmpfs: the name of a stock file that was deleted takes a rule like a new one")
{
    boot_tmpfs(FS_F2FS);
    expect_ok("a program deletes the file", sys_unlink("/box/config"));
    expect_int("add", rule("/box/config", "/data/mod/new"), 0);
    expect_str("read", cat(2000, "/box/config"), "module");
    expect_int("delete", rule_del("/box/config"), 0);
    expect_str("after the delete", look(2000, "/box/config"), "ENOENT");
    expect_ok("a program makes it again", write_file("/box/config", O_CREAT | O_EXCL, "stock"));
    expect_stock("made again", 2000);
}
CASE(hidden_new_name, "tmpfs: a whiteout for a name that is not there changes nothing")
{
    boot_tmpfs(FS_F2FS);
    expect_int("add", rule_hide("/box/none"), 0);
    expect_str("open", cat(2000, "/box/none"), "ENOENT");
    expect_stock("with the whiteout", 2000);
    expect_int("delete", rule_del("/box/none"), 0);
    expect_stock("after the delete", 2000);
}
/* what a root manager builds: a tmpfs over a system folder, with folders in it and mounts of the files that stay */
CASE(skeleton, "tmpfs over a system folder: files, folders and new folders of a module are injected into it")
{
    boot();
    mount_fs(FS_TMPFS, "/system/app", 0);
    make_dir("/system/app/Radio/lib", 0755);
    make_file("/data/mod/Radio.apk", "radio");
    make_file("/data/mod/Clock/Clock.apk", "clock of the module");
    must(uid_exclude(10001));
    expect_int("a file in a folder of it", rule("/system/app/Radio/Radio.apk", "/data/mod/Radio.apk"), 0);
    expect_int("a file further down", rule("/system/app/Radio/lib/radio.so", "/data/mod/Radio.apk"), 0);
    expect_int("a folder", rule("/system/app/Clock", "/data/mod/Clock"), 0);
    expect_int("a new folder", rule("/system/app/More/base/More.apk", "/data/mod/Radio.apk"), 0);
    expect_int("another file for a name in the module's folder", rule("/system/app/Clock/Clock.apk", "/data/mod/Radio.apk"), 0);
    expect_int("a name beside it", rule("/system/app/More/base/two", "/data/mod/Radio.apk"), 0);
    expect_str("the excluded uid", look(10001, "/system/app/Clock"), "ENOENT");
    expect_str("the excluded uid", look(10001, "/system/app/More"), "ENOENT");
    expect_str("the excluded uid", look(10001, "/system/app/Radio/Radio.apk"), "ENOENT");
    expect_str("the excluded uid: the listing", ls(10001, "/system/app"), "Radio");
    expect_str("the listing", ls(2000, "/system/app"), "Clock More Radio");
    expect_str("the folder", ls(2000, "/system/app/Radio"), "Radio.apk lib");
    expect_str("the file", cat(2000, "/system/app/Radio/Radio.apk"), "radio");
    expect_str("further down", cat(2000, "/system/app/Radio/lib/radio.so"), "radio");
    expect_str("the module's folder", cat(2000, "/system/app/Clock/Clock.apk"), "radio");
    expect_str("the new folder", ls(2000, "/system/app/More/base"), "More.apk two");
    expect_int("delete", rule_del("/system/app/Clock/Clock.apk"), 0);
    expect_str("the module's own file", cat(2000, "/system/app/Clock/Clock.apk"), "clock of the module");
    expect_int("clear", clear_rules(), 0);
    settle();
    expect_str("after the clear", look(2000, "/system/app/Clock"), "ENOENT");
    expect_str("after the clear", look(2000, "/system/app/More"), "ENOENT");
    expect_str("after the clear", look(2000, "/system/app/Radio/Radio.apk"), "ENOENT");
    expect_str("after the clear, the listing", ls(2000, "/system/app"), "Radio");
    expect_str("after the clear, the folder", ls(2000, "/system/app/Radio"), "lib");
}
CASE(not_on_tmpfs, "a stock file behind a mount point or a link of a tmpfs is no name of the tmpfs: its rule works, the file comes back")
{
    boot_tmpfs(FS_F2FS);
    mount_fs(FS_EROFS, "/box/art", 0);
    make_file("/box/art/lib.so", "stock library");
    make_link("/box/etc", "/system/etc");
    must(uid_exclude(10001));
    expect_int("behind the mount point", rule("/box/art/lib.so", "/data/mod/new"), 0);
    expect_int("behind the link", rule("/box/etc/hosts", "/data/mod/new"), 0);
    expect_str("behind the mount point", cat(2000, "/box/art/lib.so"), "module");
    expect_str("behind the link", cat(2000, "/box/etc/hosts"), "module");
    expect_str("the excluded uid", cat(10001, "/box/art/lib.so"), "stock library");
    expect_str("the excluded uid", cat(10001, "/box/etc/hosts"), "stock hosts");
    expect_int("delete", rule_del("/box/art/lib.so"), 0);
    expect_int("delete", rule_del("/box/etc/hosts"), 0);
    expect_str("after the delete", cat(2000, "/box/art/lib.so"), "stock library");
    expect_str("after the delete", cat(2000, "/box/etc/hosts"), "stock hosts");
}
CASE(batch, "tmpfs: a stock name in a request of several rules does not stop the others")
{
    int answer;
    boot_tmpfs(FS_F2FS);
    request_begin(NM_CMD_ADD_RULE);
    put_rule("/box/first", "/data/mod/new", 0, EVERYBODY);
    put_rule("/box/config", "/data/mod/new", 0, EVERYBODY);
    put_rule("/box/last", "/data/mod/new", 0, EVERYBODY);
    put_rule("/system/etc/hosts", "/data/mod/new", 0, EVERYBODY);
    answer = request_send();
    if (answer != -EOPNOTSUPP && answer != -EXDEV) expect_str("add", error_name(answer), "ok");
    expect_str("the first", cat(2000, "/box/first"), "module");
    expect_str("the last", cat(2000, "/box/last"), "module");
    expect_str("on another filesystem", cat(2000, "/system/etc/hosts"), "module");
}
static void read_new(void *out) { *(const char **)out = cat(2000, "/box/new"); }
CASE(two_callers, "tmpfs: a rule is deleted while another process opens its file: it reads the file or finds none")
{
    const char *came = NULL;
    struct flow *f;
    boot_tmpfs(FS_F2FS);
    must(rule("/box/new", "/data/mod/new"));
    f = start_until("iget5_locked", 2000, read_new, &came);
    expect_int("delete", rule_del("/box/new"), 0);
    settle();
    finish(f);
    if (strcmp(came, "ENOENT")) expect_str("the other process", came, "module");
    expect_str("afterwards", look(2000, "/box/new"), "ENOENT");
    expect_stock("afterwards", 2000);
}
CASE(unload_new, "tmpfs: unload with rules for new files and folders, load and add again")
{
    boot_tmpfs(FS_F2FS);
    make_file("/data/mod/dir/more", "more");
    for (int round = 0; round < 2; round++) {
        must(rule("/box/new", "/data/mod/new"));
        must(rule("/box/made/by/driver", "/data/mod/new"));
        must(rule("/box/dir", "/data/mod/dir"));
        expect_str("the rules work", ls(2000, "/box"), "config dir made new other");
        expect_str("the rules work", cat(2000, "/box/made/by/driver"), "module");
        expect_str("the rules work", cat(2000, "/box/dir/more"), "more");
        expect_ok("unload", unload());
        settle();
        expect_stock("after the unload", 2000);
        if (!round) must(load());
    }
}

/* ---- what tmpfs frees with an inode ---- */
#define TEXT_OF_LINK "/system/etc/hosts"
/* the text of a link on ext4 is a part of its inode */
static void boot_link(void)
{
    boot_tmpfs(FS_EXT4);
    make_link("/data/mod/link", TEXT_OF_LINK);
    make_link("/data/mod/dir/link", TEXT_OF_LINK);
}
static void expect_link(const char *path)
{
    expect_str(text("%s, the link", path), look(2000, path), "link to " TEXT_OF_LINK);
    expect_str(text("%s, what it leads to", path), cat(2000, path), "stock hosts");
}
static void memory_goes(void) { drop_caches(); settle(); }
CASE(link_deleted, "tmpfs: a link rule is deleted: the text of the link stays with the module's link")
{
    boot_link();
    expect_int("add", rule("/box/link", "/data/mod/link"), 0);
    expect_link("/box/link");
    expect_int("delete", rule_del("/box/link"), 0);
    expect_str("after the delete", look(2000, "/box/link"), "ENOENT");
    memory_goes();
    expect_link("/data/mod/link");
}
CASE(link_pressure, "tmpfs: an injected link goes with the caches and comes again, more than once")
{
    boot_link();
    must(rule("/box/link", "/data/mod/link"));
    for (int round = 0; round < 3; round++) {
        expect_link("/box/link");
        memory_goes();
    }
    expect_link("/data/mod/link");
}
CASE(link_in_folder, "tmpfs: a link in an injected folder goes with the caches: its text stays with the module's link")
{
    boot_link();
    must(rule("/box/dir", "/data/mod/dir"));
    expect_link("/box/dir/link");
    memory_goes();
    expect_link("/box/dir/link");
    must(rule_del("/box/dir"));
    memory_goes();
    expect_link("/data/mod/dir/link");
}
CASE(link_unload, "tmpfs: unload with an injected link in the caches: its text stays with the module's link")
{
    boot_link();
    must(rule("/box/link", "/data/mod/link"));
    expect_link("/box/link");
    expect_ok("unload", unload());
    memory_goes();
    expect_link("/data/mod/link");
}
CASE(link_umount, "tmpfs: umount with an injected link in the caches: its text stays with the module's link")
{
    boot();
    make_link("/system/etc/link", TEXT_OF_LINK); /* erofs keeps a text of its own for the inode, too */
    mount_fs(FS_TMPFS, "/crate", 0);
    make_dir("/crate/dir", 0755);
    must(rule("/crate/dir/link", "/system/etc/link"));
    expect_link("/crate/dir/link");
    must(clear_rules());
    settle();
    expect_ok("umount", sys_umount("/crate"));
    memory_goes();
    expect_link("/system/etc/link");
}
CASE(link_elsewhere, "an injected link on ext4 and on f2fs goes with the caches and comes again")
{
    static const int kinds[] = { FS_EXT4, FS_F2FS };
    boot_link();
    for (int k = 0; k < (int)ARRAY_SIZE(kinds); k++) {
        const char *top = text("/disk%d", k), *path = text("%s/link", top);
        mount_fs(kinds[k], top, 0);
        must(rule(path, "/data/mod/link"));
        expect_link(path);
        memory_goes();
        expect_link(path);
        must(rule_del(path));
        expect_str("after the delete", look(2000, path), "ENOENT");
    }
    memory_goes();
    expect_link("/data/mod/link");
}
CASE(own_links, "tmpfs: its own links and folders go with their names, beside a rule")
{
    boot_link();
    must(rule("/box/new", "/data/mod/new"));
    expect_str("the rule works", cat(2000, "/box/new"), "module");
    expect_ok("mkdir", sys_mkdir("/box/own", 0755));
    expect_ok("symlink", sys_symlink(TEXT_OF_LINK, "/box/own/link"));
    memory_goes();
    expect_link("/box/own/link");
    expect_ok("delete the link", sys_unlink("/box/own/link"));
    expect_ok("delete the folder", sys_rmdir("/box/own"));
    memory_goes();
    expect_str("they are gone", ls(2000, "/box"), "config new other");
}
/* a walk in RCU mode may stand in a folder whose inode is let go of at the same moment */
struct walker { struct inode *dir; int may; };
static void stand_in(void *p)
{
    struct walker *w = p;
    rcu_read_lock();
    point("in the folder");
    w->may = inode_permission(NS w->dir, MAY_EXEC | MAY_NOT_BLOCK);
    rcu_read_unlock();
}
static void walk_and_delete(const char *folder, const char *ruled, const char *real)
{
    struct walker w = { NULL, 1 };
    struct path p;
    struct flow *f;
    must(rule(ruled, real));
    must(kern_path(folder, 0, &p));
    w.dir = p.dentry->d_inode;
    f = start_until("in the folder", 2000, stand_in, &w);
    must(rule_del(ruled));
    path_put(&p);
    drop_caches();
    finish(f);
    expect_str(text("the walk in %s", folder), error_name(w.may), "ok");
    memory_goes();
    expect_str("afterwards", look(2000, folder), "ENOENT");
}
CASE(walk_and_evict, "tmpfs: a path walk that stands in an injected folder while it goes may still pass")
{
    boot_tmpfs(FS_F2FS);
    make_file("/data/mod/dir/more", "more");
    walk_and_delete("/box/dir", "/box/dir", "/data/mod/dir");
    walk_and_delete("/box/made", "/box/made/file", "/data/mod/new");
}
