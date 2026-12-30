/*
 * inotify: an app that is excluded may watch a stock folder, and is told the name of each entry that another process opens,
 * reads, writes or closes. A file of a module whose name has no stock file must stay silent: the app cannot know that name.
 * A file in the place of a stock file, and every file without a rule, is reported as ever. events_*.c runs the same cases on
 * the other kernel lines: where the open is reported, and the flag of the open file that forbids it, differ there.
 */
#include "kernel.h"

#define EXCLUDED 10256
#define ISOLATED 90001
#define OTHER 10001
#define SAID(name) "open " name ", access " name ", close_nowrite " name

/* on f2fs the driver reads the real file's pages itself, on tmpfs it opens the real file behind the one of the caller */
static const char *const real_folder[] = { "/data/mod", "/data/tmp" };

static void prepare(void)
{
    boot();
    mount_fs(FS_TMPFS, "/data/tmp", 0);
    for (int i = 0; i < 2; i++) {
        make_file_as(text("%s/new", real_folder[i]), "new", 0755, 0, 0);
        make_file(text("%s/new2", real_folder[i]), "new, 2");
        make_file(text("%s/hosts", real_folder[i]), "module");
        make_file(text("%s/hosts2", real_folder[i]), "module, 2");
    }
    must(uid_exclude(EXCLUDED));
}
/* a partition beside the one of the modules: a rule and its real file lie on two filesystems */
static void writable(void)
{
    mount_fs(FS_EXT4, "/rw", 0);
    make_dir("/rw/etc", 0777);
}
static struct file *opened(const char *path, unsigned int flags)
{
    struct task_struct *was = as(OTHER);
    struct file *f = sys_open(path, flags, 0644);
    if (IS_ERR(f)) case_error("open %s: %s", path, error_name(PTR_ERR(f)));
    current = was;
    return f;
}
static void read_all(struct file *f)
{
    char buf[64];
    long n;
    while ((n = sys_read(f, buf, sizeof(buf))) > 0) { }
    if (n) case_error("read: %s", error_name(n));
}
/* another app opens, reads and closes the file */
static void use(const char *path, const char *want)
{
    const char *came = cat(OTHER, path);
    if (strcmp(came, want)) case_error("%s has the text %s, not %s", path, came, want);
}
/* silence counts only when the watch is alive: the next stock file is reported */
static void silent(const char *what, struct watch *w)
{
    expect_str(what, events(w), "nothing");
    use("/system/etc/passwd", "stock passwd");
    expect_str(text("%s; then a stock file", what), events(w), SAID("passwd"));
}

/* ---- names without a stock file ---- */
CASE(new_file, "a new file of a module is opened, read and closed: an excluded app that watches the stock folder gets no event")
{
    prepare();
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int i = 0; i < 2; i++) {
        must(rule("/system/etc/new", text("%s/new", real_folder[i])));
        expect_str("the app does not see the file", look(EXCLUDED, "/system/etc/new"), "ENOENT");
        use("/system/etc/new", "new");
        silent(text("the real file in %s", real_folder[i]), w);
        must(rule_del("/system/etc/new"));
    }
    unwatch(w);
}
CASE(new_file_calls, "the same for pread, sendfile, a mapping, O_DIRECT, fsync and execve of a new file")
{
    prepare();
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int i = 0; i < 2; i++) {
        struct pipe_inode_info pipe = { .len = 0 };
        struct vm_area_struct *vma;
        struct file *f;
        char buf[16];
        loff_t at = 1;
        must(rule("/system/etc/new", text("%s/new", real_folder[i])));
        f = opened("/system/etc/new", O_RDONLY);
        silent("open", w);
        must(sys_pread(f, buf, sizeof(buf), &at));
        silent("pread", w);
        must(sys_splice_read(f, &pipe, 2));
        silent("sendfile", w);
        vma = sys_mmap(f, false, false);
        if (!IS_ERR(vma)) sys_munmap(vma);
        must(sys_fsync(f));
        silent("mmap and fsync", w);
        sys_close(f);
        silent("close", w);
        as(OTHER);
        must(sys_exec("/system/etc/new"));
        silent("execve", w);
        if (!i) sys_close(opened("/system/etc/new", O_RDONLY | O_DIRECT));
        silent("open with O_DIRECT", w);
        must(rule_del("/system/etc/new"));
    }
    unwatch(w);
}
CASE(new_file_partitions, "the same on every kind of read-only partition: squashfs, ext4 and f2fs beside erofs; a replaced file there is reported")
{
    static const int kinds[] = { FS_EROFS, FS_SQUASHFS, FS_EXT4, FS_F2FS };
    prepare();
    for (size_t i = 0; i < ARRAY_SIZE(kinds); i++) {
        const char *at = text("/part%zu", i);
        struct watch *w;
        mount_fs(kinds[i], at, RO);
        make_file(text("%s/etc/hosts", at), "stock");
        must(rule(text("%s/etc/new", at), "/data/mod/new"));
        must(rule(text("%s/etc/hosts", at), "/data/mod/hosts"));
        w = watch(EXCLUDED, text("%s/etc", at));
        use(text("%s/etc/new", at), "new");
        expect_str(text("the new file, %s", fs_types[kinds[i]].name), events(w), "nothing");
        use(text("%s/etc/hosts", at), "module");
        expect_str(text("the replaced file, %s", fs_types[kinds[i]].name), events(w), SAID("hosts"));
        unwatch(w);
    }
}
static struct watch *on_overlay(void)
{
    prepare();
    make_file("/system/lower/hosts", "stock");
    mount_overlay("/system/lay", NULL, "/system/lower");
    must(rule("/system/lay/new", "/data/mod/new"));
    must(rule("/system/lay/hosts", "/data/mod/hosts"));
    return watch(EXCLUDED, "/system/lay");
}
CASE(new_file_overlay, "the same in a stock folder on a read-only overlayfs")
{
    struct watch *w = on_overlay();
    use("/system/lay/new", "new");
    expect_str("the new file", events(w), "nothing");
    use("/system/lay/hosts", "module");
    expect_str("the replaced file", events(w), SAID("hosts"));
    unwatch(w);
}
CASE(new_file_vfat, "the same on a read-only vfat, a filesystem that the driver does not know by name; a replaced file and a stock file there are reported")
{
    prepare();
    mount_fs(FS_VFAT, "/firmware", RO);
    make_file("/firmware/image/hosts", "stock");
    make_file("/firmware/image/plain", "plain");
    must(rule("/firmware/image/new", "/data/mod/new"));
    must(rule("/firmware/image/hosts", "/data/mod/hosts"));
    struct watch *w = watch(EXCLUDED, "/firmware/image");
    use("/firmware/image/new", "new");
    expect_str("the new file", events(w), "nothing");
    use("/firmware/image/hosts", "module");
    expect_str("the replaced file", events(w), SAID("hosts"));
    use("/firmware/image/plain", "plain");
    expect_str("the stock file", events(w), SAID("plain"));
    unwatch(w);
}
CASE(isolated, "the same for an isolated process when these are excluded, with no app in the list")
{
    boot();
    make_file("/data/mod/new", "new");
    must(exclude_isolated(1));
    must(rule("/system/etc/new", "/data/mod/new"));
    struct watch *w = watch(ISOLATED, "/system/etc");
    expect_str("the process does not see the file", look(ISOLATED, "/system/etc/new"), "ENOENT");
    use("/system/etc/new", "new");
    silent("the new file", w);
    unwatch(w);
}
static void new_folder(const char *at)
{
    make_file("/data/mod/dir/inside", "inside");
    must(rule(text("%s/ruled", at), "/data/mod/dir"));
    must(rule(text("%s/made/deeper/file", at), "/data/mod/dir/inside"));
    struct watch *w = watch(EXCLUDED, at);
    expect_str("the app sees neither", text("%s, %s", look(EXCLUDED, text("%s/ruled", at)), look(EXCLUDED, text("%s/made", at))), "ENOENT, ENOENT");
    expect_str("the folder with a rule", ls(OTHER, text("%s/ruled", at)), "inside");
    expect_str("its events", events(w), "nothing");
    expect_str("the folder for a rule further down", ls(OTHER, text("%s/made", at)), "deeper");
    expect_str("its events", events(w), "nothing");
    unwatch(w);
}
CASE(new_folder, "a new folder of a module is listed, one with a rule and one that is there only for a rule further down: an excluded app gets no event") { prepare(); new_folder("/system/etc"); }
CASE(new_folder_overlay, "the same in a stock folder on a read-only overlayfs") { unwatch(on_overlay()); new_folder("/system/lay"); }
CASE(neighbours, "new names one letter shorter, longer or of another case than a stock name are silent, the stock name is reported, replaced or not")
{
    static const char *const names[] = { "host", "hosts2", "Hosts", "hostt" };
    prepare();
    for (size_t i = 0; i < ARRAY_SIZE(names); i++) must(rule(text("/system/etc/%s", names[i]), "/data/mod/new"));
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int replaced = 0; replaced < 2; replaced++) {
        for (size_t i = 0; i < ARRAY_SIZE(names); i++) {
            use(text("/system/etc/%s", names[i]), "new");
            expect_str(names[i], events(w), "nothing");
        }
        use("/system/etc/hosts", replaced ? "module" : "stock hosts");
        expect_str(replaced ? "hosts, replaced" : "hosts, stock", events(w), SAID("hosts"));
        must(rule("/system/etc/hosts", "/data/mod/hosts"));
    }
    unwatch(w);
}

/* ---- the ways a rule comes to be: what is known of the stock file must not be lost on the way ---- */
enum { SECOND_RULE, ONE_UID, UID_THEN_ALL, ALL_THEN_UID, HIDDEN_FOR_ONE, DELETED_AND_BACK, CLEARED, CACHES, RELOAD, WAYS };
static const char *const way_name[WAYS] = { "a second rule in place of the first", "a rule for one uid", "a rule for one uid, then for all",
    "a rule for all, then for one uid, that one deleted", "hidden for one uid first", "deleted and added again", "all rules cleared, added again",
    "the caches dropped", "the driver loaded again" };
static void make_rule(int way, const char *path, const char *real, const char *real2)
{
    if (way == HIDDEN_FOR_ONE) must(rule_for(path, NULL, HIDE, ONLY(10002)));
    if (way == ONE_UID || way == UID_THEN_ALL) must(rule_for(path, real, 0, ONLY(OTHER)));
    if (way == UID_THEN_ALL) { must(rule(path, real)); must(rule_del_for(path, ONLY(OTHER))); }
    if (way == ONE_UID || way == UID_THEN_ALL) return;
    must(rule(path, way == SECOND_RULE ? real2 : real));
    if (way == SECOND_RULE) { cat(OTHER, path); must(rule_del(path)); must(rule(path, real)); }
    if (way == ALL_THEN_UID) { must(rule_for(path, real2, 0, ONLY(OTHER))); must(rule_del_for(path, ONLY(OTHER))); }
    if (way == DELETED_AND_BACK) { cat(OTHER, path); must(rule_del(path)); cat(OTHER, path); must(rule(path, real)); }
    if (way == CLEARED) { cat(OTHER, path); must(clear_rules()); must(rule(path, real)); }
    if (way == CACHES) { cat(OTHER, path); drop_caches(); }
    if (way == RELOAD) { cat(OTHER, path); must(unload()); must(load()); must(uid_exclude(EXCLUDED)); must(rule(path, real)); }
}
CASE(new_ways, "a new file stays silent however its rule came to be: replaced, for one uid, deleted and back, cleared, after a reload")
{
    prepare();
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int way = 0; way < WAYS; way++) {
        make_rule(way, "/system/etc/new", "/data/mod/new", "/data/mod/new2");
        events(w);
        use("/system/etc/new", "new");
        silent(way_name[way], w);
        must(clear_rules());
    }
    unwatch(w);
}
CASE(replaced_ways, "a file in the place of a stock file is reported however its rule came to be")
{
    prepare();
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int way = 0; way < WAYS; way++) {
        make_rule(way, "/system/etc/hosts", "/data/mod/hosts", "/data/mod/hosts2");
        events(w);
        use("/system/etc/hosts", "module");
        expect_str(way_name[way], events(w), SAID("hosts"));
        must(clear_rules());
    }
    unwatch(w);
}

CASE(new_after_folder, "a new file in a replaced folder stays silent after the rule of the folder was deleted, whichever rule came first; a replaced one there is reported")
{
    prepare();
    make_file("/data/mod/Clock/other", "other");
    for (int way = 0; way < 4; way++) {
        for (int step = 0; step < 2; step++) {
            if (step == way % 2) must((way < 2 ? rule : rule_replace)("/system/app/Clock", "/data/mod/Clock"));
            else {
                must(rule("/system/app/Clock/new", "/data/mod/new"));
                must(rule("/system/app/Clock/Clock.apk", "/data/mod/hosts"));
            }
        }
        use("/system/app/Clock/new", "new");
        must(rule_del("/system/app/Clock"));
        struct watch *w = watch(EXCLUDED, "/system/app/Clock");
        expect_str("the app does not see the file", look(EXCLUDED, "/system/app/Clock/new"), "ENOENT");
        use("/system/app/Clock/new", "new");
        expect_str(text("way %d: the new file", way), events(w), "nothing");
        use("/system/app/Clock/Clock.apk", "module");
        expect_str(text("way %d: the replaced file", way), events(w), SAID("Clock.apk"));
        unwatch(w);
        must(clear_rules());
    }
}

/* ---- a stock link that leads nowhere is a stock entry: a rule below its name puts a folder in its place ---- */
/* the folder of the link has no rule yet, one for another name in it, or one of its own for one uid */
enum { NO_RULE_YET, ANOTHER_NAME, HIDDEN_FOLDER, FOLDERS };
static void with_dead_link(void)
{
    prepare();
    make_link("/system/etc/link", "/gone");
    mount_overlay("/lay", NULL, "/system");
}
static const char *dead_link(bool overlay, int folder)
{
    const char *at = overlay ? "/lay/etc" : "/system/etc";
    if (folder == ANOTHER_NAME) must(rule(text("%s/other", at), "/data/mod/new"));
    if (folder == HIDDEN_FOLDER) must(rule_for(at, NULL, HIDE, ONLY(10002)));
    must(rule(text("%s/link/new", at), "/data/mod/new"));
    return at;
}
CASE(link_replaced, "a folder for a rule below a stock link that leads nowhere is reported, it is in the place of a stock entry")
{
    with_dead_link();
    for (int i = 0; i < 2 * FOLDERS; i++) {
        const char *at = dead_link(i / FOLDERS, i % FOLDERS);
        struct watch *w = watch(EXCLUDED, at);
        expect_str("the excluded app sees the link", look(EXCLUDED, text("%s/link", at)), "link to /gone");
        expect_str("the folder", ls(OTHER, text("%s/link", at)), "new");
        expect_str(text("its events, way %d", i), events(w), SAID("link/"));
        unwatch(w);
        must(clear_rules());
    }
}
CASE(link_hidden, "a stock link that leads nowhere has a rule below its name and is hidden from one app: the app does not find it in the listing")
{
    with_dead_link();
    for (int i = 0; i < 2 * FOLDERS; i++) {
        const char *at = dead_link(i / FOLDERS, i % FOLDERS), *other = i % FOLDERS == ANOTHER_NAME ? " other" : "";
        must(rule_for(text("%s/link", at), NULL, HIDE, ONLY(OTHER)));
        expect_str("the app looks the name up", look(OTHER, text("%s/link", at)), "ENOENT");
        expect_str(text("the app lists the folder, way %d", i), ls(OTHER, at), text("hosts%s passwd", other));
        expect_str("another app", ls(10003, at), text("hosts link%s passwd", other));
        must(clear_rules());
    }
}

/* ---- what is known of a hidden name, and of one that an app asked for ---- */
CASE(new_after_hidden, "a name is hidden in a replaced folder, that rule goes, a module adds a file with the name: it is silent, listed while it has its rule, and hidden again after")
{
    prepare();
    make_file("/data/mod/Clock/new", "of the folder");
    make_file("/data/mod/Clock/Clock.apk", "of the folder");
    must(rule_replace("/system/app/Clock", "/data/mod/Clock"));
    must(rule_hide("/system/app/Clock/new"));
    must(rule_hide("/system/app/Clock/Clock.apk"));
    must(rule_del("/system/app/Clock"));
    expect_str("the stock file is still hidden", ls(OTHER, "/system/app/Clock"), "");
    must(rule_del("/system/app/Clock/Clock.apk"));
    for (int i = 0; i < 2; i++) {
        struct watch *w = watch(EXCLUDED, "/system/app/Clock");
        must(rule("/system/app/Clock/new", "/data/mod/new"));
        expect_str("the excluded app does not see the file", look(EXCLUDED, "/system/app/Clock/new"), "ENOENT");
        use("/system/app/Clock/new", "new");
        expect_str("its events", events(w), "nothing");
        expect_str("the folder", ls(OTHER, "/system/app/Clock"), "Clock.apk new");
        must(rule_hide("/system/app/Clock/new"));
        expect_str("the folder, the name hidden again", ls(OTHER, "/system/app/Clock"), "Clock.apk");
        unwatch(w);
    }
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    expect_str("the folder replaced again, the name hidden", ls(OTHER, "/system/app/Clock"), "Clock.apk");
}
static void again_overlay(bool alone)
{
    struct watch *w = on_overlay();
    if (alone) must(rule_del("/system/lay/hosts"));
    for (int i = 0; i < 2; i++) {
        expect_str("the excluded app does not see the file", look(EXCLUDED, "/system/lay/new"), "ENOENT");
        must(rule_del("/system/lay/new"));
        must(rule("/system/lay/new", "/data/mod/new"));
        use("/system/lay/new", "new");
        expect_str("its events", events(w), "nothing");
    }
    unwatch(w);
}
CASE(again_overlay, "on a read-only overlayfs an excluded app asks for a new name, its rule goes and comes again: the file stays silent") { again_overlay(false); }
CASE(again_overlay_alone, "the same when no other name in the folder has a rule") { again_overlay(true); }
CASE(missing_overlay, "on a read-only overlayfs a new name is missing (ENOENT) for an excluded app each time it asks, and for all when the rules are gone")
{
    unwatch(on_overlay());
    for (int i = 0; i < 3; i++) expect_str("the excluded app", look(EXCLUDED, "/system/lay/new"), "ENOENT");
    must(rule_del("/system/lay/new"));
    expect_str("another app, the rule deleted", look(OTHER, "/system/lay/new"), "ENOENT");
    must(rule_del("/system/lay/hosts"));
    expect_str("another app, no rule in the folder", look(OTHER, "/system/lay/new"), "ENOENT");
    expect_str("the excluded app, no rule in the folder", look(EXCLUDED, "/system/lay/new"), "ENOENT");
}

/* ---- something happens while the file is open, or is just being opened ---- */
CASE(open_meanwhile, "a new file is open while its rule is deleted, or while the excluded app asks for its name: read and close stay silent")
{
    prepare();
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (int i = 0; i < 4; i++) {
        struct file *f;
        must(rule("/system/etc/new", text("%s/new", real_folder[i & 1])));
        f = opened("/system/etc/new", O_RDONLY);
        silent("open", w);
        if (i & 2) must(rule_del("/system/etc/new"));
        expect_str("the app does not see the file", look(EXCLUDED, "/system/etc/new"), "ENOENT");
        read_all(f);
        silent(i & 2 ? "read after the rule was deleted" : "read after the app asked", w);
        sys_close(f);
        silent("close", w);
        if (!(i & 2)) must(rule_del("/system/etc/new"));
    }
    unwatch(w);
}
static void use_new(void *arg) { sys_close(opened("/system/etc/new", O_RDONLY)); }
CASE(two_at_once, "a new file is being opened when another process uses it, a replaced one is opened, and its rule goes: only the replaced file is reported")
{
    prepare();
    must(rule("/system/etc/new", "/data/tmp/new"));
    must(rule("/system/etc/hosts", "/data/tmp/hosts"));
    struct watch *w = watch(EXCLUDED, "/system/etc");
    struct flow *half = start_until("dentry_open", OTHER, use_new, NULL);
    use("/system/etc/hosts", "module");
    expect_str("the replaced file", events(w), SAID("hosts"));
    use("/system/etc/new", "new");
    expect_str("the new file, by another process", events(w), "nothing");
    must(rule_del("/system/etc/new"));
    finish(half);
    silent("the new file, opened while its rule went", w);
    unwatch(w);
}
#if FROM(6, 14)
CASE(other_watchers, "the open file already has a value for the events of permission watchers: a new file is silent, a replaced one is reported, with each value")
{
    static const fmode_t before[] = { FMODE_NONOTIFY_PERM, 0, FMODE_NONOTIFY | FMODE_NONOTIFY_PERM };
    prepare();
    must(rule("/system/etc/new", "/data/mod/new"));
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (size_t i = 0; i < ARRAY_SIZE(before); i++) {
        perm_watchers = before[i];
        use("/system/etc/hosts", "module");
        expect_str(text("the replaced file, value %zu", i), events(w), SAID("hosts"));
        use("/system/etc/new", "new");
        silent(text("the new file, value %zu", i), w);
    }
    unwatch(w);
}
#endif

/* ---- what is reported as ever ---- */
CASE(replaced_file, "a file in the place of a stock file is reported when it is opened, read and closed, also when that one is a link or has two names")
{
    static const char *const names[] = { "hosts", "twice", "link" };
    prepare();
    make_hard_link("/system/etc/twice", "/system/etc/passwd");
    make_link("/system/etc/link", "passwd");
    struct watch *w = watch(EXCLUDED, "/system/etc");
    for (size_t n = 0; n < ARRAY_SIZE(names); n++)
        for (int i = 0; i < 2; i++) {
            const char *path = text("/system/etc/%s", names[n]);
            struct file *f;
            must(rule(path, text("%s/hosts", real_folder[i])));
            f = opened(path, O_RDONLY);
            expect_str("open", events(w), text("open %s", names[n]));
            read_all(f);
            expect_str("read", events(w), text("access %s", names[n]));
            look(EXCLUDED, path);
            sys_close(f);
            expect_str("close after the excluded app asked for the name", events(w), text("close_nowrite %s", names[n]));
            must(rule_del(path));
        }
    unwatch(w);
}
CASE(replaced_overlay, "a replaced file and a stock file on a read-only overlayfs are reported")
{
    struct watch *w = on_overlay();
    use("/system/lay/hosts", "module");
    expect_str("the replaced file", events(w), SAID("hosts"));
    must(rule_del("/system/lay/hosts"));
    use("/system/lay/hosts", "stock");
    expect_str("the stock file", events(w), SAID("hosts"));
    unwatch(w);
}
CASE(no_rule, "files without a rule beside a new file are reported: read on a read-only partition, made, written and changed on a writable one")
{
    prepare();
    writable();
    must(rule("/system/etc/new", "/data/mod/new"));
    must(rule("/rw/etc/new", "/data/mod/new"));
    struct watch *w = watch(EXCLUDED, "/system/etc"), *d = watch(EXCLUDED, "/rw/etc");
    use("/system/etc/passwd", "stock passwd");
    expect_str("a stock file", events(w), SAID("passwd"));
    struct file *f = opened("/rw/etc/mine", O_WRONLY | O_CREAT);
    must(sys_write(f, "mine", 4));
    sys_close(f);
    expect_str("a file that is made", events(d), "open mine, modify mine, close_write mine");
    as(OTHER);
    must(sys_chmod("/rw/etc/mine", 0600));
    expect_str("chmod", events(d), "attrib mine");
    unwatch(d);
    unwatch(w);
}
CASE(replaced_writable, "on a writable partition a replaced file is reported when it is written, cut and changed")
{
    prepare();
    writable();
    make_file("/rw/etc/known", "stock");
    must(rule("/rw/etc/known", "/data/tmp/hosts"));
    struct watch *w = watch(EXCLUDED, "/rw/etc");
    as(0);
    struct file *f = sys_open("/rw/etc/known", O_RDWR, 0);
    if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
    must(sys_write(f, "written", 7));
    must(sys_ftruncate(f, 3));
    sys_close(f);
    expect_str("write", events(w), "open known, modify known, close_write known");
    must(sys_chmod("/rw/etc/known", 0600));
    expect_str("chmod", events(w), "attrib known");
    unwatch(w);
}
CASE(stock_later, "on a writable partition the app itself makes a file with the name of a rule: it knows the name, and the file of the module is reported")
{
    prepare();
    writable();
    must(rule("/rw/etc/late", "/data/mod/new"));
    as(EXCLUDED);
    struct file *f = sys_open("/rw/etc/late", O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (IS_ERR(f)) case_error("create: %s", error_name(PTR_ERR(f)));
    sys_close(f);
    struct watch *w = watch(EXCLUDED, "/rw/etc");
    use("/rw/etc/late", "new");
    expect_str("the file of the module", events(w), SAID("late"));
    unwatch(w);
}
CASE(new_writable, "a new file on a writable partition is written, read back, cut, mapped and changed while an app is excluded")
{
    prepare();
    writable();
    for (int i = 0; i < 2; i++) {
        struct pipe_inode_info pipe = { .len = 0 };
        struct vm_area_struct *vma;
        struct file *f;
        char buf[16] = "";
        must(rule("/rw/etc/new", text("%s/new", real_folder[i])));
        as(0);
        f = sys_open("/rw/etc/new", O_RDWR | O_CREAT, 0644);
        if (IS_ERR(f)) case_error("open: %s", error_name(PTR_ERR(f)));
        expect_int("write", sys_write(f, "written", 7), 7);
        expect_int("lseek", sys_lseek(f, 0, SEEK_SET), 0);
        expect_int("sendfile", sys_splice_read(f, &pipe, 3), 3);
        expect_int("splice to the file", sys_splice_write(f, &pipe, 3), 3);
        expect_int("lseek back", sys_lseek(f, 0, SEEK_SET), 0);
        expect_int("read", sys_read(f, buf, sizeof(buf)), 7);
        expect_str("the text", buf, "wriwrin");
        vma = sys_mmap(f, false, true);
        expect_str("a private mapping", error_name(IS_ERR(vma) ? PTR_ERR(vma) : 0), i ? "ENODEV" : "ok");
        if (!IS_ERR(vma)) sys_munmap(vma);
        expect_ok("ftruncate", sys_ftruncate(f, 3));
        expect_ok("fsync", sys_fsync(f));
        sys_close(f);
        expect_ok("chmod", sys_chmod("/rw/etc/new", 0644));
        expect_str("the real file", cat(0, text("%s/new", real_folder[i])), "wri");
        expect_str("the excluded app", look(EXCLUDED, "/rw/etc/new"), "ENOENT");
        must(rule_del("/rw/etc/new"));
    }
}
CASE(folders, "a stock folder with rules inside, and one that a module replaced, are reported when they are listed")
{
    prepare();
    make_file("/data/mod/Clock/new", "new");
    must(rule("/system/etc/new", "/data/mod/new"));
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    struct watch *w = watch(EXCLUDED, "/system"), *a = watch(EXCLUDED, "/system/app");
    expect_str("the stock folder", ls(OTHER, "/system/etc"), "hosts new passwd");
    expect_str("its events", events(w), SAID("etc/"));
    expect_str("the replaced folder", ls(OTHER, "/system/app/Clock"), "new");
    expect_str("its events", events(a), SAID("Clock/"));
    unwatch(a);
    unwatch(w);
}
CASE(inside_replaced, "a file with a stock name inside a replaced folder has no rule of its own: it is reported to an app that sees the folder of the module")
{
    prepare();
    make_file("/data/mod/Clock/Clock.apk", "module clock");
    must(rule("/system/app/Clock", "/data/mod/Clock"));
    struct watch *w = watch(OTHER, "/system/app/Clock");
    use("/system/app/Clock/Clock.apk", "module clock");
    expect_str("its events", events(w), SAID("Clock.apk"));
    unwatch(w);
}
CASE(real_file, "the real file that the driver opens behind a new or a replaced one is reported in its own folder as ever")
{
    prepare();
    must(rule("/system/etc/new", "/data/tmp/new"));
    must(rule("/system/etc/hosts", "/data/tmp/hosts"));
    struct watch *w = watch(0, "/data/tmp");
    use("/system/etc/new", "new");
    expect_str("behind the new file", events(w), FROM(6, 6) ? "open new, close_nowrite new" : "close_nowrite new");
    use("/system/etc/hosts", "module");
    expect_str("behind the replaced file", events(w), FROM(6, 6) ? "open hosts, close_nowrite hosts" : "close_nowrite hosts");
    use("/data/tmp/new", "new");
    expect_str("the real file itself", events(w), SAID("new"));
    unwatch(w);
}
CASE(not_excluded, "without an excluded app a replaced file and a stock file are reported")
{
    boot();
    make_file("/data/mod/hosts", "module");
    must(rule("/system/etc/hosts", "/data/mod/hosts"));
    struct watch *w = watch(OTHER, "/system/etc");
    use("/system/etc/hosts", "module");
    expect_str("the replaced file", events(w), SAID("hosts"));
    use("/system/etc/passwd", "stock passwd");
    expect_str("the stock file", events(w), SAID("passwd"));
    unwatch(w);
}
