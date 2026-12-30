/*
 * The driver built into the kernel (CONFIG_NOMOUNT=y): without MODULE, where THIS_MODULE is NULL. It has to build without a
 * warning, a function that nobody calls on one kernel line included, and a rule and an open file work as in the module.
 */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "base.h"
#undef MODULE
#undef THIS_MODULE
#define THIS_MODULE ((struct module *)0)
#include "vfs.h"
#include "walk.h"
#pragma GCC diagnostic pop
#include "nomount.c"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "fs.h"
#include "calls.h"
#include "case.h"
#pragma GCC diagnostic pop

CASE(rules, "built into the kernel: builds without a warning; a file and a folder with a rule, opened, reopened from inside and left again")
{
    struct task_struct *was;
    struct file *f;
    stays_loaded = true; /* nothing unloads it */
    boot();
    make_file("/data/mod/hosts", "module");
    make_file("/data/mod/dir/sub/one", "1");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    must(rule("/system/etc/folder", "/data/mod/dir"));
    expect_str("the file", cat(10001, "/system/etc/hosts"), "module");
    was = as(10001);
    must(sys_chdir("/system/etc/folder/sub"));
    for (int i = 0; i < 2; i++) expect_str("the folder the program stands in", ls(10001, "."), "one");
    f = sys_open(".", O_RDONLY | O_DIRECTORY, 0);
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    expect_str("its path", file_path(f), "/system/etc/folder/sub");
    sys_close(f);
    must(sys_chdir("/"));
    current = was;
    must(clear_all());
    settle();
    expect_str("without rules", cat(10001, "/system/etc/hosts"), "stock hosts");
}
