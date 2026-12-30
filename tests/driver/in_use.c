/*
 * What others hold while rules come and go: rmmod with a process inside the driver, and a mount of another tool on the name of
 * a rule.
 */
#include "kernel.h"

static void hosts(void)
{
    boot();
    make_file("/data/mod/hosts", "module"); make_file("/data/mod/hosts2", "module 2"); make_file("/data/tool/hosts", "tool");
}
CASE(rmmod_unused, "rmmod of a driver that never had a rule, also with an excluded app: it goes, and can be loaded again")
{
    boot();
    must(uid_exclude(10256));
    expect_ok("rmmod", rmmod());
    must(load());
    expect_ok("rmmod after the reload", rmmod());
}
CASE(rmmod_refused, "rmmod once a rule was used: refused, also when the rule is gone, and the rules go on working")
{
    hosts();
    expect_error("a rule that cannot be", rule("/system/etc/hosts", "/data/mod/none"), ENOENT);
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    expect_str("rmmod", error_name(rmmod()), "EAGAIN");
    expect_str("the rule works", cat(10001, "/system/etc/hosts"), "module");
    must(rule_hide("/system/etc/passwd"));
    must(rule_del("/system/etc/hosts")); must(rule_del("/system/etc/passwd"));
    expect_str("rmmod without a rule left", error_name(rmmod()), "EAGAIN");
    expect_str("stock", cat(10001, "/system/etc/hosts"), "stock hosts");
    expect_int("one use count for all rules", this_module.refs, 1);
}
CASE(rmmod_hide_only, "the same when the only rule hides a name")
{
    boot();
    must(rule_hide("/system/etc/passwd"));
    expect_str("rmmod", error_name(rmmod()), "EAGAIN");
}

/* the tool mounted its file first, then the rule comes */
CASE(mount_first, "a rule on a name with a bind mount of another tool: the mount stays and wins, the rule holds when it is taken off")
{
    hosts();
    bind_mount("/data/tool/hosts", "/system/etc/hosts");
    expect_str("before", cat(10001, "/system/etc/hosts"), "tool");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    for (int i = 0; i < 2; i++) {
        expect_str("with the rule", cat(10001, "/system/etc/hosts"), "tool");
        expect_str("the list", ls(10001, "/system/etc"), "hosts passwd");
        settle();
    }
    expect_ok("umount", sys_umount("/system/etc/hosts"));
    expect_str("without the mount", cat(10001, "/system/etc/hosts"), "module");
    must(rule_del("/system/etc/hosts"));
    expect_str("without the rule", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(mount_outlives_rule, "the rule is deleted while the mount is there: the mount stays; a rule that hides the name hides it with the mount")
{
    for (int hide = 0; hide < 2; hide++) {
        if (!hide) { hosts(); bind_mount("/data/tool/hosts", "/system/etc/hosts"); }
        must(hide ? rule_hide("/system/etc/hosts") : rule("/system/etc/hosts", "/data/mod/hosts"));
        expect_str("with the rule", cat(10001, "/system/etc/hosts"), hide ? "ENOENT" : "tool");
        must(rule_del("/system/etc/hosts"));
        expect_str("without it", cat(10001, "/system/etc/hosts"), "tool");
    }
    expect_ok("umount", sys_umount("/system/etc/hosts"));
    expect_str("stock", cat(10001, "/system/etc/hosts"), "stock hosts");
}
/* the rule first, then the tool mounts over it */
CASE(mount_on_rule, "a mount on the file of a rule stays: when the rule changes or goes, and when an excluded app looks")
{
    hosts();
    must(rule("/system/etc/hosts", "/data/mod/hosts")); must(uid_exclude(10256));
    expect_str("the rule", cat(10001, "/system/etc/hosts"), "module");
    bind_mount("/data/tool/hosts", "/system/etc/hosts");
    expect_str("the excluded app", cat(10256, "/system/etc/hosts"), "tool");
    expect_str("the others", cat(10001, "/system/etc/hosts"), "tool");
    must(rule("/system/etc/hosts", "/data/mod/hosts2"));
    expect_str("another file in the rule", cat(10001, "/system/etc/hosts"), "tool");
    must(rule_del("/system/etc/hosts"));
    expect_str("no rule", cat(10001, "/system/etc/hosts"), "tool");
    expect_ok("umount", sys_umount("/system/etc/hosts"));
    expect_str("stock", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(mount_hidden_for_one, "a name with a mount is hidden from one app only: the others keep the mount")
{
    hosts();
    bind_mount("/data/tool/hosts", "/system/etc/hosts");
    must(rule_for("/system/etc/hosts", NULL, HIDE, ONLY(10123)));
    for (int i = 0; i < 2; i++) {
        expect_str("the one", cat(10123, "/system/etc/hosts"), "ENOENT");
        expect_str("the others", cat(10001, "/system/etc/hosts"), "tool");
    }
}
CASE(folder_mount_hidden, "a folder that is a mount point can be hidden from one app, as before")
{
    boot();
    mount_fs(FS_EXT4, "/disk", 0); make_file("/disk/a", "disk"); make_file("/data/B/b", "B");
    must(rule_for("/disk", NULL, HIDE, ONLY(10123)));
    expect_str("hidden from the one", look(10123, "/disk"), "ENOENT");
}
CASE(folder_mount_replaced, "the same for a replaced folder")
{
    boot();
    mount_fs(FS_EXT4, "/disk", 0); make_file("/disk/a", "disk"); make_file("/data/B/b", "B");
    must(rule_replace("/disk", "/data/B")); must(rule("/disk/b", "/data/B/b"));
    expect_str("replaced", ls(10001, "/disk"), "b");
}
CASE(mount_fuse_listed, "the same on FUSE, where a listing goes over the cached names")
{
    boot();
    mount_fs(FS_FUSE, "/storage", 0);
    make_file("/storage/dir/a", "stock"); make_file("/data/mod/a", "module"); make_file("/data/tool/a", "tool");
    bind_mount("/data/tool/a", "/storage/dir/a");
    must(rule("/storage/dir/a", "/data/mod/a"));
    for (int i = 0; i < 2; i++) {
        expect_str("the list", ls(10001, "/storage/dir"), "a");
        expect_str("the file", cat(10001, "/storage/dir/a"), "tool");
    }
    expect_ok("umount", sys_umount("/storage/dir/a"));
    expect_str("without the mount", cat(10001, "/storage/dir/a"), "module");
}
