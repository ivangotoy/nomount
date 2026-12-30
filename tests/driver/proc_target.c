/*
 * Rules for a path below /proc, where a stock name stays in the dentry cache as long as its entry exists: who may not see
 * the rule must not leave the stock file there for the others. And the other pseudo filesystems, as they are.
 */
#include "kernel.h"

static void boot_proc(void)
{
    boot();
    mount_fs(FS_PROC, "/proc", 0);
    make_file("/proc/version", "stock");
    make_file("/proc/cmdline", "stock cmdline");
    make_file("/proc/driver/info", "stock info");
    make_file("/data/mod/new", "module");
}
static void excluded_looks(const char *path, uid_t uid)
{
    expect_str(text("%s before", path), cat(2000, path), "module");
    expect_str(text("%s for uid %d", path, (int)uid), look(uid, path), "file");
    expect_str(text("%s for the others after that", path), cat(2000, path), "module");
    expect_str(text("%s for uid 0", path), cat(0, path), "module");
}
CASE(excluded_uid, "/proc: a rule holds for the others after an excluded uid has looked at the file")
{
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    excluded_looks("/proc/version", 10001);
    expect_str("the excluded uid reads", cat(10001, "/proc/version"), "stock");
    expect_str("another uid reads", cat(2000, "/proc/version"), "module");
    expect_str("the excluded uid once more", cat(10001, "/proc/version"), "stock");
}
CASE(excluded_isolated, "/proc: a rule holds for the others after an isolated process has looked at the file")
{
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(exclude_isolated(1));
    excluded_looks("/proc/version", 99001);
}
CASE(excluded_subfolder, "/proc: a rule in a folder below /proc holds after an excluded uid has looked at the file")
{
    boot_proc();
    must(rule("/proc/driver/info", "/data/mod/new"));
    must(uid_exclude(10001));
    excluded_looks("/proc/driver/info", 10001);
}
CASE(excluded_hidden, "/proc: a whiteout holds for the others after an excluded uid has looked at the file")
{
    boot_proc();
    must(rule_hide("/proc/version"));
    must(uid_exclude(10001));
    expect_str("before", cat(2000, "/proc/version"), "ENOENT");
    expect_str("the excluded uid", cat(10001, "/proc/version"), "stock");
    expect_str("the others after that", cat(2000, "/proc/version"), "ENOENT");
}
CASE(one_uid, "/proc: a rule for one uid holds after a uid without it has looked at the file")
{
    boot_proc();
    must(rule_for("/proc/version", "/data/mod/new", 0, ONLY(10001)));
    must(rule_for("/proc/cmdline", "/data/mod/new", 0, ALL_BUT(10002, 10003)));
    expect_str("a uid without the rule", cat(2000, "/proc/version"), "stock");
    expect_str("the uid of the rule", cat(10001, "/proc/version"), "module");
    expect_str("the uid that is left out", cat(10002, "/proc/cmdline"), "stock cmdline");
    expect_str("a uid of the rule", cat(10004, "/proc/cmdline"), "module");
}
static void read_excluded(void *out) { *(const char **)out = cat(10001, "/proc/version"); }
CASE(same_moment, "/proc: an excluded uid and another one look the file up at the same moment")
{
    const char *came = NULL;
    struct flow *f;
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    f = start_until("d_splice_alias", 10001, read_excluded, &came);
    expect_str("the other one", cat(2000, "/proc/version"), "module");
    finish(f);
    expect_str("the excluded uid", came, "stock");
    expect_str("the other one again", cat(2000, "/proc/version"), "module");
}

/* ---- what stays ---- */
CASE(rule_and_delete, "/proc: a rule on a file, a new name and a whiteout, their listing and delete")
{
    const char *stock;
    boot_proc();
    stock = ls(2000, "/proc");
    must(uid_exclude(10001));
    expect_str("a stock file in the caches", cat(2000, "/proc/version"), "stock");
    expect_int("a file", rule("/proc/version", "/data/mod/new"), 0);
    expect_int("a new name", rule("/proc/new", "/data/mod/new"), 0);
    expect_int("a whiteout", rule_hide("/proc/cmdline"), 0);
    expect_str("the file", cat(2000, "/proc/version"), "module");
    expect_str("the new name", cat(2000, "/proc/new"), "module");
    expect_str("the hidden name", cat(2000, "/proc/cmdline"), "ENOENT");
    expect_str("listing", ls(2000, "/proc"), "driver new version");
    expect_str("the excluded uid: listing", ls(10001, "/proc"), stock);
    expect_str("the excluded uid: the new name", look(10001, "/proc/new"), "ENOENT");
    expect_str("the new name after that", cat(2000, "/proc/new"), "module");
    expect_str("a file without a rule", cat(2000, "/proc/driver/info"), "stock info");
    expect_str("the same for the excluded uid", cat(10001, "/proc/driver/info"), "stock info");
    must(rule_del("/proc/version"));
    must(rule_del("/proc/new"));
    must(rule_del("/proc/cmdline"));
    expect_str("after the delete", cat(2000, "/proc/version"), "stock");
    expect_str("after the delete", cat(2000, "/proc/cmdline"), "stock cmdline");
    expect_str("after the delete", ls(2000, "/proc"), stock);
}
CASE(included_again, "/proc: a uid that is no longer excluded sees the rule once the caches are gone")
{
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    expect_str("excluded", cat(10001, "/proc/version"), "stock");
    must(uid_include(10001));
    drop_caches();
    expect_str("no longer", cat(10001, "/proc/version"), "module");
}
CASE(entry_goes, "/proc: an entry that its owner takes away is gone for an excluded uid that had looked at it")
{
    struct node *n, *dir;
    boot_proc();
    must(rule("/proc/driver/info", "/data/mod/new"));
    must(uid_exclude(10001));
    expect_str("the excluded uid", cat(10001, "/proc/driver/info"), "stock info");
    /* remove_proc_entry() */
    n = disk_node("/proc/driver/info");
    dir = disk_node("/proc/driver");
    n->nlink = 0;
    remove_entry(dir, find_entry(dir, "info", 4));
    expect_str("afterwards", look(10001, "/proc/driver/info"), "ENOENT");
    must(rule_del("/proc/driver/info"));
    expect_str("without the rule", look(2000, "/proc/driver/info"), "ENOENT");
}
CASE(open_and_unload, "/proc: an excluded uid keeps the stock file open while the rule is deleted and the driver unloaded")
{
    struct file *f;
    char buf[16] = "";
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    as(10001);
    f = sys_open("/proc/version", O_RDONLY, 0);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_int("read", sys_read(f, buf, 2), 2);
    as(0);
    expect_int("delete", rule_del("/proc/version"), 0);
    expect_ok("unload", unload());
    settle();
    as(10001);
    expect_int("read on", sys_read(f, buf + 2, 8), 3);
    expect_str("the text", buf, "stock");
    sys_close(f);
    as(0);
    expect_str("afterwards", cat(2000, "/proc/version"), "stock");
}
CASE(open_path, "/proc: the path of a stock file that an excluded uid has open is the plain one, as without the driver")
{
    struct file *f;
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    as(10001);
    f = sys_open("/proc/version", O_RDONLY, 0);
    must(IS_ERR(f) ? PTR_ERR(f) : 0);
    expect_str("the path", file_path(f), "/proc/version");
    sys_close(f);
    as(0);
}
CASE(delete_in_lookup, "/proc: a rule is deleted while an excluded uid looks the file up")
{
    const char *came = NULL;
    struct flow *f;
    boot_proc();
    must(rule("/proc/version", "/data/mod/new"));
    must(uid_exclude(10001));
    f = start_until("d_splice_alias", 10001, read_excluded, &came);
    expect_int("delete", rule_del("/proc/version"), 0);
    settle();
    finish(f);
    expect_str("the excluded uid", came, "stock");
    expect_str("another uid", cat(2000, "/proc/version"), "stock");
}
/* the third look gave the stock file for as long as the excluded uid's entry was not checked again: the accident that
 * kernfs_rules.c is about. Its answer is that of the first look */
CASE(sysfs, "sysfs: a rule on a file answers EOPNOTSUPP, also after an excluded uid has looked at the file, a whiteout hides it")
{
    boot();
    mount_fs(FS_SYSFS, "/sys", 0);
    make_file("/sys/state", "stock");
    make_file("/data/mod/new", "module");
    must(uid_exclude(10001));
    expect_int("add", rule("/sys/state", "/data/mod/new"), 0);
    expect_str("a process", cat(2000, "/sys/state"), "EOPNOTSUPP");
    expect_str("the excluded uid", cat(10001, "/sys/state"), "stock");
    expect_str("a process after that", cat(2000, "/sys/state"), "EOPNOTSUPP");
    expect_int("a whiteout", rule_hide("/sys/state"), 0);
    expect_str("hidden", cat(2000, "/sys/state"), "ENOENT");
    expect_int("delete", rule_del("/sys/state"), 0);
    expect_str("after the delete", cat(2000, "/sys/state"), "stock");
}
/* they keep their names as a tmpfs does; the driver knows them by the number of the filesystem */
CASE(pseudo, "selinuxfs takes a rule on a stock file, debugfs and bpffs answer EOPNOTSUPP at the lookup")
{
    static const struct { unsigned long magic; const char *top, *want; } all[] = {
        { SELINUX_MAGIC, "/selinux", "module" }, { DEBUGFS_MAGIC, "/debug", "EOPNOTSUPP" }, { BPF_FS_MAGIC, "/bpf", "EOPNOTSUPP" } };
    boot();
    make_file("/data/mod/new", "module");
    for (int i = 0; i < (int)ARRAY_SIZE(all); i++) {
        const char *path = text("%s/file", all[i].top);
        mount_fs(FS_TMPFS, all[i].top, 0)->s_magic = all[i].magic;
        make_file(path, "stock");
        make_file(text("%s/other", all[i].top), "other");
        expect_int(text("add %s", path), rule(path, "/data/mod/new"), 0);
        expect_str(path, cat(2000, path), all[i].want);
        expect_str("its neighbour", cat(2000, text("%s/other", all[i].top)), "other");
        expect_int(text("delete %s", path), rule_del(path), 0);
    }
    expect_str("the list", rules(), "");
}
