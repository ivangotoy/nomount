/* rules on the storage of a phone: FUSE opens and lists on its own, /data/media takes every spelling of a name */
#include "kernel.h"

static void storage(void)
{
    boot();
    mount_fs(FS_FUSE, "/sdcard", 0);
    make_file("/sdcard/hosts", "stock hosts"); make_file("/sdcard/secret", "secret"); make_file("/sdcard/plain", "plain");
    make_file("/sdcard/dir/in", "stock in");
    make_file("/data/m/hosts", "module");
    must(rule("/sdcard/hosts", "/data/m/hosts"));
    must(rule_hide("/sdcard/secret"));
    must(rule("/sdcard/new", "/data/m/hosts"));
    must(rule("/sdcard/dir/in", "/data/m/hosts"));
    must(uid_exclude(10256));
}
static const char *made(uid_t uid, const char *path, int flags)
{
    struct task_struct *old = as(uid);
    struct file *f = sys_open(path, O_RDWR | O_CREAT | flags, 0666);
    const char *res = IS_ERR(f) ? error_name(PTR_ERR(f)) : "ok";
    if (!IS_ERR(f)) sys_close(f);
    current = old;
    return res;
}
static void as_the_rules_say(const char *when)
{
    expect_str(text("%s: redirected", when), cat(10001, "/sdcard/hosts"), "module");
    expect_str(text("%s: hidden", when), cat(10001, "/sdcard/secret"), "ENOENT");
    expect_str(text("%s: added", when), cat(10001, "/sdcard/new"), "module");
    expect_str(text("%s: in a folder", when), cat(10001, "/sdcard/dir/in"), "module");
    expect_str(text("%s: no rule", when), cat(10001, "/sdcard/plain"), "plain");
    expect_str(text("%s: excluded, redirected", when), cat(10256, "/sdcard/hosts"), "stock hosts");
    expect_str(text("%s: excluded, hidden", when), cat(10256, "/sdcard/secret"), "secret");
    expect_str(text("%s: excluded, added", when), cat(10256, "/sdcard/new"), "ENOENT");
}
CASE(fuse_open, "FUSE: the first thing that happens to a path is an open: the rules hold, in turns with an excluded app")
{
    storage();
    for (int i = 0; i < 3; i++) as_the_rules_say(text("round %d", i));
    drop_caches();
    expect_str("excluded first", cat(10256, "/sdcard/hosts"), "stock hosts");
    as_the_rules_say("after it");
}
CASE(fuse_create, "FUSE: open with O_CREAT: a hidden file is not opened, a redirected one is, a new one is made")
{
    storage();
    expect_str("hidden", made(10001, "/sdcard/secret", 0), "ENOENT");
    expect_str("hidden, exclusive", made(10001, "/sdcard/secret", O_EXCL), "ENOENT");
    expect_str("redirected", made(0, "/sdcard/hosts", 0), "ok");
    expect_str("redirected, exclusive", made(0, "/sdcard/hosts", O_EXCL), "EEXIST");
    expect_str("no rule", made(10001, "/sdcard/fresh", O_EXCL), "ok");
    expect_int("it is there", on_disk("/sdcard", "fresh"), 1);
    expect_str("excluded, makes the name of an added file", made(10256, "/sdcard/new", O_EXCL), "ok");
    expect_int("once", on_disk("/sdcard", "new"), 1);
    expect_str("the others keep the rule", cat(10001, "/sdcard/new"), "module");
    expect_str("excluded, hidden", made(10256, "/sdcard/secret", 0), "ok");
    expect_str("still hidden", cat(10001, "/sdcard/secret"), "ENOENT");
}
CASE(fuse_list, "FUSE: listing a folder puts its names into the cache: the rules hold afterwards, whoever listed")
{
    static const uid_t who[] = { 10001, 10256, 0 };
    storage();
    for (int i = 0; i < 3; i++) {
        drop_caches();
        ls(who[i], "/sdcard"); ls(who[i], "/sdcard/dir");
        as_the_rules_say(text("listed by %d", who[i]));
    }
    expect_str("the list", ls(10001, "/sdcard"), "dir hosts new plain");
    expect_str("the list for the excluded app", ls(10256, "/sdcard"), "dir hosts plain secret");
}
CASE(fuse_list_only_redirect, "FUSE: the same in a folder whose one rule does not change the list")
{
    storage();
    must(rule_del("/sdcard/secret")); must(rule_del("/sdcard/new"));
    drop_caches();
    ls(10001, "/sdcard");
    expect_str("redirected", cat(10001, "/sdcard/hosts"), "module");
    must(rule_del("/sdcard/hosts"));
    ls(10001, "/sdcard");
    expect_str("stock again", cat(10001, "/sdcard/hosts"), "stock hosts");
}
CASE(fuse_list_no_memory, "FUSE: no memory while the listed names get the check of the rules: still the rules hold")
{
    for (int at = 1; at < 6; at++) {
        if (at == 1) storage();
        drop_caches();
        fail_alloc_at = at;
        ls(10001, "/sdcard");
        fail_alloc_at = 0;
        expect_str(text("allocation %d", at), cat(10001, "/sdcard/hosts"), "module");
        expect_str(text("allocation %d, hidden", at), cat(10001, "/sdcard/secret"), "ENOENT");
    }
}
CASE(folded, "a case-insensitive folder: a rule holds for every spelling of its name, in the list too")
{
    boot();
    mount_fs(FS_F2FS, "/data/media", CASEFOLD);
    make_casefold("/data/media/0");
    make_file("/data/media/0/secret.txt", "secret"); make_file("/data/media/0/Other.txt", "other"); make_file("/data/media/0/hosts", "stock");
    make_file("/data/m/hosts", "module");
    must(rule_hide("/data/media/0/secret.txt"));
    must(rule_hide("/data/media/0/other.TXT"));
    must(rule("/data/media/0/hosts", "/data/m/hosts"));
    must(uid_exclude(10256));
    for (int i = 0; i < 2; i++) {
        expect_str("another spelling", cat(0, "/data/media/0/SECRET.txt"), "ENOENT");
        expect_str("its own", cat(0, "/data/media/0/secret.txt"), "ENOENT");
        expect_str("the rule has another spelling", cat(0, "/data/media/0/Other.txt"), "ENOENT");
        expect_str("redirected", cat(0, "/data/media/0/HOSTS"), "module");
        expect_str("redirected, its own", cat(0, "/data/media/0/hosts"), "module");
        expect_str("excluded", cat(10256, "/data/media/0/SECRET.txt"), "secret");
        expect_str("excluded, its own", cat(10256, "/data/media/0/secret.txt"), "secret");
        expect_str("the list", ls(0, "/data/media/0"), "hosts");
        expect_str("the list for the excluded app", ls(10256, "/data/media/0"), "Other.txt hosts secret.txt");
        drop_caches();
    }
}
CASE(folded_not, "beside it a folder that is not case-insensitive: every spelling is a file of its own")
{
    boot();
    mount_fs(FS_F2FS, "/data/media", CASEFOLD);
    make_file("/data/media/x/a", "small"); make_file("/data/media/x/A", "big");
    must(rule_hide("/data/media/x/a"));
    expect_str("the rule", cat(0, "/data/media/x/a"), "ENOENT");
    expect_str("the other file", cat(0, "/data/media/x/A"), "big");
    expect_str("the list", ls(0, "/data/media/x"), "A");
}
CASE(folded_saved, "a case-insensitive folder: the real file is saved with a backup: every spelling shows the new one")
{
    boot();
    mount_fs(FS_F2FS, "/data/media", CASEFOLD);
    make_casefold("/data/media/0");
    make_file("/data/media/0/hosts", "stock"); make_file("/data/m/hosts", "old");
    must(rule("/data/media/0/hosts", "/data/m/hosts"));
    expect_str("before", cat(0, "/data/media/0/HOSTS"), "old");
    must(sys_rename("/data/m/hosts", "/data/m/hosts~"));
    make_file("/data/m/hosts", "new");
    for (int i = 0; i < 2; i++) {
        expect_str("another spelling", cat(0, "/data/media/0/HOSTS"), "new");
        expect_str("its own", cat(0, "/data/media/0/hosts"), "new");
    }
}
static void open_while_listed(bool plain)
{
    storage();
    fuse_plain_readdir = plain;
    struct task_struct *old = as(10001);
    struct file *f = sys_open("/sdcard/hosts", O_RDONLY, 0);
    current = old;
    if (IS_ERR(f)) { must(PTR_ERR(f)); return; }
    for (int i = 0; i < 2; i++) {
        ls(i ? 10256 : 10002, "/sdcard");
        expect_str("the open file", file_path(f), "/sdcard/hosts");
        expect_str("opened again", cat(10001, "/sdcard/hosts"), "module");
    }
    sys_close(f);
}
CASE(fuse_list_open, "FUSE: an app has the redirected file open, another one lists the folder: its path stays without \"(deleted)\"") { open_while_listed(false); }
CASE(fuse_list_open_plain, "the same with a listing that gives names only") { open_while_listed(true); }
CASE(fuse_entry_memory, "FUSE: entries of redirected, new and hidden files come and go: what FUSE keeps for each is freed")
{
    storage();
    make_file("/data/m/new", "new");
    must(rule("/sdcard/added", "/data/m/new")); must(rule_hide("/sdcard/gone"));
    for (int i = 0; i < 3; i++) {
        ls(10001, "/sdcard");
        expect_str("redirected", cat(10001, "/sdcard/hosts"), "module");
        expect_str("new", cat(10001, "/sdcard/added"), "new");
        expect_str("hidden", cat(10001, "/sdcard/gone"), "ENOENT");
        expect_str("the excluded app", cat(10256, "/sdcard/hosts"), "stock hosts");
    }
    must(rule_del("/sdcard/added")); must(rule_del("/sdcard/hosts"));
    expect_str("no rule", cat(10001, "/sdcard/hosts"), "stock hosts");
    drop_caches();
}
static void open_without_memory(int at)
{
    storage();
    fail_alloc_at = at;
    cat(10256, "/sdcard/hosts");
    fail_alloc_at = 0;
    expect_str("another app", cat(10001, "/sdcard/hosts"), "module");
}
CASE(fuse_open_no_memory, "FUSE: an excluded app opens the path first and there is no memory for the driver: the others still get the module's file") { open_without_memory(1); }
CASE(fuse_open_no_memory_later, "FUSE: the same when a later allocation fails") { open_without_memory(2); }
