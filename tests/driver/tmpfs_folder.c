/*
 * Injected folders on the tmpfs of kernel 6.12: the tree with the names of a folder, which goes with the inode, shares its
 * memory with two lists of a file there (6.6 has the tree in a place of its own). An injected folder has no tree.
 */
#ifndef LINUX_VERSION_CODE
#define LINUX_VERSION_CODE KERNEL_VERSION(6, 12, 0)
#endif
#include "kernel.h"

static void boot_box(void)
{
    boot();
    mount_fs(FS_TMPFS, "/box", 0);
    make_file("/box/stock", "stock");
    make_file("/data/mod/new", "module");
    make_file("/data/mod/dir/more", "more");
    make_file("/data/mod/dir/sub/deep", "deep");
}
static void memory_goes(void) { drop_caches(); settle(); }

CASE(module_folder, "tmpfs of 6.12: an injected folder and the folders in it go when the rule is deleted")
{
    boot_box();
    expect_int("add", rule("/box/dir", "/data/mod/dir"), 0);
    expect_str("listing", ls(2000, "/box"), "dir stock");
    expect_str("the folder in it", ls(2000, "/box/dir/sub"), "deep");
    expect_str("a file", cat(2000, "/box/dir/sub/deep"), "deep");
    expect_int("delete", rule_del("/box/dir"), 0);
    memory_goes();
    expect_str("after the delete", ls(2000, "/box"), "stock");
    expect_str("the module's folder", ls(2000, "/data/mod/dir"), "more sub");
}
CASE(made_folder, "tmpfs of 6.12: a folder that the driver made for a rule goes when the rule is deleted")
{
    boot_box();
    expect_int("add", rule("/box/made/by/driver", "/data/mod/new"), 0);
    expect_str("listing", ls(2000, "/box/made"), "by");
    expect_str("the file", cat(2000, "/box/made/by/driver"), "module");
    expect_int("delete", rule_del("/box/made/by/driver"), 0);
    memory_goes();
    expect_str("after the delete", ls(2000, "/box"), "stock");
}
CASE(folder_pressure, "tmpfs of 6.12: injected folders go with the caches and come again")
{
    boot_box();
    must(rule("/box/dir", "/data/mod/dir"));
    must(rule("/box/made/by/driver", "/data/mod/new"));
    for (int round = 0; round < 3; round++) {
        expect_str("the module's folder", cat(2000, "/box/dir/sub/deep"), "deep");
        expect_str("the made folder", cat(2000, "/box/made/by/driver"), "module");
        memory_goes();
    }
}
CASE(folder_unload, "tmpfs of 6.12: unload with injected folders in the caches")
{
    boot_box();
    must(rule("/box/dir", "/data/mod/dir"));
    must(rule("/box/made/by/driver", "/data/mod/new"));
    expect_str("the rules work", cat(2000, "/box/dir/more"), "more");
    expect_str("the rules work", cat(2000, "/box/made/by/driver"), "module");
    expect_ok("unload", unload());
    memory_goes();
    expect_str("after the unload", ls(2000, "/box"), "stock");
}
CASE(new_file, "tmpfs of 6.12: a rule for a new file: listing, change, caches and delete")
{
    boot_box();
    expect_int("add", rule("/box/new", "/data/mod/new"), 0);
    for (int round = 0; round < 2; round++) {
        expect_str("read", cat(2000, "/box/new"), "module");
        expect_str("listing", ls(2000, "/box"), "new stock");
        expect_str("listing with small buffers", ls_with(2000, "/box", 32, false), "new stock");
        memory_goes();
    }
    expect_int("another file for it", rule("/box/new", "/data/mod/dir/more"), 0);
    expect_str("read", cat(2000, "/box/new"), "more");
    expect_int("delete", rule_del("/box/new"), 0);
    memory_goes();
    expect_str("after the delete", ls(2000, "/box"), "stock");
}
CASE(own_folder, "tmpfs of 6.12: its own folder goes with its name, beside a rule in it and after it")
{
    boot_box();
    expect_ok("mkdir", sys_mkdir("/box/own", 0755));
    expect_int("add", rule("/box/own/new", "/data/mod/new"), 0);
    expect_str("listing", ls(2000, "/box/own"), "new");
    expect_int("delete", rule_del("/box/own/new"), 0);
    memory_goes();
    expect_str("the folder", ls(2000, "/box/own"), "");
    expect_ok("rmdir", sys_rmdir("/box/own"));
    memory_goes();
    expect_str("it is gone", ls(2000, "/box"), "stock");
}
CASE(folder_on_f2fs, "6.12: injected folders on f2fs go when the rules are deleted")
{
    boot_box();
    mount_fs(FS_F2FS, "/disk", 0);
    must(rule("/disk/dir", "/data/mod/dir"));
    must(rule("/disk/made/by/driver", "/data/mod/new"));
    expect_str("the module's folder", cat(2000, "/disk/dir/sub/deep"), "deep");
    expect_str("the made folder", cat(2000, "/disk/made/by/driver"), "module");
    must(rule_del("/disk/dir"));
    must(rule_del("/disk/made/by/driver"));
    memory_goes();
    expect_str("after the delete", ls(2000, "/disk"), "");
}
