/* what nm module unload builds on: the list names the real path that a rule has now, and a delete takes one rule by its
 * path and its scope, both as they stand in the list */
#include "kernel.h"

#define LISTED "/system/etc/hosts -> /data/adb/modules/a/hosts"

static void two_modules(void)
{
    boot();
    make_file("/data/adb/modules/a/hosts", "a");
    make_file("/data/adb/modules/b/hosts", "b");
    must(rule("/system/etc/hosts", "/data/adb/modules/a/hosts"));
}
CASE(file_deleted, "the list names a real file that was deleted with \" (deleted)\" until there is a new one, its rule is deleted by its path")
{
    two_modules();
    must(sys_unlink("/data/adb/modules/a/hosts"));
    expect_str("the list", rules(), LISTED " (deleted)");
    make_file("/data/adb/modules/a/other", "a new file of the module");
    must(sys_rename("/data/adb/modules/a/other", "/data/adb/modules/a/hosts"));
    expect_str("the list with a new file of that name", rules(), LISTED);
    expect_str("which is the one that is shown", cat(10001, "/system/etc/hosts"), "a new file of the module");
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    expect_str("the list after it", rules(), "");
    expect_str("the file", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(file_renamed, "the list names a renamed real file by its new name, a name that ends in \" (deleted)\" as it is")
{
    two_modules();
    must(sys_rename("/data/adb/modules/a/hosts", "/data/adb/modules/a/new name"));
    expect_str("the list", rules(), "/system/etc/hosts -> /data/adb/modules/a/new name");
    must(sys_rename("/data/adb/modules/a/new name", "/data/adb/modules/a/hosts (deleted)"));
    expect_str("the list", rules(), LISTED " (deleted)");
    must(sys_unlink("/data/adb/modules/a/hosts (deleted)"));
    expect_str("the list after its delete", rules(), LISTED " (deleted) (deleted)");
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    expect_str("the file", cat(10001, "/system/etc/hosts"), "stock hosts");
}
CASE(folder_moved, "the list follows a module's folder that is moved away, a new folder in its place changes nothing")
{
    two_modules();
    make_dir("/data/adb/ksu/hot_install_trash", 0700);
    make_file("/data/adb/modules_update/a/hosts", "the update");
    must(sys_rename("/data/adb/modules/a", "/data/adb/ksu/hot_install_trash/a.1700000000000000000"));
    must(sys_rename("/data/adb/modules_update/a", "/data/adb/modules/a"));
    expect_str("the list", rules(), "/system/etc/hosts -> /data/adb/ksu/hot_install_trash/a.1700000000000000000/hosts");
    expect_str("the file", cat(10001, "/system/etc/hosts"), "a");
    must(rule("/system/etc/hosts", "/data/adb/modules/a/hosts"));
    expect_str("the list after the load of the update", rules(), LISTED);
    expect_str("the file", cat(10001, "/system/etc/hosts"), "the update");
}
CASE(second_module, "the rule of a second module for the same path takes the place of the first one, its delete brings the stock file")
{
    two_modules();
    must(rule("/system/etc/hosts", "/data/adb/modules/b/hosts"));
    expect_str("the list", rules(), "/system/etc/hosts -> /data/adb/modules/b/hosts");
    expect_int("delete", rule_del("/system/etc/hosts"), 0);
    expect_str("the list after it", rules(), "");
    expect_str("the file", cat(10001, "/system/etc/hosts"), "stock hosts");
    must(rule_hide("/system/etc/hosts"));
    must(rule("/system/etc/hosts", "/data/adb/modules/b/hosts"));
    expect_str("the list, a hidden path before it", rules(), "/system/etc/hosts -> /data/adb/modules/b/hosts");
}
CASE(link_file, "the list names a link of a module by the link itself, not by the file it leads to")
{
    two_modules();
    make_link("/data/adb/modules/a/link", "/data/adb/modules/b/hosts");
    must(rule("/system/etc/link", "/data/adb/modules/a/link"));
    expect_str("the list", rules(), LISTED "; /system/etc/link -> /data/adb/modules/a/link");
    expect_str("the file", cat(10001, "/system/etc/link"), "b");
    must(sys_unlink("/data/adb/modules/a/link"));
    expect_str("the list without the link", rules(), LISTED "; /system/etc/link -> /data/adb/modules/a/link (deleted)");
}
CASE(own_scope, "a delete with the scope of the list takes that rule alone, with any other scope none")
{
    const char *path = "/system/etc/hosts", *global = LISTED;
    const struct who part = { 20000, 29999, 20006, 20005 }, part_listed = { 20000, 29999, 20005, 20006 };
    const char *some = "/system/etc/hosts -> /data/adb/modules/b/hosts uids 20000-29999 not 20005-20006";
    two_modules();
    must(rule_for(path, "/data/adb/modules/b/hosts", 0, ONLY(10001)));
    must(rule_for(path, "/data/adb/modules/b/hosts", 0, part));
    expect_str("the list", rules(), text("%s; /system/etc/hosts -> /data/adb/modules/b/hosts uid 10001; %s", global, some));
    expect_int("another uid", rule_del_for(path, ONLY(10002)), 0);
    expect_int("the range without what it leaves out", rule_del_for(path, UIDS(20000, 29999)), 0);
    expect_int("one uid less", rule_del_for(path, (struct who){ 20000, 29998, 20005, 20006 }), 0);
    expect_str("the list after them", rules(), text("%s; /system/etc/hosts -> /data/adb/modules/b/hosts uid 10001; %s", global, some));
    expect_int("the uid", rule_del_for(path, ONLY(10001)), 0);
    expect_int("the range as listed", rule_del_for(path, part_listed), 0);
    expect_str("the list", rules(), global);
    expect_int("the global rule", rule_del(path), 0);
    expect_str("the list at the end", rules(), "");
}
CASE(nested_known, "a replaced folder that had a rule before the one above it is given back with that one, in whichever order they go")
{
    const char *outer = "/system/app/Clock", *inner = "/system/app/Clock/lib";
    boot();
    make_file("/system/app/Clock/lib/stock", "stock");
    make_file("/data/adb/modules/a/lib/one", "one");
    make_file("/data/adb/modules/b/Clock/lib/two", "two");
    for (int requests = 1; requests <= 2; requests++) {
        must(rule("/system/app/Clock/lib/one", "/data/adb/modules/a/lib/one"));
        must(rule_replace(outer, "/data/adb/modules/b/Clock"));
        must(rule_replace(inner, "/data/adb/modules/b/Clock/lib"));
        if (requests == 2) expect_int("delete the inner one first", rule_del(inner), 0);
        request_begin(NM_CMD_DEL_RULE);
        put_del(outer, EVERYBODY);
        if (requests == 2) { expect_int("delete the outer one", request_send(), 0); request_begin(NM_CMD_DEL_RULE); }
        put_del(inner, EVERYBODY);
        expect_int("delete the inner one after it", request_send(), 0);
        expect_str("the list", rules(), "/system/app/Clock/lib/one -> /data/adb/modules/a/lib/one");
        expect_str("the inner folder", ls(10001, inner), "one stock");
        clear_rules();
    }
}
/* the rules of a module with a .replace folder in another one, deleted in the order of the letters */
static void nested(const char *order)
{
    boot();
    make_file("/system/app/Clock/lib/stock", "stock");
    make_file("/data/adb/modules/a/Clock/one", "one");
    make_file("/data/adb/modules/a/Clock/lib/two", "two");
    must(rule_replace("/system/app/Clock", "/data/adb/modules/a/Clock"));
    must(rule("/system/app/Clock/one", "/data/adb/modules/a/Clock/one"));
    must(rule_replace("/system/app/Clock/lib", "/data/adb/modules/a/Clock/lib"));
    must(rule("/system/app/Clock/lib/two", "/data/adb/modules/a/Clock/lib/two"));
    expect_str("the folder", ls(10001, "/system/app/Clock"), "lib one");
    expect_str("the one in it", ls(10001, "/system/app/Clock/lib"), "two");
    request_begin(NM_CMD_DEL_RULE);
    for (const char *s = order; *s; s++)
        put_del(*s == 'C' ? "/system/app/Clock" : *s == 'o' ? "/system/app/Clock/one" : *s == 'l' ? "/system/app/Clock/lib" : "/system/app/Clock/lib/two", EVERYBODY);
    expect_int(text("delete %s", order), request_send(), 0);
    expect_str(text("the list after %s", order), rules(), "");
    expect_str(text("the folder after %s", order), ls(10001, "/system/app/Clock"), "Clock.apk lib");
    expect_str(text("the one in it after %s", order), ls(10001, "/system/app/Clock/lib"), "stock");
}
CASE(nested_down, "replaced folders in one another, deleted from the outer one to the files: the stock folders are back") { nested("Colt"); }
CASE(nested_up, "replaced folders in one another, deleted from the files to the outer one: the stock folders are back") { nested("tloC"); }
CASE(nested_files, "replaced folders in one another, deleted files first: the stock folders are back") { nested("toCl"); }
CASE(nested_mixed, "replaced folders in one another, deleted out of order: the stock folders are back") { nested("lCto"); }
