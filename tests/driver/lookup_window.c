/*
 * The moment in which the entry of an injected file or folder comes into the dentry cache. d_splice_alias() makes it visible, and
 * from there on every other task finds it, while the lookup that made it is still on its way: who may not see the rule has to get
 * the stock state there too, in the cache itself and when it waited for that lookup in d_alloc_parallel().
 */
#include "kernel.h"

#define EXCLUDED 10256
#define OTHER 10001

/* a rule, what everybody asks, and the answers without and with the rule */
struct place { const char *path, *real; u32 flags; const char *(*ask)(uid_t, const char *), *stock, *module; };
static const struct place
    new_file = { "/system/etc/new", "/data/mod/file", 0, cat, "ENOENT", "module" },
    stock_file = { "/system/etc/hosts", "/data/mod/file", 0, cat, "stock hosts", "module" },
    new_link = { "/system/etc/link", "/data/mod/pointer", 0, look, "ENOENT", "link to hosts" },
    new_folder = { "/system/etc/folder", "/data/mod/dir", 0, ls, "ENOENT", "one two" },
    stock_folder = { "/system/app/Clock", "/data/mod/dir", 0, ls, "Clock.apk", "one two" };

struct question { const struct place *p; const char *came; };
static void ask(void *q_)
{
    struct question *q = q_;
    q->came = q->p->ask(current->cred.fsuid.val, q->p->path);
}
static void files(void)
{
    make_file("/data/mod/file", "module");
    make_file("/data/mod/file2", "module 2");
    make_link("/data/mod/pointer", "hosts");
    make_file("/data/mod/dir/one", "1");
    make_file("/data/mod/dir/two", "2");
}
static const char *in_cache(const struct place *p) { return text("%s is in the cache", strrchr(p->path, '/') + 1); }
static void sees(const char *when, const struct place *p, uid_t uid, bool module)
{
    expect_str(text("%s: uid %u asks for %s", when, uid, p->path), p->ask(uid, p->path), module ? p->module : p->stock);
}

/* OTHER looks the name up; as soon as its entry is there, @uid asks for it */
static void in_the_window(const struct place *p, uid_t uid, bool module)
{
    struct question q = { p, NULL };
    struct flow *f = start_until(in_cache(p), OTHER, ask, &q);
    sees("while the entry is new", p, uid, module);
    finish(f);
    expect_str("the lookup itself", q.came, p->module);
    sees("afterwards", p, uid, module);
    sees("afterwards", p, OTHER, true);
    sees("once more", p, uid, module);
}
/* @uid comes while the lookup of OTHER is on its way and waits for it; it goes on as soon as the entry is there */
static void waits_for_it(const struct place *p, uid_t uid, bool module)
{
    struct question first = { p, NULL }, second = { p, NULL };
    struct flow *f = start_until("iget5_locked", OTHER, ask, &first), *g = start(uid, ask, &second);
    if (g->done) case_error("nobody waited");
    f->stop_at = in_cache(p);
    run_flow(f);
    if (f->stop_at) case_error("the entry never came into the cache");
    finish(g);
    expect_str(text("uid %u waited for the lookup of %s", uid, p->path), second.came, module ? p->module : p->stock);
    finish(f);
    expect_str("the lookup itself", first.came, p->module);
    sees("afterwards", p, OTHER, true);
    sees("afterwards", p, uid, module);
}
static void excluded_and(void (*moment)(const struct place *, uid_t, bool), const struct place *p)
{
    boot();
    files();
    must(rule_for(p->path, p->real, p->flags, EVERYBODY));
    must(uid_exclude(EXCLUDED));
    moment(p, EXCLUDED, false);
}

CASE(new_file_seen, "an excluded app opens a name that only a module has, just when another app's lookup made its entry") { excluded_and(in_the_window, &new_file); }
CASE(stock_file_seen, "the same with a replaced stock file") { excluded_and(in_the_window, &stock_file); }
CASE(link_seen, "the same with a symlink of a module") { excluded_and(in_the_window, &new_link); }
CASE(new_folder_seen, "the same with a folder that only a module has") { excluded_and(in_the_window, &new_folder); }
CASE(stock_folder_seen, "the same with a replaced stock folder") { excluded_and(in_the_window, &stock_folder); }
CASE(new_file_waits, "an excluded app that waited for another app's lookup of a name that only a module has") { excluded_and(waits_for_it, &new_file); }
CASE(stock_file_waits, "the same with a replaced stock file") { excluded_and(waits_for_it, &stock_file); }
CASE(stock_folder_waits, "the same with a replaced stock folder") { excluded_and(waits_for_it, &stock_folder); }
CASE(folder_above_seen, "an excluded app looks for the folder that is there only because a module has a file in it, just when its entry is new")
{
    static const struct place above = { "/system/etc/made", NULL, 0, look, "ENOENT", "folder" };
    boot();
    files();
    must(rule("/system/etc/made/file", "/data/mod/file"));
    must(uid_exclude(EXCLUDED));
    in_the_window(&above, EXCLUDED, false);
}
CASE(fuse_seen, "an excluded app opens a file of a module on FUSE just when its entry is new")
{
    static const struct place own = { "/sdcard/new", "/data/mod/file", 0, cat, "ENOENT", "module" },
                              over = { "/sdcard/there", "/data/mod/file", 0, cat, "stock", "module" };
    boot();
    files();
    mount_fs(FS_FUSE, "/sdcard", 0);
    make_file("/sdcard/there", "stock");
    must(rule(own.path, own.real));
    must(rule(over.path, over.real));
    must(uid_exclude(EXCLUDED));
    in_the_window(&own, EXCLUDED, false);
    in_the_window(&over, EXCLUDED, false);
}
CASE(isolated_seen, "isolated processes, the first uid of their range and the last one, just when the entry is new")
{
    static const uid_t inside[] = { 90000, 99999, 190000 };
    boot();
    files();
    must(rule(stock_file.path, stock_file.real));
    must(exclude_isolated(1));
    for (int i = 0; i < (int)ARRAY_SIZE(inside); i++) { in_the_window(&stock_file, inside[i], false); drop_caches(); }
}
CASE(outside_range_seen, "a rule for a range of uids: the uid below it and the one above it, just when the entry is new")
{
    boot();
    files();
    must(rule_for(new_file.path, new_file.real, 0, UIDS(OTHER, 10010)));
    in_the_window(&new_file, OTHER - 1, false);
    drop_caches();
    in_the_window(&new_file, 10011, false);
}
CASE(inside_replaced_seen, "a file for one uid in a folder of a module: another app, just when the entry is new")
{
    static const struct place in = { "/system/app/Clock/one", "/data/mod/file", 0, cat, "1", "module" };
    boot();
    files();
    must(rule(stock_folder.path, stock_folder.real));
    must(rule_for(in.path, in.real, 0, ONLY(OTHER)));
    in_the_window(&in, EXCLUDED, false);
}
CASE(excluded_in_the_window, "an app that is excluded just when the entry is new sees the stock file at once")
{
    struct question q = { &stock_file, NULL };
    struct flow *f;
    boot();
    files();
    must(rule(stock_file.path, stock_file.real));
    sees("before", &stock_file, EXCLUDED, true);
    drop_caches();
    f = start_until(in_cache(&stock_file), OTHER, ask, &q);
    must(uid_exclude(EXCLUDED));
    sees("excluded", &stock_file, EXCLUDED, false);
    finish(f);
    expect_str("the lookup itself", q.came, "module");
    sees("afterwards", &stock_file, OTHER, true);
}
CASE(seen_after_restart, "an excluded app just when the entry is new, after the driver was unloaded and loaded again")
{
    boot();
    files();
    for (int i = 0; i < 2; i++) {
        must(rule(stock_file.path, stock_file.real));
        must(uid_exclude(EXCLUDED));
        in_the_window(&stock_file, EXCLUDED, false);
        expect_ok("unload", unload());
        settle();
        sees("without the driver", &stock_file, OTHER, false);
        must(load());
    }
}

/* the rule changes just when the entry is new */
static struct question changed;
static struct flow *up_to_the_window(void)
{
    boot();
    files();
    must(rule(stock_file.path, stock_file.real));
    must(uid_exclude(EXCLUDED));
    changed = (struct question){ &stock_file, NULL };
    return start_until(in_cache(&stock_file), OTHER, ask, &changed);
}
CASE(deleted_in_the_window, "the rule is deleted just when the entry is new: from then on the stock file for everybody")
{
    struct flow *f = up_to_the_window();
    must(rule_del(stock_file.path));
    sees("deleted", &stock_file, OTHER + 1, false);
    sees("deleted", &stock_file, EXCLUDED, false);
    finish(f);
    settle();
    sees("afterwards", &stock_file, OTHER, false);
    sees("afterwards", &stock_file, EXCLUDED, false);
}

/* ---- what stays ---- */
CASE(before_and_after, "an excluded app that comes before the entry is there and goes on when the lookup is over, or comes after it")
{
    static const struct place *all[] = { &new_file, &stock_file, &stock_folder };
    boot();
    files();
    must(uid_exclude(EXCLUDED));
    for (int i = 0; i < (int)ARRAY_SIZE(all); i++) {
        struct question first = { all[i], NULL }, second = { all[i], NULL };
        struct flow *f, *g;
        must(rule_for(all[i]->path, all[i]->real, all[i]->flags, EVERYBODY));
        f = start_until("iget5_locked", OTHER, ask, &first);
        g = start(EXCLUDED, ask, &second);
        finish(f);
        finish(g);
        expect_str("the lookup itself", first.came, all[i]->module);
        expect_str("the excluded app that waited", second.came, all[i]->stock);
        sees("after the lookup", all[i], OTHER, true);
        sees("after the lookup", all[i], EXCLUDED, false);
    }
}
CASE(allowed_seen, "apps with the rule get the module's file just when the entry is new and when they waited for it, up to the limits of a range")
{
    static const uid_t not_isolated[] = { 89999, 100000 };
    boot();
    files();
    must(exclude_isolated(1));
    must(rule(stock_file.path, stock_file.real));
    for (int i = 0; i < (int)ARRAY_SIZE(not_isolated); i++) {
        in_the_window(&stock_file, not_isolated[i], true);
        drop_caches();
        waits_for_it(&stock_file, not_isolated[i], true);
        drop_caches();
    }
    must(rule_for(new_file.path, new_file.real, 0, UIDS(OTHER, 10010)));
    in_the_window(&new_file, OTHER, true);
    drop_caches();
    in_the_window(&new_file, 10010, true);
}

static struct file *opened_by(uid_t uid, const char *path, int flags)
{
    struct task_struct *was = as(uid);
    struct file *f = sys_open(path, flags, 0);
    if (IS_ERR(f)) case_error("open %s: %s", path, error_name(PTR_ERR(f)));
    current = was;
    return f;
}
CASE(same_entry, "the first look and every further one of apps with the rule use one entry: the file, its path and the entry stay")
{
    struct file *f[4];
    boot();
    files();
    must(rule(stock_file.path, stock_file.real));
    must(uid_exclude(EXCLUDED));
    for (int i = 0; i < 4; i++) {
        f[i] = opened_by(OTHER + i, stock_file.path, O_RDONLY);
        expect_str("the text", cat(OTHER + i, stock_file.path), "module");
        if (f[i]->f_path.dentry != f[0]->f_path.dentry) expect_str(text("the entry at look %d", i + 1), "another one", "the first one");
        expect_str("the path", file_path(f[i]), stock_file.path);
    }
    for (int i = 0; i < 4; i++) sys_close(f[i]);
}

/* the inode is still in memory when the entry is made a second time: another app has the file open */
static void open_elsewhere(const char *path, const char *stock)
{
    const struct place p = { path, "/data/mod/file", 0, cat, stock, "module" };
    struct file *open;
    must(rule(p.path, p.real));
    must(uid_exclude(EXCLUDED));
    open = opened_by(OTHER, p.path, O_RDONLY);
    sees("which takes the entry out of the cache", &p, EXCLUDED, false);
    in_the_window(&p, EXCLUDED, false);
    sys_close(open);
}
CASE(open_stock_file_seen, "a replaced stock file that another app has open: an excluded app opens it just when its entry is made again") { boot(); files(); open_elsewhere(stock_file.path, stock_file.stock); }
CASE(open_new_file_seen, "the same with a name that only a module has") { boot(); files(); open_elsewhere(new_file.path, new_file.stock); }
CASE(open_fuse_file_seen, "the same with a file of a module on FUSE")
{
    boot();
    files();
    mount_fs(FS_FUSE, "/sdcard", 0);
    make_file("/sdcard/there", "stock");
    open_elsewhere("/sdcard/there", "stock");
}

/* a folder in use has an entry that d_splice_alias() gives back in place of the new one */
static void entry_comes_back(const char *path, const char *stock)
{
    const struct place p = { path, "/data/mod/dir", 0, ls, stock, "one two" };
    struct question q = { &p, NULL };
    struct file *open;
    struct flow *f;
    must(rule(p.path, p.real));
    must(uid_exclude(EXCLUDED));
    open = opened_by(OTHER, p.path, O_RDONLY | O_DIRECTORY);
    sees("which takes the entry out of the cache", &p, EXCLUDED, false);
    f = start_until(in_cache(&p), OTHER, ask, &q);
    sees("when it is back", &p, EXCLUDED, false);
    finish(f);
    expect_str("the lookup itself", q.came, p.module);
    sees("afterwards", &p, OTHER, true);
    expect_str("the open folder", file_path(open), p.path);
    sees("afterwards", &p, EXCLUDED, false);
    sys_close(open);
}
CASE(other_entry, "d_splice_alias() gives back the entry of a folder in use: an excluded app sees the stock state in that moment too")
{
    boot();
    files();
    entry_comes_back(new_folder.path, "ENOENT");
}
CASE(other_entry_fuse, "the same on FUSE, whose unused entry has memory that must be freed")
{
    boot();
    files();
    mount_fs(FS_FUSE, "/sdcard", 0);
    entry_comes_back("/sdcard/folder", "ENOENT");
}

/* __d_unalias() gives up with ESTALE while a rename between two folders of the filesystem runs */
static void splice_fails(const char *top)
{
    const char *one = text("%s/one", top), *sub = text("%s/one/sub", top), *file = text("%s/one/sub/file", top);
    struct super_block *sb = disk_node(top)->sb;
    struct file *open;
    make_file("/data/mod/deep/sub/file", "module");
    must(rule(one, "/data/mod/deep"));
    must(uid_exclude(EXCLUDED));
    open = opened_by(OTHER, sub, O_RDONLY | O_DIRECTORY);
    must(rule_del(one));
    expect_str("without the rule", cat(OTHER, file), "ENOENT");
    must(rule(one, "/data/mod/deep"));
    mutex_lock(&sb->s_vfs_rename_mutex);
    for (int i = 0; i < 3; i++) expect_str("during a rename", cat(OTHER, file), "ESTALE");
    expect_str("the excluded app", cat(EXCLUDED, file), "ENOENT");
    mutex_unlock(&sb->s_vfs_rename_mutex);
    expect_str("after it", cat(OTHER, file), "module");
    expect_str("the excluded app after it", cat(EXCLUDED, file), "ENOENT");
    expect_str("after it", cat(OTHER, file), "module");
    expect_str("the open folder", file_path(open), sub);
    sys_close(open);
}
CASE(splice_error, "d_splice_alias() fails during a rename: ESTALE, and the module's file as soon as the rename is over")
{
    boot_with(FS_EXT4, FS_F2FS, 0);
    splice_fails("/system/etc");
}
CASE(splice_error_fuse, "the same on FUSE, whose unused entry has memory that must be freed")
{
    boot();
    mount_fs(FS_FUSE, "/sdcard", 0);
    make_dir("/sdcard/Download", 0755);
    splice_fails("/sdcard/Download");
}
CASE(no_memory, "a lookup without memory: ENOMEM or the module's file, never the stock one; the excluded app sees the stock one")
{
    boot();
    files();
    must(rule(stock_file.path, stock_file.real));
    must(uid_exclude(EXCLUDED));
    for (int n = 1; n < 8; n++) {
        const char *came;
        drop_caches();
        fail_alloc_at = n;
        came = cat(OTHER, stock_file.path);
        fail_alloc_at = 0;
        if (strcmp(came, "ENOMEM")) expect_str(text("without allocation %d", n), came, "module");
        sees("afterwards", &stock_file, EXCLUDED, false);
        sees("afterwards", &stock_file, OTHER, true);
    }
}

/* the rule changes in the same moment */
CASE(changed_in_the_window, "the rule gets another file just when the entry is new: from then on that one")
{
    struct flow *f = up_to_the_window();
    must(rule(stock_file.path, "/data/mod/file2"));
    expect_str("changed", cat(OTHER + 1, stock_file.path), "module 2");
    finish(f);
    settle();
    expect_str("afterwards", cat(OTHER, stock_file.path), "module 2");
    sees("afterwards", &stock_file, EXCLUDED, false);
    expect_str("once more", cat(OTHER, stock_file.path), "module 2");
}
CASE(hidden_in_the_window, "the name is hidden just when the entry is new: from then on it is gone, but not for the excluded app")
{
    struct flow *f = up_to_the_window();
    must(rule_hide(stock_file.path));
    expect_str("hidden", cat(OTHER + 1, stock_file.path), "ENOENT");
    finish(f);
    settle();
    expect_str("afterwards", cat(OTHER, stock_file.path), "ENOENT");
    sees("afterwards", &stock_file, EXCLUDED, false);
    expect_str("once more", cat(OTHER, stock_file.path), "ENOENT");
}
CASE(cleared_in_the_window, "all rules and exclusions are cleared just when the entry is new, the memory is reclaimed, then the driver goes")
{
    struct flow *f = up_to_the_window();
    must(clear_all());
    settle();
    drop_caches();
    finish(f);
    sees("afterwards", &stock_file, OTHER, false);
    sees("afterwards", &stock_file, EXCLUDED, false);
    expect_ok("unload", unload());
    settle();
    sees("without the driver", &stock_file, OTHER, false);
}
CASE(included_in_the_window, "an app that is no longer excluded just when the entry is new gets the module's file")
{
    struct flow *f = up_to_the_window();
    must(uid_include(EXCLUDED));
    sees("included", &stock_file, EXCLUDED, true);
    finish(f);
    sees("afterwards", &stock_file, EXCLUDED, true);
}
CASE(open_over_unload, "files that were opened just when the entry was new stay readable when the rule and the driver go")
{
    struct flow *f = up_to_the_window();
    struct file *open;
    char buf[16] = "";
    open = opened_by(OTHER + 1, stock_file.path, O_RDONLY);
    finish(f);
    as(OTHER + 1);
    expect_int("read", sys_read(open, buf, 3), 3);
    expect_str("the text", buf, "mod");
    expect_str("its path", file_path(open), stock_file.path);
    sys_close(open);
    as(0);
    must(rule_del(stock_file.path));
    expect_ok("unload", unload());
    settle();
    sees("without the driver", &stock_file, OTHER, false);
}
