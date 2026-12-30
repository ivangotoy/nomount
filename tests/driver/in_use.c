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
