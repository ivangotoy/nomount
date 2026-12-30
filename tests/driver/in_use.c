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
