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

/* two folder rules to one real folder: a subfolder without a rule of its own is there twice, each open one keeps its path */
CASE(shared_subfolder, "two rules to one real folder: an open subfolder of the one keeps its path when the other is used")
{
    struct file *one, *two;
    boot();
    make_file("/data/mod/dir/sub/deep/file", "module");
    must(rule("/system/etc/one", "/data/mod/dir"));
    must(rule("/system/etc/two", "/data/mod/dir"));
    as(10001);
    one = sys_open("/system/etc/one/sub/deep", O_RDONLY | O_DIRECTORY, 0);
    if (IS_ERR(one)) case_error("open: %s", error_name(PTR_ERR(one)));
    two = sys_open("/system/etc/two/sub/deep", O_RDONLY | O_DIRECTORY, 0);
    if (IS_ERR(two)) case_error("open: %s", error_name(PTR_ERR(two)));
    expect_str("the first", file_path(one), "/system/etc/one/sub/deep");
    expect_str("the second", file_path(two), "/system/etc/two/sub/deep");
    expect_str("a file below the first", cat(10001, "/system/etc/one/sub/deep/file"), "module");
    expect_str("a file below the second", cat(10001, "/system/etc/two/sub/deep/file"), "module");
    expect_str("the first, afterwards", file_path(one), "/system/etc/one/sub/deep");
    sys_close(one);
    sys_close(two);
}
CASE(shared_subfolder_no_memory, "a subfolder of a folder rule without memory: ENOMEM or right, and right again afterwards")
{
    boot();
    make_file("/data/mod/dir/sub/file", "module");
    must(rule("/system/etc/one", "/data/mod/dir"));
    for (int n = 1; n < 12; n++) {
        const char *came;
        drop_caches();
        fail_alloc_at = n;
        came = cat(10001, "/system/etc/one/sub/file");
        fail_alloc_at = 0;
        if (strcmp(came, "ENOMEM")) expect_str(text("without allocation %d", n), came, "module");
        expect_str("afterwards", cat(10001, "/system/etc/one/sub/file"), "module");
    }
}

/* an open subfolder without a rule of its own gets its place back at the next lookup after its name was dropped */
static struct file *open_folder(const char *path)
{
    struct file *f = sys_open(path, O_RDONLY | O_DIRECTORY, 0);
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    expect_str("the open folder", file_path(f), path);
    return f;
}
static struct file *subfolder(void)
{
    boot();
    make_file("/data/mod/dir/sub/deep/file", "module"); make_file("/data/other/dir/file", "other"); make_file("/data/tool/file", "tool");
    must(rule("/system/etc/one", "/data/mod/dir"));
    as(10001);
    return open_folder("/system/etc/one/sub");
}
static void subfolder_is_back(struct file *f)
{
    expect_str("the file of the module", cat(10001, "/system/etc/one/sub/deep/file"), "module");
    expect_str("the open folder, afterwards", file_path(f), "/system/etc/one/sub");
    sys_close(f);
}
CASE(subfolder_rule_goes, "an open subfolder of a replaced folder keeps its path when a rule for it comes and goes")
{
    struct file *f = subfolder();
    must(rule("/system/etc/one/sub", "/data/other/dir"));
    expect_str("the rule", cat(10001, "/system/etc/one/sub/file"), "other");
    must(rule_del("/system/etc/one/sub"));
    subfolder_is_back(f);
}
CASE(subfolder_hidden, "the same when it is hidden for a while")
{
    struct file *f = subfolder();
    must(rule_hide("/system/etc/one/sub"));
    expect_str("hidden", cat(10001, "/system/etc/one/sub/deep/file"), "ENOENT");
    must(rule_del("/system/etc/one/sub"));
    subfolder_is_back(f);
}
CASE(subfolder_turns, "the same when an app with a rule of its own for it and another app take turns, with a folder below open too")
{
    struct file *f = subfolder(), *deep = open_folder("/system/etc/one/sub/deep");
    must(rule_for("/system/etc/one/sub", "/data/other/dir", 0, ONLY(10002)));
    for (int i = 0; i < 2; i++) {
        expect_str("the app with the rule", cat(10002, "/system/etc/one/sub/file"), "other");
        expect_str("the other app", cat(10001, "/system/etc/one/sub/deep/file"), "module");
    }
    expect_str("the folder below", file_path(deep), "/system/etc/one/sub/deep");
    sys_close(deep);
    subfolder_is_back(f);
}

/* a mount of another tool below such a subfolder */
static struct file *mount_below(void)
{
    struct file *f = subfolder();
    struct path tool;
    must(path_lookup("/data/tool", LOOKUP_FOLLOW, NULL, &tool));
    attach_mount(tool.mnt->mnt_sb, tool.dentry, "/system/etc/one/sub/deep");
    path_put(&tool);
    expect_str("the mount", cat(10001, "/system/etc/one/sub/deep/file"), "tool");
    return f;
}
static void mount_stays(struct file *f)
{
    expect_str("the mount, afterwards", cat(10001, "/system/etc/one/sub/deep/file"), "tool");
    expect_ok("umount", sys_umount("/system/etc/one/sub/deep"));
    subfolder_is_back(f);
}
CASE(subfolder_mount_turns, "a mount below a subfolder of a replaced folder stays when an app with a rule for the subfolder looks")
{
    struct file *f = mount_below();
    must(rule_for("/system/etc/one/sub", "/data/other/dir", 0, ONLY(10002)));
    expect_str("the app with the rule", cat(10002, "/system/etc/one/sub/file"), "other");
    mount_stays(f);
}
CASE(subfolder_mount_rule_again, "the same when the rule of the replaced folder is deleted and added again")
{
    struct file *f = mount_below();
    must(rule_del("/system/etc/one"));
    expect_str("without the rule", cat(10001, "/system/etc/one/sub/deep/file"), "ENOENT");
    must(rule("/system/etc/one", "/data/mod/dir"));
    mount_stays(f);
}
CASE(subfolder_mount_chmod, "the same after a chmod of the real folder of the rule")
{
    struct file *f = mount_below();
    as(0); must(sys_chmod("/data/mod/dir", 0711)); as(10001);
    mount_stays(f);
}
